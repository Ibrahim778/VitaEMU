// KIRK, the PSP side's crypto engine, with keys and a curve that are made up here.
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "crypto/crypto.h"
#include "hw/psp/kirk.h"
#include "test_util.h"

namespace vitaemu {

namespace {

constexpr Addr kRam = 0x0800'0000, kSrc = kRam, kDst = kRam + 0x8000;

Bytes made(std::size_t size, std::uint8_t tag) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(tag + i * 7);
    return out;
}

Bytes le32(std::uint32_t v) {
    return {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16),
            static_cast<std::uint8_t>(v >> 24)};
}

Bytes join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.insert(out.end(), part.begin(), part.end());
    return out;
}

Bytes part(const Bytes& from, std::size_t at, std::size_t size) {
    const ByteSpan span = sub(from, at, size);
    return {span.begin(), span.end()};
}

// ---------------------------------------------------------------- a small curve of our own

// y^2 = x^3 - 3x + b over p = 10007, with the first b that gives a prime number of points,
// and point arithmetic written apart from the device's, so that they check each other.
struct Toy {
    static constexpr std::int64_t p = 10007;
    std::int64_t b = 0, n = 0, gx = 0, gy = 0;
    struct P {
        std::int64_t x = 0, y = 0;
        bool none = true;
    };

    static std::int64_t mod(std::int64_t v, std::int64_t m) { return (v % m + m) % m; }
    static std::int64_t power(std::int64_t v, std::int64_t e, std::int64_t m) {
        std::int64_t out = 1;
        for (v = mod(v, m); e; e >>= 1, v = v * v % m) {
            if (e & 1)
                out = out * v % m;
        }
        return out;
    }
    static bool prime(std::int64_t v) {
        for (std::int64_t d = 2; d * d <= v; d++) {
            if (v % d == 0)
                return false;
        }
        return v > 1;
    }
    Toy() {
        for (b = 1;; b++) {
            n = 1;
            gy = 0;
            for (std::int64_t x = 0; x < p; x++) {
                const std::int64_t r = mod(x * x % p * x - 3 * x + b, p);
                if (r == 0) {
                    n++;
                } else if (power(r, (p - 1) / 2, p) == 1) {
                    n += 2;
                    if (!gy && x) {
                        gx = x;
                        gy = power(r, (p + 1) / 4, p);  // p is 3 mod 4
                    }
                }
            }
            if (prime(n) && n != p)
                return;
        }
    }
    static P add(P u, P v) {
        if (u.none)
            return v;
        if (v.none)
            return u;
        std::int64_t slope;
        if (u.x == v.x) {
            if (mod(u.y + v.y, p) == 0)
                return {};
            slope = mod(3 * u.x * u.x - 3, p) * power(2 * u.y, p - 2, p) % p;
        } else {
            slope = mod(v.y - u.y, p) * power(v.x - u.x, p - 2, p) % p;
        }
        const std::int64_t x = mod(slope * slope - u.x - v.x, p);
        return {x, mod(slope * (u.x - x) - u.y, p), false};
    }
    static P times(std::int64_t d, P point) {
        P out;
        for (; d; d >>= 1, point = add(point, point)) {
            if (d & 1)
                out = add(out, point);
        }
        return out;
    }
    P g() const { return {gx, gy, false}; }

    static Bytes number(std::int64_t v) {  // 20 bytes, big-endian
        Bytes out(20);
        for (std::size_t i = 0; i < 8; i++)
            out[19 - i] = static_cast<std::uint8_t>(v >> (8 * i));
        return out;
    }
    static std::int64_t value(ByteSpan bytes) {
        std::int64_t v = 0;
        for (std::uint8_t byte : bytes)
            v = v * 256 + byte;
        return v;
    }
    static Bytes point(P at) { return join({number(at.x), number(at.y)}); }
    // r || s over a hash, with the private number d (FIPS 186-4).
    Bytes sign(std::int64_t d, const Bytes& digest) const {
        unsigned bits = 0;
        while (n >> bits)
            bits++;
        const std::int64_t e = (value(ByteSpan(digest).first((bits + 7) / 8)) >> ((bits + 7) / 8 * 8 - bits)) % n;
        for (std::int64_t k = 1234;; k++) {
            const std::int64_t r = times(k, g()).x % n;
            const std::int64_t s = power(k, n - 2, n) * mod(e + r * d, n) % n;
            if (r && s)
                return join({number(r), number(s)});
        }
    }
};

const Toy& toy() {
    static const Toy curve;
    return curve;
}

// ---------------------------------------------------------------- the engine and its memory

std::string line(const std::string& name, ByteSpan value) {
    std::string out = name + " = binascii.a2b_hex('";
    for (std::uint8_t byte : value) {
        char digits[3];
        std::snprintf(digits, sizeof digits, "%02x", byte);
        out += digits;
    }
    return out + "')\n";
}

std::map<std::string, Bytes> made_keys() {
    std::map<std::string, Bytes> keys = {
        {"KIRK1_KEY", made(16, 0x10)}, {"KIRK7_KEY_05", made(16, 0x20)}, {"KIRK7_KEY_C3", made(16, 0x30)}};
    for (const char* prefix : {"KIRK_CURVE", "KIRK1_CURVE"}) {
        const std::string p = prefix;
        keys[p + "_P"] = Toy::number(Toy::p);
        keys[p + "_A"] = Toy::number(Toy::p - 3);
        keys[p + "_B"] = Toy::number(toy().b);
        keys[p + "_N"] = Toy::number(toy().n);
        keys[p + "_G"] = Toy::point(toy().g());
    }
    keys["KIRK2_KEY"] = made(16, 0x18);
    for (int n = 1; n <= 3; n++)  // of whoever signs blocks of mode n: private number 776 + n
        keys["KIRK" + std::to_string(n) + "_PUBLIC"] = Toy::point(Toy::times(776 + n, toy().g()));
    return keys;
}

KeyStore store_of(const std::map<std::string, Bytes>& keys) {
    std::string text;
    for (const auto& [name, value] : keys)
        text += line(name, value);
    KeyStore store;
    store.load_sceutils_text(text);
    return store;
}

Bytes seed_of(std::uint8_t console) { return made(16, console); }

struct Rig {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x10000);
    bool irq = false;
    int changes = 0;
    Kirk kirk;

    explicit Rig(const std::map<std::string, Bytes>& keys = made_keys(), std::uint8_t console = 1)
        : kirk(
              bus,
              [this](bool level) {
                  irq = level;
                  changes++;
              },
              store_of(keys), seed_of(console), diag) {
        bus.map_ram(kRam, ram, 0, 0x10000, "ram");
    }
    void reg(Addr offset, std::uint32_t value) { kirk.write(offset, 4, value); }
    std::uint32_t reg(Addr offset) { return kirk.read(offset, 4); }
    void put_at(Addr at, const Bytes& data) { CHECK(bus.write_block(at, data)); }
    Bytes at(Addr from, std::size_t size) const {
        Bytes out(size);
        CHECK(bus.read_block(from, out));
        return out;
    }
    void start(std::uint32_t command, Addr source = kSrc, Addr destination = kDst) {
        reg(0x10, command);
        reg(0x2C, source);
        reg(0x30, destination);
        reg(0x0C, 1);
    }
    // A command as the drivers do it by polling.
    std::uint32_t command(std::uint32_t number, Addr source = kSrc, Addr destination = kDst) {
        start(number, source, destination);
        CHECK(reg(0x1C) == 1);
        const std::uint32_t result = reg(0x14);
        reg(0x28, 1);
        CHECK(reg(0x1C) == 0);
        return result;
    }
};

// Whether `f` stops the run, and with these words in the report.
template <typename F>
bool stops(Rig& rig, const F& f, const std::string& words) {
    return throws<UnmappedOffset>(f) && rig.diag.stopped() && rig.diag.report().detail.find(words) != std::string::npos;
}

// Commands 4 to 9: the header in front of the data.
Bytes framed(std::uint32_t mode, std::uint32_t code, const Bytes& data) {
    return join({le32(mode), le32(0), le32(0), le32(code), le32(static_cast<std::uint32_t>(data.size())), data});
}

// The key that the keys of a block of this mode are wrapped with, on console 1.
Bytes master_of(std::uint32_t mode) {
    return mode == 3 ? kirk_own_key(seed_of(1), KirkOwnKey::Block)
                     : made_keys()["KIRK" + std::to_string(mode) + "_KEY"];
}

// A block of command 1, 2 or 3 around `plain`, with `gap` bytes between the header and the data.
Bytes block_of(const Bytes& plain, std::uint32_t gap, bool sign, std::uint32_t mode = 1) {
    const Bytes master = master_of(mode);
    const Bytes body_key = made(16, 0x40);
    const Bytes mac_key = made(16, 0x50);
    const Bytes zero(16);
    Bytes padded = plain;
    padded.resize((plain.size() + 15) / 16 * 16);
    Bytes block(0x90 + gap);
    const Bytes body = aes_cbc_encrypt(body_key, zero, padded);
    block.insert(block.end(), body.begin(), body.end());
    put(block, 0x60, le32(mode));
    block[0x64] = sign ? 1 : 0;
    put(block, 0x70, le32(static_cast<std::uint32_t>(plain.size())));
    put(block, 0x74, le32(gap));
    const Bytes head = part(block, 0x60, 0x30);
    const Bytes rest = part(block, 0x60, block.size() - 0x60);
    if (sign) {
        put(block, 0x00, aes_cbc_encrypt(master, zero, body_key));
        put(block, 0x10, toy().sign(776 + mode, sha1(head)));
        put(block, 0x38, toy().sign(776 + mode, sha1(rest)));
    } else {
        put(block, 0x00, aes_cbc_encrypt(master, zero, join({body_key, mac_key})));
        put(block, 0x20, aes_cmac(mac_key, head));
        put(block, 0x30, aes_cmac(mac_key, rest));
    }
    return block;
}

// ---------------------------------------------------------------- tests

TEST(kirk_phases_and_interrupt) {
    Rig rig;
    rig.put_at(kSrc, join({le32(3), Bytes{'a', 'b', 'c'}}));
    // Polled: the status is there, the line stays down.
    rig.start(11);
    CHECK(rig.reg(0x1C) == 1 && rig.reg(0x14) == 0 && !rig.irq && rig.changes == 0);
    // Let through afterwards: the line follows the status.
    rig.reg(0x20, 0x33);
    CHECK(rig.irq);
    rig.reg(0x28, 1);
    CHECK(!rig.irq && rig.reg(0x1C) == 0);
    // Enabled before the start, as the interrupt-driven driver does it.
    rig.start(11);
    CHECK(rig.irq && rig.changes == 3);
    rig.reg(0x24, 0x33);
    CHECK(!rig.irq && rig.reg(0x1C) == 1);
    // Phase 2's bit alone does not let a phase 1 end through.
    rig.reg(0x20, 2);
    CHECK(!rig.irq);
    rig.reg(0x20, 1);
    CHECK(rig.irq);
    rig.reg(0x08, 1);
    CHECK(!rig.irq && rig.reg(0x1C) == 0 && rig.reg(0x08) == 0);
    rig.start(11);
    rig.kirk.reset();
    CHECK(!rig.irq && rig.reg(0x1C) == 0 && rig.reg(0x14) == 0);

    Rig second;
    CHECK(stops(second, [&] { second.reg(0x0C, 2); }, "phase 2"));
    Rig third;
    CHECK(stops(third, [&] { third.reg(0x0C, 3); }, "phase register"));
}

TEST(kirk_hash_and_random) {
    Rig rig;
    rig.put_at(kSrc, join({le32(3), Bytes{'a', 'b', 'c'}}));
    CHECK(rig.command(11) == 0);
    CHECK(rig.at(kDst, 20) == hex("a9993e364706816aba3e25717850c26c9cd0d89d"));  // FIPS 180-4's "abc"
    rig.put_at(kSrc, le32(0));
    CHECK(rig.command(11) == 0x10);

    const auto draw = [](Rig& from) {
        CHECK(from.command(14, 0, kDst) == 0);
        return from.at(kDst, 20);
    };
    Rig same;
    Rig other(made_keys(), 2);
    const Bytes first = draw(rig);
    const Bytes second = draw(rig);
    CHECK(first != second && draw(same) == first && draw(other) != first);
    CHECK(rig.command(15) == 0);
    rig.kirk.reset();
    CHECK(draw(rig) == first);
}

TEST(kirk_key_commands) {
    Rig rig;
    const Bytes plain = made(64, 0x60);
    const Bytes zero(16);
    // 4 encrypts under the key of its code and leaves a block that 7 takes back.
    rig.put_at(kSrc, framed(4, 0x05, plain));
    CHECK(rig.command(4) == 0);
    const Bytes out = rig.at(kDst, 0x14 + 64);
    CHECK(out == framed(5, 0x05, aes_cbc_encrypt(made_keys()["KIRK7_KEY_05"], zero, plain)));
    CHECK(rig.command(7, kDst, kDst) == 0);  // in place
    CHECK(rig.at(kDst, 64) == plain);
    rig.put_at(kSrc, framed(5, 0xC3, aes_cbc_encrypt(made_keys()["KIRK7_KEY_C3"], zero, plain)));
    CHECK(rig.command(7) == 0 && rig.at(kDst, 64) == plain);

    // 5 and 8: the key of this console.
    rig.put_at(kSrc, framed(4, 0x100, plain));
    CHECK(rig.command(5) == 0);
    const Bytes sealed = rig.at(kDst, 0x14 + 64);
    CHECK(part(sealed, 0x14, 64) != plain && part(sealed, 0x14, 64) != part(out, 0x14, 64));
    CHECK(rig.command(8, kDst, kSrc) == 0 && rig.at(kSrc, 64) == plain);
    Rig other(made_keys(), 2);
    other.put_at(kSrc, sealed);
    CHECK(other.command(8) == 0 && other.at(kDst, 64) != plain);

    // What the engine answers with an error.
    rig.put_at(kSrc, framed(4, 0x05, plain));
    CHECK(rig.command(7) == 2);  // the mode of encryption
    rig.put_at(kSrc, framed(5, 0x05, plain));
    CHECK(rig.command(4) == 2);
    rig.put_at(kSrc, framed(5, 0x100, plain));
    CHECK(rig.command(7) == 0xE);
    rig.put_at(kSrc, framed(5, 0x05, {}));
    CHECK(rig.command(7) == 0x10);
}

TEST(kirk_command1) {
    const Bytes plain = made(100, 0x70);
    const Bytes untouched(100, 0xAA);
    for (std::uint32_t gap : {0u, 0x30u}) {
        Rig rig;
        rig.put_at(kSrc, block_of(plain, gap, false));
        rig.put_at(kDst, Bytes(128, 0xAA));
        CHECK(rig.command(1) == 0);
        CHECK(rig.at(kDst, 100) == plain);
        CHECK(rig.at(kDst + 100, 28) == Bytes(28, 0xAA));  // no more than the size
        CHECK(rig.command(1, kSrc, kSrc) == 0 && rig.at(kSrc, 100) == plain);
    }
    const auto with = [&](std::size_t at) {
        Rig rig;
        Bytes block = block_of(plain, 0x10, false);
        block[at] ^= 1;
        rig.put_at(kSrc, block);
        rig.put_at(kDst, untouched);
        const std::uint32_t result = rig.command(1);
        CHECK(rig.at(kDst, 100) == untouched);
        return result;
    };
    CHECK(with(0x20) == 3);  // the header's CMAC
    CHECK(with(0x78) == 3);  // the header
    CHECK(with(0x30) == 4);  // the data's CMAC
    CHECK(with(0x95) == 4);  // the gap is covered
    CHECK(with(0xA5) == 4);  // and the data
    Rig rig;
    Bytes block = block_of(plain, 0, false);
    put(block, 0x60, le32(2));
    rig.put_at(kSrc, block);
    CHECK(rig.command(1) == 2);
    put(block, 0x60, le32(1));
    put(block, 0x70, le32(0));
    rig.put_at(kSrc, block);
    CHECK(rig.command(1) == 0x10);
}

TEST(kirk_command1_signed) {
    const Bytes plain = made(48, 0x71);
    const auto run = [&](std::size_t flip, Bytes* out) {
        Rig rig;
        Bytes block = block_of(plain, 0x20, true);
        if (flip)
            block[flip] ^= 1;
        rig.put_at(kSrc, block);
        const std::uint32_t result = rig.command(1);
        if (out)
            *out = rig.at(kDst, 48);
        return result;
    };
    Bytes out;
    CHECK(run(0, &out) == 0);
    CHECK(out == plain);
    CHECK(run(0x23, nullptr) == 3);  // the header's signature, its r
    CHECK(run(0x4B, nullptr) == 4);  // the data's signature
    CHECK(run(0xB5, nullptr) == 4);  // the data
}

// Command 3 is command 1 under a key of this console's.
TEST(kirk_command3) {
    const Bytes plain = made(90, 0x72);
    const Bytes untouched(96, 0xAA);
    const auto run = [&](const Bytes& block, std::uint8_t console, std::uint32_t wanted) {
        Rig rig(made_keys(), console);
        rig.put_at(kSrc, block);
        rig.put_at(kDst, untouched);
        CHECK(rig.command(3) == wanted);
        const Bytes out = rig.at(kDst, 96);
        CHECK(wanted ? out == untouched : part(out, 0, 90) == plain && part(out, 90, 6) == Bytes(6, 0xAA));
    };
    for (const bool sign : {false, true}) {
        const Bytes block = block_of(plain, 0x20, sign, 3);
        run(block, 1, 0);
        const auto with = [&](std::size_t at) {
            Bytes wrong = block;
            wrong[at] ^= 1;
            return wrong;
        };
        run(with(0x79), 1, 3);
        run(with(sign ? 0x23 : 0x20), 1, 3);
        run(with(sign ? 0x4B : 0x30), 1, 4);
        run(with(0xB5), 1, 4);
        run(block_of(plain, 0, sign, 1), 1, 2);
        run(block_of({}, 0, sign, 3), 1, 0x10);
    }
    run(block_of(plain, 0x20, false, 3), 2, 3);  // another console's keys come out wrong
}

// Command 2 opens a block that is the same for all consoles and binds it to this one.
TEST(kirk_command2) {
    const Bytes plain = made(80, 0x73);
    const Bytes zero(16);
    for (const std::uint32_t gap : {0u, 0x30u}) {
        const Bytes block = block_of(plain, gap, false, 2);
        Rig rig;
        rig.put_at(kSrc, block);
        rig.put_at(kDst, Bytes(0x200, 0xAA));
        CHECK(rig.command(2) == 0);
        const Bytes out = rig.at(kDst, block.size());
        CHECK(rig.at(kDst + static_cast<Addr>(block.size()), 16) == Bytes(16, 0xAA));
        // The same header but for the mode, and the gap; keys, codes and data are new.
        CHECK(part(out, 0x60, 4) == le32(3) && part(out, 0x64, 0x2C + gap) == part(block, 0x64, 0x2C + gap));
        CHECK(part(out, 0x40, 0x20) == Bytes(0x20));
        const Bytes keys = aes_cbc_decrypt(master_of(3), zero, part(out, 0, 32));
        const Bytes body_key = part(keys, 0, 16);
        const Bytes mac_key = part(keys, 16, 16);
        CHECK(body_key != mac_key && body_key != made(16, 0x40) && mac_key != made(16, 0x50));
        CHECK(aes_cmac(mac_key, part(out, 0x60, 0x30)) == part(out, 0x20, 16));
        CHECK(aes_cmac(mac_key, part(out, 0x60, out.size() - 0x60)) == part(out, 0x30, 16));
        CHECK(aes_cbc_decrypt(body_key, zero, part(out, 0x90 + gap, 80)) == plain);
        // What goes in at command 3 of the same console, and of no other.
        CHECK(rig.command(3, kDst, kDst + 0x1000) == 0 && rig.at(kDst + 0x1000, 80) == plain);
        Rig other(made_keys(), 2);
        other.put_at(kSrc, out);
        CHECK(other.command(3) == 3);
        // In place, as the driver does it; and with other keys each time.
        CHECK(rig.command(2, kSrc, kSrc) == 0 && rig.at(kSrc, out.size()) != out);
        CHECK(rig.command(3, kSrc, kDst) == 0 && rig.at(kDst, 80) == plain);
    }
    const auto with = [&](std::size_t at, std::uint32_t wanted) {
        Rig rig;
        Bytes block = block_of(plain, 0, false, 2);
        if (at)
            block[at] ^= 1;
        rig.put_at(kSrc, block);
        rig.put_at(kDst, Bytes(0x100, 0xAA));
        CHECK(rig.command(2) == wanted && rig.at(kDst, 0x100) == Bytes(0x100, 0xAA));
    };
    with(0x20, 3);
    with(0x78, 3);
    with(0x30, 4);
    with(0x95, 4);
    with(0x60, 2);  // mode 3
    with(0x70, 3);  // the size is covered too
    Rig empty;
    empty.put_at(kSrc, block_of({}, 0, false, 2));
    CHECK(empty.command(2) == 0x10);
    // A signed block would have to come out signed, with a private number of Sony's.
    Rig rig;
    rig.put_at(kSrc, block_of(plain, 0, true, 2));
    CHECK(stops(rig, [&] { rig.start(2); }, "private key"));
}

// Command 10 looks at the header of a block of command 1, 2 or 3, and writes nothing.
TEST(kirk_command10) {
    for (const std::uint32_t mode : {1u, 2u, 3u}) {
        for (const bool sign : {false, true}) {
            const auto run = [&](std::size_t flip) {
                Rig rig;
                Bytes block = block_of(made(32, 0x74), 0, sign, mode);
                if (flip)
                    block[flip] ^= 1;
                rig.put_at(kSrc, block);
                rig.put_at(kDst, Bytes(32, 0xAA));
                const std::uint32_t result = rig.command(10);
                CHECK(rig.at(kDst, 32) == Bytes(32, 0xAA));
                return result;
            };
            CHECK(run(0) == 0);
            CHECK(run(0x7C) == 3);
            CHECK(run(sign ? 0x23 : 0x20) == 3);
            CHECK(run(0x95) == 0);                // the data is not looked at
            CHECK(run(sign ? 0x4B : 0x30) == 0);  // nor its code
            Rig none;
            none.put_at(kSrc, block_of({}, 0, sign, mode));
            CHECK(none.command(10) == 0x10);
        }
    }
    Rig rig;
    rig.put_at(kSrc, Bytes(0x100));
    CHECK(rig.command(10) == 2);
    rig.put_at(kSrc + 0x60, le32(4));
    CHECK(rig.command(10) == 2);
}

// Command 16 signs with a private number that only this console can unwrap.
TEST(kirk_command16) {
    const Toy& c = toy();
    const Bytes zero(16);
    const Bytes digest = sha1(made(30, 0x12));
    const Bytes pub = Toy::point(Toy::times(888, c.g()));
    const auto wrapped = [&](const Bytes& number, std::uint8_t console) {
        Bytes padded = number;
        padded.resize(32);
        return aes_cbc_encrypt(kirk_own_key(seed_of(console), KirkOwnKey::PrivateKey), zero, padded);
    };
    Rig rig;
    rig.put_at(kSrc, join({wrapped(Toy::number(888), 1), digest}));
    rig.put_at(kDst, Bytes(64, 0xAA));
    CHECK(rig.command(16) == 0);
    const Bytes signature = rig.at(kDst, 40);
    CHECK(rig.at(kDst + 40, 24) == Bytes(24, 0xAA));
    CHECK(rig.command(16, kSrc, kDst) == 0 && rig.at(kDst, 40) != signature);  // a new random number
    // Command 17 takes it, for this number's point and this hash only.
    const auto verify = [&](const Bytes& point, const Bytes& hash) {
        rig.put_at(kDst, join({point, hash, signature}));
        return rig.command(17, kDst, 0);
    };
    CHECK(verify(pub, digest) == 0);
    CHECK(verify(Toy::point(Toy::times(889, c.g())), digest) == 5);
    CHECK(verify(pub, sha1(made(30, 0x13))) == 5);
    Rig same;
    same.put_at(kSrc, join({wrapped(Toy::number(888), 1), digest}));
    CHECK(same.command(16) == 0 && same.at(kDst, 40) == signature);  // a run repeats

    // No private number: nothing, the order itself, and what another console wrapped.
    for (const Bytes& bad : {wrapped(Toy::number(0), 1), wrapped(Toy::number(c.n), 1), wrapped(Toy::number(888), 2)}) {
        rig.put_at(kSrc, join({bad, digest}));
        rig.put_at(kDst, Bytes(40, 0xAA));
        CHECK(rig.command(16) == 5 && rig.at(kDst, 40) == Bytes(40, 0xAA));
    }
}

// Command 18 looks at a code that only this console can make over a certificate. It says
// nothing of the signature inside, which is another's to check.
TEST(kirk_command18) {
    const auto sealed = [](std::uint8_t console) {
        Bytes out = made(0xA8, 0x75);
        const Bytes key = kirk_own_key(seed_of(console), KirkOwnKey::Certificate);
        const Bytes code = aes_cbc_encrypt(key, Bytes(16), aes_cmac(key, out));
        out.insert(out.end(), code.begin(), code.end());
        return out;
    };
    Rig rig;
    const auto run = [&](const Bytes& input) {
        rig.put_at(kSrc, input);
        rig.put_at(kDst, Bytes(32, 0xAA));
        const std::uint32_t result = rig.command(18, kSrc, kDst);
        CHECK(rig.at(kDst, 32) == Bytes(32, 0xAA));
        return result;
    };
    const Bytes good = sealed(1);
    CHECK(run(good) == 0);
    for (const std::size_t at : {0x00u, 0x38u, 0xA7u, 0xA8u, 0xB7u}) {
        Bytes wrong = good;
        wrong[at] ^= 0x80;
        CHECK(run(wrong) == 5);
    }
    CHECK(run(sealed(2)) == 5);
    CHECK(run(Bytes(0xB8)) == 5);  // no certificate at all
}

// The keys of a console: one for each use, and others on another console.
TEST(kirk_own_keys) {
    std::vector<Bytes> seen;
    for (const std::uint8_t console : {std::uint8_t{1}, std::uint8_t{2}}) {
        for (const KirkOwnKey use :
             {KirkOwnKey::Cipher, KirkOwnKey::Block, KirkOwnKey::PrivateKey, KirkOwnKey::Certificate}) {
            const Bytes key = kirk_own_key(seed_of(console), use);
            CHECK(key.size() == 16 && std::ranges::find(seen, key) == seen.end());
            CHECK(kirk_own_key(seed_of(console), use) == key);
            seen.push_back(key);
        }
    }
    Rig rig;
    const Bytes plain = made(32, 0x61);
    rig.put_at(kSrc, framed(5, 0x100, aes_cbc_encrypt(kirk_own_key(seed_of(1), KirkOwnKey::Cipher), Bytes(16), plain)));
    CHECK(rig.command(8) == 0 && rig.at(kDst, 32) == plain);
}

TEST(kirk_elliptic) {
    Rig rig;
    const Toy& c = toy();
    Bytes last;
    for (int i = 0; i < 4; i++) {
        CHECK(rig.command(12, 0, kDst) == 0);
        const Bytes pair = rig.at(kDst, 60);
        const std::int64_t d = Toy::value(part(pair, 0, 20));
        CHECK(d > 0 && d < c.n && pair != last);
        CHECK(part(pair, 20, 40) == Toy::point(Toy::times(d, c.g())));
        last = pair;
    }
    const Toy::P base = Toy::times(99, c.g());
    rig.put_at(kSrc, join({Toy::number(4321), Toy::point(base)}));
    CHECK(rig.command(13) == 0);
    CHECK(rig.at(kDst, 40) == Toy::point(Toy::times(4321, base)));

    const Bytes digest = sha1(made(30, 0x11));
    const Bytes pub = Toy::point(Toy::times(555, c.g()));
    const Bytes signature = c.sign(555, digest);
    rig.put_at(kSrc, join({pub, digest, signature}));
    CHECK(rig.command(17) == 0);
    Bytes wrong = signature;
    wrong[39] ^= 1;
    rig.put_at(kSrc, join({pub, digest, wrong}));
    CHECK(rig.command(17) == 5);
    rig.put_at(kSrc, join({Toy::point(Toy::times(556, c.g())), digest, signature}));
    CHECK(rig.command(17) == 5);

    Rig off;
    off.put_at(kSrc, join({Toy::number(5), Toy::number(1), Toy::number(1)}));
    CHECK(stops(off, [&] { off.start(13); }, "not of the curve"));
}

TEST(curve_multiplies_short_points) {
    // A point whose halves are one byte each, where the curve's numbers have two.
    const Toy& c = toy();
    const auto two_bytes = [](std::int64_t v) { return part(Toy::number(v), 18, 2); };
    const EcCurve curve{two_bytes(Toy::p), two_bytes(Toy::p - 3), two_bytes(c.b), two_bytes(c.n),
                        join({two_bytes(c.gx), two_bytes(c.gy)})};
    Toy::P small = c.g();
    while (small.x > 255 || small.y > 255)
        small = Toy::add(small, c.g());
    CHECK(!small.none);
    const Toy::P product = Toy::times(1234, small);
    const Bytes point = {static_cast<std::uint8_t>(small.x), static_cast<std::uint8_t>(small.y)};
    CHECK(ec_multiply(curve, two_bytes(1234), point) == join({two_bytes(product.x), two_bytes(product.y)}));
}

TEST(kirk_missing_keys) {
    const auto without = [](std::uint32_t command, const Bytes& input, const std::string& name) {
        std::map<std::string, Bytes> keys = made_keys();
        CHECK(keys.erase(name) == 1 || name.find("KIRK7") == 0);
        Rig rig(keys);
        rig.put_at(kSrc, input);
        CHECK(stops(rig, [&] { rig.start(command); }, name));
        CHECK(rig.diag.report().kind == "missing key");
    };
    const Bytes data = made(16, 1);
    without(1, block_of(data, 0, false), "KIRK1_KEY");
    without(1, block_of(data, 0, true), "KIRK1_PUBLIC");
    without(1, block_of(data, 0, true), "KIRK1_CURVE_B");
    without(4, framed(4, 0x43, data), "KIRK7_KEY_43");
    without(7, framed(5, 0x5B, data), "KIRK7_KEY_5B");
    without(2, block_of(data, 0, false, 2), "KIRK2_KEY");
    without(3, block_of(data, 0, true, 3), "KIRK3_PUBLIC");
    without(3, block_of(data, 0, true, 3), "KIRK1_CURVE_G");
    without(10, block_of(data, 0, false, 1), "KIRK1_KEY");
    without(10, block_of(data, 0, true, 2), "KIRK2_PUBLIC");
    // The header's signature is checked without the key of the keys.
    std::map<std::string, Bytes> no_key = made_keys();
    no_key.erase("KIRK1_KEY");
    Rig header(no_key);
    header.put_at(kSrc, block_of(data, 0, true));
    CHECK(header.command(10) == 0);
    for (std::uint32_t command : {12u, 13u, 16u, 17u})
        without(command, Bytes(100), "KIRK_CURVE_N");

    std::map<std::string, Bytes> short_key = made_keys();
    short_key["KIRK7_KEY_05"] = made(8, 1);
    Rig rig(short_key);
    rig.put_at(kSrc, framed(5, 0x05, data));
    CHECK(stops(rig, [&] { rig.start(7); }, "KIRK7_KEY_05 in the key file is not 16 bytes"));
    // A number that makes no curve.
    std::map<std::string, Bytes> bad = made_keys();
    bad["KIRK_CURVE_B"] = Toy::number(toy().b + 1);
    Rig none(bad);
    CHECK(stops(none, [&] { none.start(17); }, "no curve"));
}

TEST(kirk_stops) {
    for (std::uint32_t command : {0u, 19u, 31u}) {  // five bits, of which 1 to 18 are commands
        Rig rig;
        CHECK(rig.command(command) == 0xD);
    }
    for (std::uint32_t command : {6u, 9u, 32u, 0x101u}) {
        Rig rig;
        CHECK(stops(rig, [&] { rig.start(command); }, "command " + std::to_string(command)));
    }
    for (Addr offset : {0x00u, 0x04u, 0x0Cu, 0x10u, 0x20u, 0x24u, 0x28u, 0x2Cu, 0x30u, 0x34u, 0x800u}) {
        Rig rig;
        CHECK(throws<UnmappedOffset>([&] { rig.reg(offset); }));
    }
    for (Addr offset : {0x00u, 0x04u, 0x14u, 0x18u, 0x1Cu, 0x34u, 0x800u}) {
        Rig rig;
        CHECK(throws<UnmappedOffset>([&] { rig.reg(offset, 1); }));
    }
    Rig rig;
    CHECK(throws<UnmappedOffset>([&] { rig.kirk.read(0x1C, 1); }));
    CHECK(throws<UnmappedOffset>([&] { rig.kirk.write(0x10, 2, 1); }));
    for (Addr offset : {0x20u, 0x24u, 0x28u}) {
        Rig bad;
        CHECK(stops(bad, [&] { bad.reg(offset, 4); }, "status pattern"));
    }
    Rig reset;
    CHECK(stops(reset, [&] { reset.reg(0x08, 2); }, "reset register"));

    Rig source;
    CHECK(stops(source, [&] { source.start(11, 0x100, kDst); }, "reads outside"));
    Rig destination;
    destination.put_at(kSrc, join({le32(1), Bytes{0}}));
    CHECK(stops(destination, [&] { destination.start(11, kSrc, 0x100); }, "writes outside"));
    Rig odd;
    odd.put_at(kSrc, framed(5, 0x05, made(20, 1)));
    odd.put_at(kDst, Bytes(20, 0xAA));
    CHECK(odd.command(7) == 0xF && odd.at(kDst, 20) == Bytes(20, 0xAA));
    odd.put_at(kSrc, join({le32(5), le32(0), le32(0), le32(5), le32(0x0400'0010)}));
    CHECK(stops(odd, [&] { odd.start(7); }, "beyond memory"));
    Rig code;
    code.put_at(kSrc, framed(5, 0x05, made(16, 1)));
    CHECK(stops(code, [&] { code.start(8); }, "not 0x100"));
}

}  // namespace

}  // namespace vitaemu
