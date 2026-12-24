#include "hw/psp/kirk.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace vitaemu {

namespace {

enum Register : Addr {
    kReset = 0x08,
    kPhase = 0x0C,
    kCommand = 0x10,
    kResult = 0x14,
    kStatus = 0x1C,
    kEnable = 0x20,   // the status bits that raise the interrupt: set here
    kDisable = 0x24,  // and cleared here
    kEndStatus = 0x28,
    kSource = 0x2C,
    kDestination = 0x30,
};
// Status bits: phase 1 done 0x01, phase 2 done 0x02, phase 2 wanted 0x10, and 0x20, which
// the drivers take for an error.
constexpr std::uint32_t kDone = 0x01, kStatusBits = 0x33;
// More than the PSP has of memory: a size beyond this is nobody's data.
constexpr std::uint32_t kLargest = 0x0400'0000;

const Bytes kZeroIv(16);

std::uint32_t round16(std::uint32_t n) { return (n + 15) & ~15u; }

Random random_of(const Bytes& seed) {
    static const char label[] = "KIRK random numbers";
    return Random::from_seed(hmac_sha256(seed, ByteSpan(reinterpret_cast<const std::uint8_t*>(label), sizeof label)));
}

}  // namespace

Kirk::Kirk(Bus& memory, std::function<void(bool)> interrupt, KeyStore keys, Bytes console_seed, Diagnostics& diag)
    : memory_(memory),
      interrupt_(std::move(interrupt)),
      keys_(std::move(keys)),
      seed_(std::move(console_seed)),
      diag_(diag),
      random_(random_of(seed_)) {}

void Kirk::set_keys(KeyStore keys, Bytes console_seed) {
    keys_ = std::move(keys);
    seed_ = std::move(console_seed);
    random_ = random_of(seed_);
}

void Kirk::reset() {
    command_ = result_ = status_ = enabled_ = source_ = destination_ = 0;
    random_ = random_of(seed_);
    update();
}

void Kirk::update() {
    const bool level = (status_ & enabled_) != 0;
    if (level == level_)
        return;
    level_ = level;
    interrupt_(level);
}

void Kirk::refuse(const char* kind, const std::string& why) {
    diag_.stop(kind, "KIRK: " + why);
    throw UnmappedOffset(name(), offset_);
}

std::uint32_t Kirk::read(Addr offset, unsigned size) {
    if (size == 4) {
        switch (offset) {
        case kReset: return 0;  // a reset is over at once
        case kResult: return result_;
        case kStatus: return status_;
        default: break;
        }
    }
    throw UnmappedOffset(name(), offset);
}

void Kirk::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    offset_ = offset;
    const auto bits = [&] {
        if (value & ~kStatusBits)
            refuse("unknown KIRK value", "a status pattern with a bit it does not have");
        return value;
    };
    switch (offset) {
    case kReset:
        if (value != 1)
            refuse("unknown KIRK value", "reset register written with another value than 1");
        status_ = result_ = 0;
        break;
    case kPhase:
        // Phase 2 follows only the status bit 0x10, with which the engine asks for it.
        // What makes it ask is not known, so it never does here.
        if (value == 2)
            refuse("unknown KIRK value", "phase 2 started without having been asked for");
        if (value != 1)
            refuse("unknown KIRK value", "phase register written with another value than 1 or 2");
        result_ = run();  // no time passes
        status_ = kDone;
        break;
    case kCommand: command_ = value; break;
    case kEnable: enabled_ |= bits(); break;
    case kDisable: enabled_ &= ~bits(); break;
    case kEndStatus: status_ &= ~bits(); break;
    case kSource: source_ = value; break;
    case kDestination: destination_ = value; break;
    default: throw UnmappedOffset(name(), offset);
    }
    update();
}

Bytes Kirk::load(std::uint32_t address, std::size_t size) {
    Bytes out(size);
    if (!memory_.read_block(address, out))
        refuse("KIRK bus error", "command " + std::to_string(command_) + " reads outside one memory");
    return out;
}

void Kirk::store(std::uint32_t address, ByteSpan data) {
    if (!memory_.write_block(address, data))
        refuse("KIRK bus error", "command " + std::to_string(command_) + " writes outside one memory");
}

const Bytes& Kirk::key(const std::string& name, std::size_t size) {
    const Bytes* value = keys_.named(name);
    if (!value)
        refuse("missing key", "command " + std::to_string(command_) + " needs " + name + ", which no key file has");
    if (value->size() != size)
        refuse("missing key", name + " in the key file is not " + std::to_string(size) + " bytes");
    return *value;
}

EcCurve Kirk::curve(const std::string& prefix) {
    return {key(prefix + "_P", 20), key(prefix + "_A", 20), key(prefix + "_B", 20), key(prefix + "_N", 20),
            key(prefix + "_G", 40)};
}

std::uint32_t Kirk::run() {
    try {
        switch (command_) {
        case 1: return decrypt_block();
        case 4: return cipher(true, false);
        case 5: return cipher(true, true);
        case 7: return cipher(false, false);
        case 8: return cipher(false, true);
        case 11: return hash();
        case 12: key_pair(); return kOk;
        case 13: multiply(); return kOk;
        case 14: store(destination_, random_.bytes(20)); return kOk;
        case 15: return kOk;  // makes the random numbers ready; ours are
        case 17: return verify();
        default: refuse("unknown KIRK command", "command " + std::to_string(command_));
        }
    } catch (const std::invalid_argument& e) {
        refuse("unusable KIRK key", e.what());
    }
}

// Command 1: a block that carries its own keys, itself under the engine's. It is checked
// by CMAC or, with the flag at 0x64, by signature.
std::uint32_t Kirk::decrypt_block() {
    const Bytes header = load(source_, 0x90);
    if (rd32(header, 0x60) != 1)
        return kInvalidMode;
    const std::uint32_t size = rd32(header, 0x70), offset = rd32(header, 0x74);
    if (size == 0)
        return kNoData;
    if (size > kLargest || offset > kLargest)
        refuse("unknown KIRK value", "command 1 with a size beyond memory");
    const Bytes block = load(source_, std::size_t{0x90} + offset + round16(size));
    const ByteSpan all(block);
    const ByteSpan checked_header = all.subspan(0x60, 0x30), checked_data = all.subspan(0x60);
    const Bytes& master = key("KIRK1_KEY", 16);

    Bytes body_key;
    if (header[0x64] & 1) {
        body_key = aes_cbc_decrypt(master, kZeroIv, all.first(16));
        const EcCurve c = curve("KIRK1_CURVE");
        const Bytes& signer = key("KIRK1_PUBLIC", 40);
        if (!ecdsa_verify(c, signer, sha1(checked_header), all.subspan(0x10, 40)))
            return kHeaderHash;
        if (!ecdsa_verify(c, signer, sha1(checked_data), all.subspan(0x38, 40)))
            return kDataHash;
    } else {
        const Bytes keys = aes_cbc_decrypt(master, kZeroIv, all.first(32));
        body_key.assign(keys.begin(), keys.begin() + 16);
        const ByteSpan mac_key = ByteSpan(keys).subspan(16);
        if (!std::ranges::equal(aes_cmac(mac_key, checked_header), all.subspan(0x20, 16)))
            return kHeaderHash;
        if (!std::ranges::equal(aes_cmac(mac_key, checked_data), all.subspan(0x30, 16)))
            return kDataHash;
    }
    const Bytes plain = aes_cbc_decrypt(body_key, kZeroIv, all.subspan(std::size_t{0x90} + offset, round16(size)));
    store(destination_, ByteSpan(plain).first(size));
    return kOk;
}

// Commands 4, 5, 7 and 8: AES-128-CBC with a zero IV behind a header of five words, {mode,
// 0, 0, key code, size}. The key is one of the engine's by its code, or this console's.
std::uint32_t Kirk::cipher(bool encrypt, bool fused) {
    Bytes header = load(source_, 0x14);
    if (rd32(header, 0) != (encrypt ? 4u : 5u))
        return kInvalidMode;
    const std::uint32_t code = rd32(header, 0x0C), size = rd32(header, 0x10);
    if (size == 0)
        return kNoData;
    if (size % 16 != 0 || size > kLargest)
        refuse("unknown KIRK value", "command " + std::to_string(command_) + " with a size of " + std::to_string(size));
    Bytes aes;
    if (fused) {
        if (code != 0x100)
            refuse("unknown KIRK value", "command " + std::to_string(command_) + " with a key code that is not 0x100");
        static const char label[] = "KIRK key of this console";
        aes = hmac_sha256(seed_, ByteSpan(reinterpret_cast<const std::uint8_t*>(label), sizeof label));
        aes.resize(16);
    } else {
        if (code > 0xFF)
            return kInvalidSeed;
        char name[16];
        std::snprintf(name, sizeof name, "KIRK7_KEY_%02X", static_cast<unsigned>(code));
        aes = key(name, 16);
    }
    const Bytes data = load(source_ + 0x14, size);
    if (!encrypt) {
        store(destination_, aes_cbc_decrypt(aes, kZeroIv, data));
        return kOk;
    }
    header[0] = 5;  // what comes out is ready to be decrypted
    const Bytes out = aes_cbc_encrypt(aes, kZeroIv, data);
    header.insert(header.end(), out.begin(), out.end());
    store(destination_, header);
    return kOk;
}

// Command 11: SHA-1 of the bytes behind a word that counts them.
std::uint32_t Kirk::hash() {
    const std::uint32_t size = rd32(load(source_, 4), 0);
    if (size == 0)
        return kNoData;
    if (size > kLargest)
        refuse("unknown KIRK value", "command 11 with a size beyond memory");
    store(destination_, sha1(load(source_ + 4, size)));
    return kOk;
}

// Command 12: a private number of 20 bytes, then its point of 40.
void Kirk::key_pair() {
    const EcCurve c = curve("KIRK_CURVE");
    std::uint8_t mask = 0xFF;
    const auto top = std::find_if(c.n.begin(), c.n.end(), [](std::uint8_t b) { return b != 0; });
    while (top != c.n.end() && (mask >> 1) >= *top)
        mask >>= 1;
    const std::size_t first = static_cast<std::size_t>(top - c.n.begin());
    for (unsigned tries = 0; tries < 1000; tries++) {
        Bytes d = random_.bytes(20);
        std::fill_n(d.begin(), first, std::uint8_t{0});
        if (first < d.size())
            d[first] &= mask;
        const Bytes point = ec_multiply(c, d, c.g);
        if (point.empty())
            continue;  // not below the order, or 0
        d.insert(d.end(), point.begin(), point.end());
        store(destination_, d);
        return;
    }
    refuse("unusable KIRK key", "KIRK_CURVE_N gives no private number");
}

// Command 13: a number of 20 bytes times a point of 40.
void Kirk::multiply() {
    const Bytes in = load(source_, 60);
    const Bytes point = ec_multiply(curve("KIRK_CURVE"), ByteSpan(in).first(20), ByteSpan(in).subspan(20));
    if (point.empty())
        refuse("unknown KIRK value", "command 13 with a number or a point that is not of the curve");
    store(destination_, point);
}

// Command 17: public point of 40, hash of 20, signature of 40.
std::uint32_t Kirk::verify() {
    const Bytes in = load(source_, 100);
    const ByteSpan all(in);
    return ecdsa_verify(curve("KIRK_CURVE"), all.first(40), all.subspan(40, 20), all.subspan(60)) ? kOk : kSignature;
}

}  // namespace vitaemu
