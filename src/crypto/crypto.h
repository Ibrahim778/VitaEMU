// The ciphers and compression the firmware containers use.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "common/bytes.h"

namespace vitaemu {

// AES-CBC without padding. The key is 16, 24 or 32 bytes, the IV 16, and the data a
// multiple of 16 bytes; anything else throws std::invalid_argument.
Bytes aes_cbc_decrypt(ByteSpan key, ByteSpan iv, ByteSpan data);
Bytes aes_cbc_encrypt(ByteSpan key, ByteSpan iv, ByteSpan data);

// AES-128-CTR with the IV as a 128-bit big-endian counter. Encrypts and decrypts.
Bytes aes128_ctr(ByteSpan key, ByteSpan iv, ByteSpan data);
Bytes aes_ctr_crypt(ByteSpan key, ByteSpan iv, ByteSpan data);  // the same with a key of any size

// AES-ECB without padding; the data is a multiple of 16 bytes.
Bytes aes_ecb_encrypt(ByteSpan key, ByteSpan data);
Bytes aes_ecb_decrypt(ByteSpan key, ByteSpan data);

// AES-CMAC (OMAC1), 16-byte tag. The key is 16 or 32 bytes.
Bytes aes_cmac(ByteSpan key, ByteSpan data);
// The end of one whose blocks so far left `chain`, 16 bytes (zeros: there were none); they are
// chained as in CBC. The key is of any size, and `rest` is not empty if there were some.
Bytes aes_cmac_end(ByteSpan key, ByteSpan chain, ByteSpan rest);

// DES with a key of 8 bytes, or triple DES (encrypt, decrypt, encrypt) with 16, whose first
// half is also the third key, or 24. No padding: the data is a multiple of 8 bytes. With an IV
// of 8 bytes the blocks are chained (CBC); without one, each is by itself.
Bytes des_encrypt(ByteSpan key, ByteSpan data, ByteSpan iv = {});
Bytes des_decrypt(ByteSpan key, ByteSpan data, ByteSpan iv = {});

// XTS-AES-128 over one data unit. tweak16 is the unit's tweak value before it is
// encrypted with tweak_key. The data is a multiple of 16 bytes, at least 16.
Bytes aes_xts128_encrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data);
Bytes aes_xts128_decrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data);

// SHA-1 digest, 20 bytes. Only for formats that ask for it.
Bytes sha1(ByteSpan data);

// A hash, SHA-1, SHA-224 or SHA-256, between two of its blocks of 64 bytes. An HMAC's begins with the
// key, of up to 64 bytes, as its first block, and has the key once more at its end.
struct HashState {
    std::array<std::uint32_t, 8> words{};  // SHA-1 has five
    std::uint64_t bytes = 0;               // that went into it
};
enum class HashKind { Sha1, Sha224, Sha256 };
HashState hash_begin(HashKind kind);
HashState hmac_begin(HashKind kind, ByteSpan key);
void hash_blocks(HashKind kind, HashState& state, ByteSpan blocks);  // whole blocks
Bytes hash_end(HashKind kind, const HashState& state, ByteSpan rest);
Bytes hmac_end(HashKind kind, const HashState& state, ByteSpan key, ByteSpan rest);
// As the console's engines keep one in memory: the eight words and the length, 40 bytes.
Bytes hash_kept(const HashState& state);
HashState hash_from(ByteSpan kept);

// SHA-256 digest, 32 bytes.
Bytes sha256(ByteSpan data);
Bytes hmac_sha256(ByteSpan key, ByteSpan data);

// SHA-256 fed in pieces.
class Sha256Stream {
public:
    Sha256Stream();
    ~Sha256Stream();
    Sha256Stream(Sha256Stream&&) noexcept;
    Sha256Stream& operator=(Sha256Stream&&) noexcept;
    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    void update(ByteSpan data);
    Bytes finish();  // 32 bytes; the stream cannot be used afterwards

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// What Bigmac's function 0x10000001 stores in a slave slot: the seed encrypted with
// AES-128-ECB under the first 16 bytes of the master slot. The key size is this
// project's reading (docs/STANDINS.md, 16); the device and the code that builds a
// console's data both call this, so they cannot disagree with each other.
Bytes bigmac_derive_slot(ByteSpan master_value, ByteSpan seed);

// A deterministic random bit generator (HMAC-DRBG over SHA-256).
class Random {
public:
    static Random from_host();               // seeded from the operating system
    static Random from_seed(ByteSpan seed);  // reproducible: same seed, same output
    Random(Random&&) noexcept;
    Random& operator=(Random&&) noexcept;
    Random(const Random&) = delete;
    Random& operator=(const Random&) = delete;
    ~Random();
    void fill(std::span<std::uint8_t> out);
    Bytes bytes(std::size_t n);

private:
    struct Impl;
    explicit Random(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// RSA-2048. Moduli, signatures and blocks are 256 bytes, big-endian.
struct RsaPublicKey {
    Bytes modulus;
    std::uint32_t exponent = 65537;
};
struct RsaPrivateKey {
    Bytes der;  // PKCS#1 RSAPrivateKey
    RsaPublicKey pub;
};
RsaPrivateKey rsa_generate_2048(Random& random);
RsaPrivateKey rsa_load_der(ByteSpan der);
// The raw operations: block^e mod n and block^d mod n.
Bytes rsa_public(const RsaPublicKey& key, ByteSpan block);
Bytes rsa_private(const RsaPrivateKey& key, ByteSpan block);
// PKCS#1 v1.5 signatures over a SHA-256 digest, with the standard SHA-256 DigestInfo.
Bytes rsa_sign_sha256(const RsaPrivateKey& key, ByteSpan digest32);
bool rsa_verify_sha256(const RsaPublicKey& key, ByteSpan digest32, ByteSpan signature);

// base^exponent mod modulus. All three are big-endian numbers of any length; the
// result is as long as the modulus. Throws std::invalid_argument for a modulus that
// is zero or even.
Bytes mod_exp(ByteSpan base, ByteSpan exponent, ByteSpan modulus);

// A short Weierstrass curve y^2 = x^3 + ax + b over a prime field, given by its numbers
// (there is no built-in curve). Numbers are big-endian, g is x then y. A point is x then y,
// each half of the string.
struct EcCurve {
    Bytes p, a, b, n, g;
};
// scalar * point, as long as the point, or as the curve's numbers if those are longer. Empty if
// the point is not on the curve or the scalar is not in [1, n).
// Throws std::invalid_argument for numbers that are no curve.
Bytes ec_multiply(const EcCurve& curve, ByteSpan scalar, ByteSpan point);
// ECDSA (FIPS 186-4) over `hash`; rs is r then s, each half.
bool ecdsa_verify(const EcCurve& curve, ByteSpan public_point, ByteSpan hash, ByteSpan rs);
// r then s, each as long as the private number. Empty if that is not in [1, n).
Bytes ecdsa_sign(const EcCurve& curve, ByteSpan private_number, ByteSpan hash, Random& random);

// zlib streams. Inflate stops at the end of the stream and ignores bytes after it;
// a stream that is corrupt, ends early, or expands past max_output throws FormatError.
// The default limit is far above any firmware segment and stops a crafted stream from
// exhausting memory.
inline constexpr std::size_t kDefaultInflateLimit = std::size_t{1} << 30;
Bytes zlib_inflate(ByteSpan data, std::size_t max_output = kDefaultInflateLimit);
Bytes zlib_deflate(ByteSpan data);

}  // namespace vitaemu
