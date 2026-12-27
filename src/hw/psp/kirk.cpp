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

Bytes kirk_own_key(ByteSpan console_seed, KirkOwnKey use) {
    const char* label = nullptr;
    switch (use) {
    case KirkOwnKey::Cipher: label = "KIRK key of this console"; break;
    case KirkOwnKey::Block: label = "KIRK key of this console for blocks"; break;
    case KirkOwnKey::PrivateKey: label = "KIRK key of this console for private numbers"; break;
    case KirkOwnKey::Certificate: label = "KIRK key of this console for certificates"; break;
    }
    const std::string text(label);  // with its closing zero
    Bytes key =
        hmac_sha256(console_seed, ByteSpan(reinterpret_cast<const std::uint8_t*>(text.c_str()), text.size() + 1));
    key.resize(16);
    return key;
}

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
        case 1:
        case 3: return decrypt_block();
        case 2: return bind_block();
        case 4: return cipher(true, false);
        case 5: return cipher(true, true);
        case 7: return cipher(false, false);
        case 8: return cipher(false, true);
        case 6:
        case 9:
            // Like 5 and 8, but the user has a part in it. Where that part stands and what it
            // does is not known, and nothing of the kernel's uses them.
            refuse("unknown KIRK command", "command " + std::to_string(command_) + ", whose input is not known");
        case 10: return check_header();
        case 11: return hash();
        case 12: key_pair(); return kOk;
        case 13: multiply(); return kOk;
        case 14: store(destination_, random_.bytes(20)); return kOk;
        case 15: return kOk;  // makes the random numbers ready; ours are
        case 16: return sign();
        case 17: return verify();
        case 18: return certificate();
        default: break;
        }
        // The register has five bits, and there are 18 commands.
        if (command_ > 0x1F)
            refuse("unknown KIRK command", "command " + std::to_string(command_));
        return kInvalidOperation;
    } catch (const std::invalid_argument& e) {
        refuse("unusable KIRK key", e.what());
    }
}

// What commands 1, 2, 3 and 10 take: a block that carries its own keys. They are wrapped with
// a key of the engine's for modes 1 and 2, and with this console's for 3. The block is checked
// by CMAC or, with the flag at 0x64, by signature.
struct Kirk::Block {
    Bytes data;              // from the header's start; the header alone if no more is asked for
    std::size_t body = 0;    // where the encrypted part starts
    std::uint32_t size = 0;  // of what is in it, without what fills it up
    Bytes plain;             // all of it
};

std::uint32_t Kirk::open(std::uint32_t mode, bool header_only, Block& block) {
    block.data = load(source_, 0x90);
    if (rd32(block.data, 0x60) != mode)
        return kInvalidMode;
    const std::uint32_t offset = rd32(block.data, 0x74);
    const bool is_signed = block.data[0x64] & 1;
    block.size = rd32(block.data, 0x70);
    if (block.size == 0)
        return kNoData;
    if (block.size > kLargest || offset > kLargest)
        refuse("unknown KIRK value", "command " + std::to_string(command_) + " with a size beyond memory");
    block.body = std::size_t{0x90} + offset;
    if (!header_only)
        block.data = load(source_, block.body + round16(block.size));

    const std::string name = "KIRK" + std::to_string(mode);
    const ByteSpan all(block.data);
    const ByteSpan checked_header = all.subspan(0x60, 0x30);
    const ByteSpan checked_data = all.subspan(0x60);
    Bytes body_key;
    Bytes mac_key;
    if (!is_signed || !header_only) {
        const Bytes master = mode == 3 ? kirk_own_key(seed_, KirkOwnKey::Block) : key(name + "_KEY", 16);
        const Bytes keys = aes_cbc_decrypt(master, kZeroIv, all.first(is_signed ? 16 : 32));
        body_key.assign(keys.begin(), keys.begin() + 16);
        mac_key.assign(keys.begin() + 16, keys.end());
    }
    if (is_signed) {
        const EcCurve c = curve("KIRK1_CURVE");
        const Bytes& signer = key(name + "_PUBLIC", 40);
        if (!ecdsa_verify(c, signer, sha1(checked_header), all.subspan(0x10, 40)))
            return kHeaderHash;
        if (!header_only && !ecdsa_verify(c, signer, sha1(checked_data), all.subspan(0x38, 40)))
            return kDataHash;
    } else {
        if (!std::ranges::equal(aes_cmac(mac_key, checked_header), all.subspan(0x20, 16)))
            return kHeaderHash;
        if (!header_only && !std::ranges::equal(aes_cmac(mac_key, checked_data), all.subspan(0x30, 16)))
            return kDataHash;
    }
    if (!header_only)
        block.plain = aes_cbc_decrypt(body_key, kZeroIv, all.subspan(block.body));
    return kOk;
}

// Command 1, and 3 for a block that command 2 wrote on this console.
std::uint32_t Kirk::decrypt_block() {
    Block block;
    if (const std::uint32_t error = open(command_, false, block))
        return error;
    store(destination_, ByteSpan(block.plain).first(block.size));
    return kOk;
}

// Command 2: a block that is the same for every console comes out as one for command 3, with
// random keys that only this console can unwrap.
std::uint32_t Kirk::bind_block() {
    if (const Bytes header = load(source_, 0x90); rd32(header, 0x60) == 2 && (header[0x64] & 1)) {
        refuse("KIRK signature",
               "command 2 with a signed block: its answer is signed with a private key of Sony's, "
               "which this emulator does not do");
    }
    Block block;
    if (const std::uint32_t error = open(2, false, block))
        return error;
    const Bytes keys = random_.bytes(32);  // for the data, for the CMACs
    const ByteSpan mac_key = ByteSpan(keys).subspan(16);
    Bytes& out = block.data;
    const auto put = [&](std::size_t at, const Bytes& bytes) {
        std::ranges::copy(bytes, out.begin() + static_cast<std::ptrdiff_t>(at));
    };
    out[0x60] = 3;
    put(block.body, aes_cbc_encrypt(ByteSpan(keys).first(16), kZeroIv, block.plain));
    put(0x00, aes_cbc_encrypt(kirk_own_key(seed_, KirkOwnKey::Block), kZeroIv, keys));
    put(0x20, aes_cmac(mac_key, ByteSpan(out).subspan(0x60, 0x30)));
    put(0x30, aes_cmac(mac_key, ByteSpan(out).subspan(0x60)));
    store(destination_, out);
    return kOk;
}

// Command 10: is this the header of a good block? The mode in it says of which command.
std::uint32_t Kirk::check_header() {
    const std::uint32_t mode = rd32(load(source_, 0x90), 0x60);
    if (mode < 1 || mode > 3)
        return kInvalidMode;
    Block block;
    return open(mode, true, block);
}

// Commands 4, 5, 7 and 8: AES-128-CBC with a zero IV behind a header of five words, {mode,
// 0, 0, key code, size}. The key is one of the engine's by its code, or this console's.
std::uint32_t Kirk::cipher(bool encrypt, bool fused) {
    Bytes header = load(source_, 0x14);
    if (rd32(header, 0) != (encrypt ? 4u : 5u))
        return kInvalidMode;
    const std::uint32_t code = rd32(header, 0x0C);
    const std::uint32_t size = rd32(header, 0x10);
    if (size == 0)
        return kNoData;
    if (size % 16 != 0)
        return kInvalidSize;
    if (size > kLargest)
        refuse("unknown KIRK value", "command " + std::to_string(command_) + " with a size beyond memory");
    Bytes aes;
    if (fused) {
        if (code != 0x100)
            refuse("unknown KIRK value", "command " + std::to_string(command_) + " with a key code that is not 0x100");
        aes = kirk_own_key(seed_, KirkOwnKey::Cipher);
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
    const auto top = std::ranges::find_if(c.n, [](std::uint8_t b) { return b != 0; });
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

// Command 16: a private number of 20 bytes, filled up to 32 and wrapped for this console, then
// a hash of 20. The signature is 40. A number that is none fails, as in the Vita's own service
// of this name.
std::uint32_t Kirk::sign() {
    const Bytes in = load(source_, 0x34);
    const ByteSpan all(in);
    const Bytes number = aes_cbc_decrypt(kirk_own_key(seed_, KirkOwnKey::PrivateKey), kZeroIv, all.first(32));
    const Bytes signature = ecdsa_sign(curve("KIRK_CURVE"), ByteSpan(number).first(20), all.subspan(32), random_);
    if (signature.empty())
        return kSignature;
    store(destination_, signature);
    return kOk;
}

// Command 17: public point of 40, hash of 20, signature of 40.
std::uint32_t Kirk::verify() {
    const Bytes in = load(source_, 100);
    const ByteSpan all(in);
    return ecdsa_verify(curve("KIRK_CURVE"), all.first(40), all.subspan(40, 20), all.subspan(60)) ? kOk : kSignature;
}

// Command 18: a certificate of 0xB8 bytes. It ends in the CMAC of the rest, encrypted; both
// with this console's key. So it says that the certificate was put on this console, not that
// the signature inside is good: that is command 17's to say. No certificate is made here.
std::uint32_t Kirk::certificate() {
    const Bytes in = load(source_, 0xB8);
    const ByteSpan all(in);
    const Bytes own = kirk_own_key(seed_, KirkOwnKey::Certificate);
    return aes_cbc_decrypt(own, kZeroIv, all.subspan(0xA8)) == aes_cmac(own, all.first(0xA8)) ? kOk : kSignature;
}

}  // namespace vitaemu
