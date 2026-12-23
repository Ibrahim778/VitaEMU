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

using namespace vitaemu;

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
        for (v = mod(v, m); e; e >>= 1, v = v * v % m)
            if (e & 1)
                out = out * v % m;
        return out;
    }
    static bool prime(std::int64_t v) {
        for (std::int64_t d = 2; d * d <= v; d++)
            if (v % d == 0)
                return false;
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
    P add(P u, P v) const {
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
    P times(std::int64_t d, P point) const {
        P out;
        for (; d; d >>= 1, point = add(point, point))
            if (d & 1)
                out = add(out, point);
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
            const std::int64_t r = times(k, g()).x % n, s = power(k, n - 2, n) * mod(e + r * d, n) % n;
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
    std::map<std::string, Bytes> keys = {{"KIRK1_KEY", made(16, 0x10)}, {"KIRK7_KEY_05", made(16, 0x20)},
                                         {"KIRK7_KEY_C3", made(16, 0x30)}};
    for (const char* prefix : {"KIRK_CURVE", "KIRK1_CURVE"}) {
        const std::string p = prefix;
        keys[p + "_P"] = Toy::number(Toy::p);
        keys[p + "_A"] = Toy::number(Toy::p - 3);
        keys[p + "_B"] = Toy::number(toy().b);
        keys[p + "_N"] = Toy::number(toy().n);
        keys[p + "_G"] = Toy::point(toy().g());
    }
    keys["KIRK1_PUBLIC"] = Toy::point(toy().times(777, toy().g()));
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

struct Rig {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x10000);
    bool irq = false;
    int changes = 0;
    Kirk kirk;

    explicit Rig(const std::map<std::string, Bytes>& keys = made_keys(), std::uint8_t console = 1)
        : kirk(bus, [this](bool level) { irq = level; changes++; }, store_of(keys), made(16, console), diag) {
        bus.map_ram(kRam, ram, 0, 0x10000, "ram");
    }
    void reg(Addr offset, std::uint32_t value) { kirk.write(offset, 4, value); }
    std::uint32_t reg(Addr offset) { return kirk.read(offset, 4); }
    void put_at(Addr at, const Bytes& data) { CHECK(bus.write_block(at, data)); }
    Bytes at(Addr from, std::size_t size) {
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
bool stops(Rig& rig, F&& f, const std::string& words) {
    return throws<UnmappedOffset>(f) && rig.diag.stopped() &&
           rig.diag.report().detail.find(words) != std::string::npos;
}

// Commands 4 to 9: the header in front of the data.
Bytes framed(std::uint32_t mode, std::uint32_t code, const Bytes& data) {
    return join({le32(mode), le32(0), le32(0), le32(code), le32(static_cast<std::uint32_t>(data.size())), data});
}

// A command 1 block around `plain`, with `gap` bytes between the header and the data.
Bytes block_of(const Bytes& plain, std::uint32_t gap, bool sign) {
    const Bytes master = made_keys()["KIRK1_KEY"], body_key = made(16, 0x40), mac_key = made(16, 0x50), zero(16);
    Bytes padded = plain;
    padded.resize((plain.size() + 15) / 16 * 16);
    Bytes block(0x90 + gap);
    const Bytes body = aes_cbc_encrypt(body_key, zero, padded);
    block.insert(block.end(), body.begin(), body.end());
    put(block, 0x60, le32(1));
    block[0x64] = sign ? 1 : 0;
    put(block, 0x70, le32(static_cast<std::uint32_t>(plain.size())));
    put(block, 0x74, le32(gap));
    const Bytes head = part(block, 0x60, 0x30), rest = part(block, 0x60, block.size() - 0x60);
    if (sign) {
        put(block, 0x00, aes_cbc_encrypt(master, zero, body_key));
        put(block, 0x10, toy().sign(777, sha1(head)));
        put(block, 0x38, toy().sign(777, sha1(rest)));
    } else {
        put(block, 0x00, aes_cbc_encrypt(master, zero, join({body_key, mac_key})));
        put(block, 0x20, aes_cmac(mac_key, head));
        put(block, 0x30, aes_cmac(mac_key, rest));
    }
    return block;
}

// ---------------------------------------------------------------- tests

void kirk_phases_and_interrupt() {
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

void kirk_hash_and_random() {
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
    Rig same, other(made_keys(), 2);
    const Bytes first = draw(rig), second = draw(rig);
    CHECK(first != second && draw(same) == first && draw(other) != first);
    CHECK(rig.command(15) == 0);
    rig.kirk.reset();
    CHECK(draw(rig) == first);
}

void kirk_key_commands() {
    Rig rig;
    const Bytes plain = made(64, 0x60), zero(16);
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

void kirk_command1() {
    const Bytes plain = made(100, 0x70), untouched(100, 0xAA);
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
    CHECK(with(0x20) == 3);   // the header's CMAC
    CHECK(with(0x78) == 3);   // the header
    CHECK(with(0x30) == 4);   // the data's CMAC
    CHECK(with(0x95) == 4);   // the gap is covered
    CHECK(with(0xA5) == 4);   // and the data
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

void kirk_command1_signed() {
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

void kirk_elliptic() {
    Rig rig;
    const Toy& c = toy();
    Bytes last;
    for (int i = 0; i < 4; i++) {
        CHECK(rig.command(12, 0, kDst) == 0);
        const Bytes pair = rig.at(kDst, 60);
        const std::int64_t d = Toy::value(part(pair, 0, 20));
        CHECK(d > 0 && d < c.n && pair != last);
        CHECK(part(pair, 20, 40) == Toy::point(c.times(d, c.g())));
        last = pair;
    }
    const Toy::P base = c.times(99, c.g());
    rig.put_at(kSrc, join({Toy::number(4321), Toy::point(base)}));
    CHECK(rig.command(13) == 0);
    CHECK(rig.at(kDst, 40) == Toy::point(c.times(4321, base)));

    const Bytes digest = sha1(made(30, 0x11)), pub = Toy::point(c.times(555, c.g()));
    const Bytes signature = c.sign(555, digest);
    rig.put_at(kSrc, join({pub, digest, signature}));
    CHECK(rig.command(17) == 0);
    Bytes wrong = signature;
    wrong[39] ^= 1;
    rig.put_at(kSrc, join({pub, digest, wrong}));
    CHECK(rig.command(17) == 5);
    rig.put_at(kSrc, join({Toy::point(c.times(556, c.g())), digest, signature}));
    CHECK(rig.command(17) == 5);

    Rig off;
    off.put_at(kSrc, join({Toy::number(5), Toy::number(1), Toy::number(1)}));
    CHECK(stops(off, [&] { off.start(13); }, "not of the curve"));
}

void kirk_missing_keys() {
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
    for (std::uint32_t command : {12u, 13u, 17u})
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

void kirk_stops() {
    for (std::uint32_t command : {0u, 2u, 3u, 6u, 9u, 10u, 16u, 18u, 0x101u}) {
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
    CHECK(stops(odd, [&] { odd.start(7); }, "size of 20"));
    Rig code;
    code.put_at(kSrc, framed(5, 0x05, made(16, 1)));
    CHECK(stops(code, [&] { code.start(8); }, "not 0x100"));
}

}  // namespace

void register_kirk_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["kirk_phases_and_interrupt"] = kirk_phases_and_interrupt;
    tests["kirk_hash_and_random"] = kirk_hash_and_random;
    tests["kirk_key_commands"] = kirk_key_commands;
    tests["kirk_command1"] = kirk_command1;
    tests["kirk_command1_signed"] = kirk_command1_signed;
    tests["kirk_elliptic"] = kirk_elliptic;
    tests["kirk_missing_keys"] = kirk_missing_keys;
    tests["kirk_stops"] = kirk_stops;
}
