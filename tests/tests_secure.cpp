// The big-number unit, and the syscon's handshakes and sealed storage.
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/diagnostics.h"
#include "crypto/crypto.h"
#include "hw/cmep/bignum.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

// Drives the unit the way second_loader does (sl/rsa_srvk.c, bignumModExpStep):
// operands are big-endian byte strings, loaded least significant word first.
struct BignumRig {
    Diagnostics diag;
    Bignum unit{diag};
    int done = 0;
    BignumRig() {
        unit.on_done = [this] { done++; };
    }
    static std::uint32_t word_from_end(ByteSpan be, std::size_t i) {  // i-th least significant word
        const std::size_t at = be.size() - 4 * (i + 1);
        return (std::uint32_t{be[at]} << 24) | (std::uint32_t{be[at + 1]} << 16) | (std::uint32_t{be[at + 2]} << 8) |
               be[at + 3];
    }
    void load(Addr at, ByteSpan be) {
        for (std::size_t i = 0; i < be.size() / 4; i++)
            unit.write(at + 4 * static_cast<Addr>(i), 4, word_from_end(be, i));
    }
    void start(unsigned mod_words, unsigned exp_words) {
        unit.write(0x800, 4, 0x90000000u | (mod_words << 18) | (exp_words << 9));
    }
    void exponent(ByteSpan be) {  // most significant word first
        for (std::size_t i = 0; i < be.size(); i += 4)
            unit.write(0x808, 4,
                       (std::uint32_t{be[i]} << 24) | (std::uint32_t{be[i + 1]} << 16) |
                           (std::uint32_t{be[i + 2]} << 8) | be[i + 3]);
    }
    Bytes result(unsigned words) {
        Bytes be(4 * words);
        for (unsigned i = 0; i < words; i++) {
            const std::uint32_t w = unit.read(0x508 + 4 * i, 4);
            const std::size_t at = be.size() - 4 * (i + 1);
            be[at] = static_cast<std::uint8_t>(w >> 24);
            be[at + 1] = static_cast<std::uint8_t>(w >> 16);
            be[at + 2] = static_cast<std::uint8_t>(w >> 8);
            be[at + 3] = static_cast<std::uint8_t>(w);
        }
        return be;
    }
    Bytes run(ByteSpan base, ByteSpan exp, ByteSpan modulus) {
        load(0x108, base);
        load(0x400, modulus);
        start(static_cast<unsigned>(modulus.size() / 4), static_cast<unsigned>(exp.size() / 4));
        exponent(exp);
        return result(static_cast<unsigned>(modulus.size() / 4));
    }
};

Bytes be_number(std::size_t bytes, std::uint32_t value) {
    Bytes b(bytes, 0);
    for (std::size_t i = 0; i < 4 && i < bytes; i++)
        b[bytes - 1 - i] = static_cast<std::uint8_t>(value >> (8 * i));
    return b;
}

void crypto_mod_exp() {
    // 4^13 mod 497 = 445.
    CHECK(mod_exp(be_number(2, 4), be_number(1, 13), be_number(2, 497)) == be_number(2, 445));
    // The result is as long as the modulus, whatever the operand lengths.
    CHECK(mod_exp(be_number(8, 4), be_number(4, 13), be_number(12, 497)) == be_number(12, 445));
    CHECK(mod_exp(be_number(4, 0), be_number(4, 5), be_number(4, 497)) == be_number(4, 0));
    CHECK(mod_exp(be_number(4, 7), be_number(4, 0), be_number(4, 497)) == be_number(4, 1));
    // It is RSA's public operation.
    Random random = Random::from_seed(Bytes{9, 9, 9});
    const RsaPrivateKey key = rsa_generate_2048(random);
    const Bytes signature = rsa_sign_sha256(key, Bytes(32, 0x5C));
    CHECK(mod_exp(signature, be_number(4, 65537), key.pub.modulus) == rsa_public(key.pub, signature));
    // An even or zero modulus has no answer here.
    CHECK(throws<std::invalid_argument>([] { (void)mod_exp(be_number(4, 3), be_number(4, 3), be_number(4, 496)); }));
    CHECK(throws<std::invalid_argument>([] { (void)mod_exp(be_number(4, 3), be_number(4, 3), be_number(4, 0)); }));
    CHECK(throws<std::invalid_argument>([] { (void)mod_exp(be_number(4, 3), be_number(4, 3), Bytes{}); }));
}

void bignum_modexp_sequence() {
    Random random = Random::from_seed(Bytes{4, 2});
    const RsaPrivateKey key = rsa_generate_2048(random);
    const Bytes signature = rsa_sign_sha256(key, Bytes(32, 0xA7));
    const Bytes expected = rsa_public(key.pub, signature);
    BignumRig rig;
    CHECK(rig.unit.read(0x804, 4) == 0);
    rig.load(0x108, signature);
    rig.load(0x400, key.pub.modulus);
    CHECK(rig.unit.read(0x804, 4) == 0 && rig.done == 0);
    rig.start(64, 1);
    // Not busy, no error, waiting for the exponent.
    CHECK(rig.unit.read(0x804, 4) == 0x04000000);
    rig.exponent(be_number(4, 65537));
    // Finished: the result's length in words, nothing else; the done flag raised once.
    CHECK(rig.unit.read(0x804, 4) == (64u << 16) && rig.done == 1 && rig.unit.operations() == 1);
    CHECK(rig.result(64) == expected);
    CHECK(rig.result(64) == expected);  // reading does not consume it
    // An exponent given as 64 words, most significant first, is the same number.
    BignumRig wide;
    wide.load(0x108, signature);
    wide.load(0x400, key.pub.modulus);
    wide.start(64, 64);
    for (int i = 0; i < 63; i++) {
        wide.unit.write(0x808, 4, 0);
        CHECK(wide.unit.read(0x804, 4) == 0x04000000 && wide.done == 0);
    }
    wide.unit.write(0x808, 4, 65537);
    CHECK(wide.unit.read(0x804, 4) == (64u << 16) && wide.result(64) == expected && wide.done == 1);
    // A second operation on the same unit.
    CHECK(rig.run(expected, be_number(4, 1), key.pub.modulus) == expected && rig.done == 2);
    // Small numbers: three words is the least the driver accepts.
    BignumRig small;
    CHECK(small.run(be_number(12, 4), be_number(4, 13), be_number(12, 497)) == be_number(12, 445));
    CHECK(small.unit.read(0x804, 4) == (3u << 16));
    // Reset forgets everything.
    rig.unit.reset();
    CHECK(rig.unit.read(0x804, 4) == 0);
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x508, 4); }));
    CHECK(!rig.diag.stopped());
}

// With a clock it is busy for as long as the wiki's authors measured.
void bignum_takes_time() {
    const auto takes = [](unsigned words, const Bytes& exponent, std::uint64_t hz) {
        BignumRig rig;
        Scheduler scheduler;
        unsigned alarms = 0;
        rig.unit.take_time(scheduler, [&] { return scheduler.now() + 500; }, [&] { return hz; }, [&] { alarms++; });
        rig.load(0x108, be_number(4 * words, 4));
        rig.load(0x400, be_number(4 * words, 497));
        rig.start(words, static_cast<unsigned>(exponent.size() / 4));
        CHECK(scheduler.until_next_event() == UINT64_MAX);
        rig.exponent(exponent);
        CHECK(rig.unit.read(0x804, 4) == 0x80000000 && alarms == 1 && rig.done == 0);
        CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x508, 4); }) &&
              throws<UnmappedOffset>([&] { rig.unit.write(0x108, 4, 1); }));
        const Picoseconds left = scheduler.until_next_event();
        scheduler.advance(left - 1);
        CHECK(rig.unit.read(0x804, 4) == 0x80000000 && rig.done == 0);
        scheduler.advance(1);
        CHECK(rig.unit.read(0x804, 4) == words << 16 && rig.done == 1);
        return (left - 500) / 1000;  // ns
    };
    CHECK(takes(64, be_number(4, 65537), 110'700'000) / 1000 == 1650);  // measured: 1651 us
    CHECK(takes(64, be_number(8, 65537), 110'700'000) / 1000 == 1650);  // zeros in front cost nothing
    CHECK(takes(64, be_number(4, 65537), 55'350'000) / 1000 == 3301);
    CHECK(takes(3, be_number(4, 13), 100'000'000) == 7 * (18 + 66 + 18) * 10);  // four bits, three of them set
    Bytes whole(8, 0);
    whole[3] = 1;  // 33 bits, one of them set
    CHECK(takes(3, whole, 100'000'000) == 34 * 102 * 10);
    // A reset ends it.
    BignumRig rig;
    Scheduler scheduler;
    rig.unit.take_time(scheduler, [&] { return scheduler.now(); }, [] { return std::uint64_t{1'000'000}; }, [] {});
    rig.load(0x400, be_number(12, 497));
    rig.start(3, 1);
    rig.exponent(be_number(4, 13));
    rig.unit.reset();
    CHECK(scheduler.until_next_event() == UINT64_MAX && rig.unit.read(0x804, 4) == 0);
    // A processor that is behind the machine's clock: what is over already comes at once.
    scheduler.advance(2'000'000'000'000);
    rig.unit.take_time(
        scheduler, [&] { return scheduler.now() - 1'000'000'000'000; }, [] { return std::uint64_t{1'000'000}; }, [] {});
    rig.load(0x400, be_number(12, 497));
    rig.start(3, 1);
    rig.exponent(be_number(4, 13));
    CHECK(scheduler.until_next_event() == 0);
}

void bignum_bad_use() {
    // A modulus with no inverse (even): the error bit, no result, no done flag.
    BignumRig even;
    even.load(0x108, be_number(12, 4));
    even.load(0x400, be_number(12, 496));
    even.start(3, 1);
    even.exponent(be_number(4, 13));
    CHECK(even.unit.read(0x804, 4) == 0x02000000 && even.done == 0);
    CHECK(throws<UnmappedOffset>([&] { (void)even.unit.read(0x508, 4); }));
    // Starting again clears the error.
    CHECK(even.run(be_number(12, 4), be_number(4, 13), be_number(12, 497)) == be_number(12, 445));
    // Lengths outside what the unit holds: an error at once.
    for (const auto& [mod_words, exp_words] : std::vector<std::pair<unsigned, unsigned>>{{0, 1}, {0x43, 1}, {64, 0}}) {
        BignumRig rig;
        rig.start(mod_words, exp_words);
        CHECK(rig.unit.read(0x804, 4) == 0x02000000);
        CHECK(throws<UnmappedOffset>([&] { rig.unit.write(0x808, 4, 1); }));
    }
    // A control value the driver never writes is not modelled.
    for (std::uint32_t control : {0x80000000u | (64u << 18) | (1u << 9), 0x10000000u | (64u << 18) | (1u << 9),
                                  0x90000001u | (64u << 18) | (1u << 9), 0x98000000u | (64u << 18) | (1u << 9), 0u}) {
        BignumRig rig;
        CHECK(throws<UnmappedOffset>([&] { rig.unit.write(0x800, 4, control); }));
        CHECK(rig.unit.read(0x804, 4) == 0);
    }
    BignumRig rig;
    // An exponent word nobody asked for; reading a result that does not exist.
    CHECK(throws<UnmappedOffset>([&] { rig.unit.write(0x808, 4, 1); }));
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x508, 4); }));
    // Operands are write-only, the result read-only, and everything is a word wide.
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x108, 4); }));
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x400, 4); }));
    CHECK(throws<UnmappedOffset>([&] { rig.unit.write(0x508, 4, 0); }));
    CHECK(throws<UnmappedOffset>([&] { rig.unit.write(0x108, 1, 0); }));
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x804, 2); }));
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x800, 4); }));
    // Outside the three operand areas and the three registers there is nothing.
    for (Addr o : {Addr{0x000}, Addr{0x100}, Addr{0x104}, Addr{0x108 + 4 * 0x42}, Addr{0x3FC}, Addr{0x508 + 4 * 0x42},
                   Addr{0x7FC}, Addr{0x80C}, Addr{0xFFC}, Addr{0x10A}}) {
        CHECK(throws<UnmappedOffset>([&] { rig.unit.write(o, 4, 0); }));
        CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(o, 4); }));
    }
    // A result is only as long as its modulus.
    CHECK(rig.run(be_number(12, 4), be_number(4, 13), be_number(12, 497)) == be_number(12, 445));
    CHECK(throws<UnmappedOffset>([&] { (void)rig.unit.read(0x508 + 12, 4); }));
    CHECK(!rig.diag.stopped());
}

}  // namespace

void register_secure_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["crypto_mod_exp"] = crypto_mod_exp;
    tests["bignum_modexp_sequence"] = bignum_modexp_sequence;
    tests["bignum_takes_time"] = bignum_takes_time;
    tests["bignum_bad_use"] = bignum_bad_use;
}
