#include "crypto/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>

#include <string>

#define MBEDTLS_ALLOW_PRIVATE_ACCESS  // the state of a hash between its blocks
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/cipher.h>
#include <mbedtls/cmac.h>
#include <mbedtls/des.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/hmac_drbg.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <miniz.h>

namespace vitaemu {

namespace {

struct AesContext {
    mbedtls_aes_context ctx{};
    AesContext() { mbedtls_aes_init(&ctx); }
    ~AesContext() { mbedtls_aes_free(&ctx); }
    AesContext(const AesContext&) = delete;
    AesContext& operator=(const AesContext&) = delete;
    AesContext(AesContext&&) = delete;
    AesContext& operator=(AesContext&&) = delete;
};

void check_cbc_arguments(ByteSpan key, ByteSpan iv, ByteSpan data) {
    if (key.size() != 16 && key.size() != 24 && key.size() != 32)
        throw std::invalid_argument("AES key must be 16, 24 or 32 bytes");
    if (iv.size() != 16)
        throw std::invalid_argument("AES IV must be 16 bytes");
    if (data.size() % 16 != 0)
        throw std::invalid_argument("AES-CBC data must be a multiple of 16 bytes");
}

Bytes aes_cbc(ByteSpan key, ByteSpan iv, ByteSpan data, bool encrypt) {
    check_cbc_arguments(key, iv, data);
    AesContext aes;
    const auto bits = static_cast<unsigned>(key.size() * 8);
    const int set = encrypt ? mbedtls_aes_setkey_enc(&aes.ctx, key.data(), bits)
                            : mbedtls_aes_setkey_dec(&aes.ctx, key.data(), bits);
    if (set != 0)
        throw std::runtime_error("AES key setup failed");
    std::array<unsigned char, 16> chain{};
    std::memcpy(chain.data(), iv.data(), 16);
    Bytes out(data.size());
    if (!data.empty() && mbedtls_aes_crypt_cbc(&aes.ctx, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                               data.size(), chain.data(), data.data(), out.data()) != 0)
        throw std::runtime_error("AES-CBC failed");
    return out;
}

}  // namespace

Bytes aes_cbc_decrypt(ByteSpan key, ByteSpan iv, ByteSpan data) { return aes_cbc(key, iv, data, false); }
Bytes aes_cbc_encrypt(ByteSpan key, ByteSpan iv, ByteSpan data) { return aes_cbc(key, iv, data, true); }

Bytes aes128_ctr(ByteSpan key, ByteSpan iv, ByteSpan data) {
    if (key.size() != 16)
        throw std::invalid_argument("AES-128-CTR needs a 16-byte key");
    return aes_ctr_crypt(key, iv, data);
}

Bytes aes_ctr_crypt(ByteSpan key, ByteSpan iv, ByteSpan data) {
    if (iv.size() != 16)
        throw std::invalid_argument("AES-CTR needs a 16-byte IV");
    AesContext aes;
    if (mbedtls_aes_setkey_enc(&aes.ctx, key.data(), static_cast<unsigned>(key.size() * 8)) != 0)
        throw std::runtime_error("AES key setup failed");
    std::array<unsigned char, 16> counter{};
    std::array<unsigned char, 16> stream{};
    std::memcpy(counter.data(), iv.data(), 16);
    std::size_t offset = 0;
    Bytes out(data.size());
    if (!data.empty() && mbedtls_aes_crypt_ctr(&aes.ctx, data.size(), &offset, counter.data(), stream.data(),
                                               data.data(), out.data()) != 0)
        throw std::runtime_error("AES-CTR failed");
    return out;
}

namespace {
Bytes aes_ecb(ByteSpan key, ByteSpan data, bool encrypt) {
    if (key.size() != 16 && key.size() != 24 && key.size() != 32)
        throw std::invalid_argument("AES key must be 16, 24 or 32 bytes");
    if (data.size() % 16 != 0)
        throw std::invalid_argument("AES-ECB data must be a multiple of 16 bytes");
    AesContext aes;
    const auto bits = static_cast<unsigned>(key.size() * 8);
    if ((encrypt ? mbedtls_aes_setkey_enc(&aes.ctx, key.data(), bits)
                 : mbedtls_aes_setkey_dec(&aes.ctx, key.data(), bits)) != 0)
        throw std::runtime_error("AES key setup failed");
    Bytes out(data.size());
    for (std::size_t i = 0; i < data.size(); i += 16) {
        if (mbedtls_aes_crypt_ecb(&aes.ctx, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, data.data() + i,
                                  out.data() + i) != 0)
            throw std::runtime_error("AES-ECB failed");
    }
    return out;
}
}  // namespace

Bytes aes_ecb_encrypt(ByteSpan key, ByteSpan data) { return aes_ecb(key, data, true); }
Bytes aes_ecb_decrypt(ByteSpan key, ByteSpan data) { return aes_ecb(key, data, false); }

Bytes aes_cmac(ByteSpan key, ByteSpan data) {
    if (key.size() != 16 && key.size() != 32)
        throw std::invalid_argument("AES-CMAC key must be 16 or 32 bytes");
    const mbedtls_cipher_info_t* info =
        mbedtls_cipher_info_from_type(key.size() == 16 ? MBEDTLS_CIPHER_AES_128_ECB : MBEDTLS_CIPHER_AES_256_ECB);
    Bytes out(16);
    static const std::uint8_t none = 0;
    if (!info || mbedtls_cipher_cmac(info, key.data(), key.size() * 8, data.empty() ? &none : data.data(), data.size(),
                                     out.data()) != 0)
        throw std::runtime_error("AES-CMAC failed");
    return out;
}

Bytes aes_cmac_end(ByteSpan key, ByteSpan chain, ByteSpan rest) {
    if ((key.size() != 16 && key.size() != 24 && key.size() != 32) || chain.size() != 16)
        throw std::invalid_argument("AES-CMAC takes a key of 16, 24 or 32 bytes and a state of 16");
    const int bits = static_cast<int>(key.size() * 8);
    Bytes out(16);
    mbedtls_cipher_context_t ctx;
    mbedtls_cipher_init(&ctx);
    bool good = mbedtls_cipher_setup(
                    &ctx, mbedtls_cipher_info_from_values(MBEDTLS_CIPHER_ID_AES, bits, MBEDTLS_MODE_ECB)) == 0 &&
                mbedtls_cipher_cmac_starts(&ctx, key.data(), key.size() * 8) == 0;
    if (good) {
        std::memcpy(ctx.cmac_ctx->state, chain.data(), 16);
        static const std::uint8_t none = 0;
        good = mbedtls_cipher_cmac_update(&ctx, rest.empty() ? &none : rest.data(), rest.size()) == 0 &&
               mbedtls_cipher_cmac_finish(&ctx, out.data()) == 0;
    }
    mbedtls_cipher_free(&ctx);
    if (!good)
        throw std::runtime_error("AES-CMAC failed");
    return out;
}

namespace {
Bytes des(ByteSpan key, ByteSpan data, ByteSpan iv, bool encrypt) {
    if ((key.size() != 8 && key.size() != 16 && key.size() != 24) || (!iv.empty() && iv.size() != 8) || data.size() % 8)
        throw std::invalid_argument("DES takes a key of 8, 16 or 24 bytes, an IV of 8 and whole blocks");
    // With one key three times, triple DES is DES.
    std::uint8_t keys[24];
    for (std::size_t n = 0; n < sizeof keys; n++)
        keys[n] = key[n % key.size()];
    mbedtls_des3_context ctx;
    mbedtls_des3_init(&ctx);
    int rc = encrypt ? mbedtls_des3_set3key_enc(&ctx, keys) : mbedtls_des3_set3key_dec(&ctx, keys);
    Bytes out(data.size());
    Bytes chain(iv.begin(), iv.end());
    if (rc == 0 && !iv.empty()) {
        rc = mbedtls_des3_crypt_cbc(&ctx, encrypt ? MBEDTLS_DES_ENCRYPT : MBEDTLS_DES_DECRYPT, data.size(),
                                    chain.data(), data.data(), out.data());
    }
    for (std::size_t at = 0; rc == 0 && iv.empty() && at < data.size(); at += 8)
        rc = mbedtls_des3_crypt_ecb(&ctx, data.data() + at, out.data() + at);
    mbedtls_des3_free(&ctx);
    mbedtls_platform_zeroize(keys, sizeof keys);
    if (rc != 0)
        throw std::runtime_error("DES failed");
    return out;
}
}  // namespace

Bytes des_encrypt(ByteSpan key, ByteSpan data, ByteSpan iv) { return des(key, data, iv, true); }
Bytes des_decrypt(ByteSpan key, ByteSpan data, ByteSpan iv) { return des(key, data, iv, false); }

namespace {
Bytes aes_xts128(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data, bool encrypt) {
    if (data_key.size() != 16 || tweak_key.size() != 16 || tweak16.size() != 16)
        throw std::invalid_argument("XTS-AES-128 takes two 16-byte keys and a 16-byte tweak");
    if (data.size() < 16 || data.size() % 16 != 0)
        throw std::invalid_argument("XTS data must be a multiple of 16 bytes, at least 16");
    std::uint8_t key[32];
    std::memcpy(key, data_key.data(), 16);
    std::memcpy(key + 16, tweak_key.data(), 16);
    mbedtls_aes_xts_context ctx;
    mbedtls_aes_xts_init(&ctx);
    const int rc_key =
        encrypt ? mbedtls_aes_xts_setkey_enc(&ctx, key, 256) : mbedtls_aes_xts_setkey_dec(&ctx, key, 256);
    Bytes out(data.size());
    const int rc = rc_key ? rc_key
                          : mbedtls_aes_crypt_xts(&ctx, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                                  data.size(), tweak16.data(), data.data(), out.data());
    mbedtls_aes_xts_free(&ctx);
    mbedtls_platform_zeroize(key, sizeof key);
    if (rc != 0)
        throw std::runtime_error("XTS-AES failed");
    return out;
}
}  // namespace

Bytes aes_xts128_encrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data) {
    return aes_xts128(data_key, tweak_key, tweak16, data, true);
}
Bytes aes_xts128_decrypt(ByteSpan data_key, ByteSpan tweak_key, ByteSpan tweak16, ByteSpan data) {
    return aes_xts128(data_key, tweak_key, tweak16, data, false);
}

Bytes sha1(ByteSpan data) {
    Bytes out(20);
    if (mbedtls_sha1(data.data(), data.size(), out.data()) != 0)
        throw std::runtime_error("SHA-1 failed");
    return out;
}

namespace {
// Goes on from `state` with `data`. With `end`, gives the digest; without, `state` is moved on.
template <class Context>
Bytes hash_on(Context& ctx, HashState& state, ByteSpan data, bool end,
              int (*update)(Context*, const unsigned char*, std::size_t), int (*finish)(Context*, unsigned char*)) {
    std::copy_n(state.words.begin(), std::size(ctx.state), ctx.state);
    ctx.total[0] = static_cast<std::uint32_t>(state.bytes);
    ctx.total[1] = static_cast<std::uint32_t>(state.bytes >> 32);
    if (update(&ctx, data.data(), data.size()) != 0)
        throw std::runtime_error("a hash failed");
    Bytes digest(end ? 4 * std::size(ctx.state) : 0);
    std::copy_n(ctx.state, std::size(ctx.state), state.words.begin());
    state.bytes += data.size();
    if (end && finish(&ctx, digest.data()) != 0)
        throw std::runtime_error("a hash failed");
    return digest;
}

Bytes hash_on(HashKind kind, HashState& state, ByteSpan data, bool end) {
    if (state.bytes % 64 || (!end && data.size() % 64))
        throw std::invalid_argument("a hash is kept between whole blocks only");
    if (kind == HashKind::Sha1) {
        mbedtls_sha1_context ctx;
        mbedtls_sha1_init(&ctx);
        return hash_on<mbedtls_sha1_context>(ctx, state, data, end, mbedtls_sha1_update, mbedtls_sha1_finish);
    }
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    Bytes digest = hash_on<mbedtls_sha256_context>(ctx, state, data, end, mbedtls_sha256_update, mbedtls_sha256_finish);
    if (end && kind == HashKind::Sha224)
        digest.resize(28);  // the same, from other words and without its last one
    return digest;
}

Bytes hmac_block(ByteSpan key, std::uint8_t with) {
    if (key.size() > 64)
        throw std::invalid_argument("an HMAC key of more than a block");
    Bytes block(64, with);
    for (std::size_t i = 0; i < key.size(); i++)
        block[i] ^= key[i];
    return block;
}
}  // namespace

HashState hash_begin(HashKind kind) {
    HashState state;
    if (kind == HashKind::Sha1) {
        state.words = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    } else if (kind == HashKind::Sha224) {
        state.words = {0xC1059ED8, 0x367CD507, 0x3070DD17, 0xF70E5939, 0xFFC00B31, 0x68581511, 0x64F98FA7, 0xBEFA4FA4};
    } else {
        state.words = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
    }
    return state;
}

HashState hmac_begin(HashKind kind, ByteSpan key) {
    HashState state = hash_begin(kind);
    hash_blocks(kind, state, hmac_block(key, 0x36));
    return state;
}

void hash_blocks(HashKind kind, HashState& state, ByteSpan blocks) { hash_on(kind, state, blocks, false); }

Bytes hash_end(HashKind kind, const HashState& state, ByteSpan rest) {
    HashState last = state;
    return hash_on(kind, last, rest, true);
}

Bytes hmac_end(HashKind kind, const HashState& state, ByteSpan key, ByteSpan rest) {
    HashState outer = hash_begin(kind);
    hash_blocks(kind, outer, hmac_block(key, 0x5C));
    return hash_end(kind, outer, hash_end(kind, state, rest));
}

Bytes hash_kept(const HashState& state) {
    Bytes kept(40);
    for (unsigned n = 0; n < 8; n++)
        wr32(kept, 4 * n, state.words[n]);
    wr32(kept, 32, static_cast<std::uint32_t>(state.bytes));
    wr32(kept, 36, static_cast<std::uint32_t>(state.bytes >> 32));
    return kept;
}

HashState hash_from(ByteSpan kept) {
    HashState state;
    for (unsigned n = 0; n < 8; n++)
        state.words[n] = rd32(kept, 4 * n);
    state.bytes = rd64(kept, 32);
    return state;
}

Bytes hmac_sha256(ByteSpan key, ByteSpan data) {
    Bytes out(32);
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key.data(), key.size(), data.data(), data.size(),
                        out.data()) != 0)
        throw std::runtime_error("HMAC-SHA256 failed");
    return out;
}

struct Sha256Stream::Impl {
    mbedtls_sha256_context ctx{};
    bool open = true;
    Impl() {
        mbedtls_sha256_init(&ctx);
        if (mbedtls_sha256_starts(&ctx, 0) != 0)
            throw std::runtime_error("SHA-256 failed");
    }
    ~Impl() { mbedtls_sha256_free(&ctx); }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
};

Sha256Stream::Sha256Stream() : impl_(std::make_unique<Impl>()) {}
Sha256Stream::~Sha256Stream() = default;
Sha256Stream::Sha256Stream(Sha256Stream&&) noexcept = default;
Sha256Stream& Sha256Stream::operator=(Sha256Stream&&) noexcept = default;

void Sha256Stream::update(ByteSpan data) {
    if (!impl_ || !impl_->open)
        throw std::logic_error("SHA-256 stream used after finish");
    if (mbedtls_sha256_update(&impl_->ctx, data.data(), data.size()) != 0)
        throw std::runtime_error("SHA-256 failed");
}

Bytes Sha256Stream::finish() {
    if (!impl_ || !impl_->open)
        throw std::logic_error("SHA-256 stream used after finish");
    Bytes digest(32);
    if (mbedtls_sha256_finish(&impl_->ctx, digest.data()) != 0)
        throw std::runtime_error("SHA-256 failed");
    impl_->open = false;
    return digest;
}

Bytes bigmac_derive_slot(ByteSpan master_value, ByteSpan seed) {
    if (master_value.size() < 16 || seed.size() != 16)
        throw std::invalid_argument("slot derivation takes a master slot and a 16-byte seed");
    return aes_ecb_encrypt(master_value.first(16), seed);
}

// ---------------------------------------------------------------- random

struct Random::Impl {
    mbedtls_hmac_drbg_context drbg{};
    Impl() { mbedtls_hmac_drbg_init(&drbg); }
    ~Impl() { mbedtls_hmac_drbg_free(&drbg); }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
};

Random::Random(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Random::Random(Random&&) noexcept = default;
Random& Random::operator=(Random&&) noexcept = default;
Random::~Random() = default;

Random Random::from_seed(ByteSpan seed) {
    auto impl = std::make_unique<Impl>();
    if (mbedtls_hmac_drbg_seed_buf(&impl->drbg, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), seed.data(),
                                   seed.size()) != 0)
        throw std::runtime_error("random generator setup failed");
    return Random(std::move(impl));
}

Random Random::from_host() {
    mbedtls_entropy_context entropy;
    mbedtls_entropy_init(&entropy);
    std::array<unsigned char, 48> seed{};
    const int got = mbedtls_entropy_func(&entropy, seed.data(), seed.size());
    mbedtls_entropy_free(&entropy);
    if (got != 0)
        throw std::runtime_error("the operating system gave no random data");
    return from_seed(seed);
}

void Random::fill(std::span<std::uint8_t> out) {
    std::size_t done = 0;
    while (done < out.size()) {
        const std::size_t n = std::min<std::size_t>(out.size() - done, MBEDTLS_HMAC_DRBG_MAX_REQUEST);
        if (mbedtls_hmac_drbg_random(&impl_->drbg, out.data() + done, n) != 0)
            throw std::runtime_error("random generator failed");
        done += n;
    }
}

Bytes Random::bytes(std::size_t n) {
    Bytes out(n);
    fill(out);
    return out;
}

// ---------------------------------------------------------------- RSA

namespace {

constexpr std::size_t kRsaBytes = 256;

int random_callback(void* random, unsigned char* out, std::size_t size) {
    static_cast<Random*>(random)->fill({out, size});
    return 0;
}

struct PkContext {
    mbedtls_pk_context pk{};
    PkContext() { mbedtls_pk_init(&pk); }
    ~PkContext() { mbedtls_pk_free(&pk); }
    PkContext(const PkContext&) = delete;
    PkContext& operator=(const PkContext&) = delete;
    PkContext(PkContext&&) = delete;
    PkContext& operator=(PkContext&&) = delete;
    mbedtls_rsa_context* rsa() const { return mbedtls_pk_rsa(pk); }
};

struct RsaContext {
    mbedtls_rsa_context rsa{};
    RsaContext() { mbedtls_rsa_init(&rsa); }
    ~RsaContext() { mbedtls_rsa_free(&rsa); }
    RsaContext(const RsaContext&) = delete;
    RsaContext& operator=(const RsaContext&) = delete;
    RsaContext(RsaContext&&) = delete;
    RsaContext& operator=(RsaContext&&) = delete;
};

void load_public(RsaContext& ctx, const RsaPublicKey& key) {
    if (key.modulus.size() != kRsaBytes)
        throw std::invalid_argument("RSA modulus must be 256 bytes");
    const unsigned char e[4] = {
        static_cast<unsigned char>(key.exponent >> 24), static_cast<unsigned char>(key.exponent >> 16),
        static_cast<unsigned char>(key.exponent >> 8), static_cast<unsigned char>(key.exponent)};
    if (mbedtls_rsa_import_raw(&ctx.rsa, key.modulus.data(), key.modulus.size(), nullptr, 0, nullptr, 0, nullptr, 0, e,
                               sizeof e) != 0 ||
        mbedtls_rsa_complete(&ctx.rsa) != 0)
        throw std::invalid_argument("RSA public key is not usable");
}

// Blinding needs random numbers but the results do not depend on them.
Random blinding_random(const RsaPrivateKey& key) { return Random::from_seed(sha256(key.der)); }

void parse_private(PkContext& ctx, const RsaPrivateKey& key, Random& random) {
    if (mbedtls_pk_parse_key(&ctx.pk, key.der.data(), key.der.size(), nullptr, 0, random_callback, &random) != 0 ||
        mbedtls_pk_get_type(&ctx.pk) != MBEDTLS_PK_RSA)
        throw FormatError("RSA private key file is not a usable RSA key");
}

RsaPublicKey public_of(mbedtls_rsa_context* rsa) {
    RsaPublicKey pub;
    pub.modulus.resize(kRsaBytes);
    unsigned char e[4];
    if (mbedtls_rsa_get_len(rsa) != kRsaBytes ||
        mbedtls_rsa_export_raw(rsa, pub.modulus.data(), kRsaBytes, nullptr, 0, nullptr, 0, nullptr, 0, e, 4) != 0)
        throw FormatError("RSA key is not 2048 bits");
    pub.exponent = (std::uint32_t{e[0]} << 24) | (std::uint32_t{e[1]} << 16) | (std::uint32_t{e[2]} << 8) | e[3];
    return pub;
}

}  // namespace

RsaPrivateKey rsa_generate_2048(Random& random) {
    PkContext ctx;
    if (mbedtls_pk_setup(&ctx.pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0 ||
        mbedtls_rsa_gen_key(ctx.rsa(), random_callback, &random, 2048, 65537) != 0)
        throw std::runtime_error("RSA key generation failed");
    Bytes buffer(4096);
    const int size = mbedtls_pk_write_key_der(&ctx.pk, buffer.data(), buffer.size());
    if (size <= 0)
        throw std::runtime_error("RSA key could not be encoded");
    RsaPrivateKey key;
    key.der.assign(buffer.end() - size, buffer.end());
    key.pub = public_of(ctx.rsa());
    return key;
}

RsaPrivateKey rsa_load_der(ByteSpan der) {
    RsaPrivateKey key;
    key.der.assign(der.begin(), der.end());
    Random random = Random::from_seed(sha256(der));
    PkContext ctx;
    parse_private(ctx, key, random);
    key.pub = public_of(ctx.rsa());
    return key;
}

Bytes rsa_public(const RsaPublicKey& key, ByteSpan block) {
    if (block.size() != kRsaBytes)
        throw std::invalid_argument("RSA block must be 256 bytes");
    RsaContext ctx;
    load_public(ctx, key);
    Bytes out(kRsaBytes);
    if (mbedtls_rsa_public(&ctx.rsa, block.data(), out.data()) != 0)
        throw std::invalid_argument("RSA block is not below the modulus");
    return out;
}

Bytes mod_exp(ByteSpan base, ByteSpan exponent, ByteSpan modulus) {
    struct Mpi {
        mbedtls_mpi v{};
        Mpi() { mbedtls_mpi_init(&v); }
        ~Mpi() { mbedtls_mpi_free(&v); }
        Mpi(const Mpi&) = delete;
        Mpi& operator=(const Mpi&) = delete;
        Mpi(Mpi&&) = delete;
        Mpi& operator=(Mpi&&) = delete;
    };
    Mpi a;
    Mpi e;
    Mpi n;
    Mpi x;
    if (modulus.empty() || (modulus.back() & 1) == 0)
        throw std::invalid_argument("mod_exp needs an odd modulus");
    if (mbedtls_mpi_read_binary(&a.v, base.data(), base.size()) != 0 ||
        mbedtls_mpi_read_binary(&e.v, exponent.data(), exponent.size()) != 0 ||
        mbedtls_mpi_read_binary(&n.v, modulus.data(), modulus.size()) != 0)
        throw std::invalid_argument("mod_exp could not read its operands");
    if (mbedtls_mpi_cmp_int(&n.v, 0) <= 0)
        throw std::invalid_argument("mod_exp needs an odd modulus");
    Bytes out(modulus.size());
    if (mbedtls_mpi_cmp_int(&n.v, 1) == 0)
        return out;  // everything is 0 modulo 1
    if (mbedtls_mpi_exp_mod(&x.v, &a.v, &e.v, &n.v, nullptr) != 0 ||
        mbedtls_mpi_write_binary(&x.v, out.data(), out.size()) != 0)
        throw std::invalid_argument("mod_exp failed");
    return out;
}

namespace {

struct Number {
    mbedtls_mpi v{};
    Number() { mbedtls_mpi_init(&v); }
    explicit Number(ByteSpan bytes) : Number() {
        if (mbedtls_mpi_read_binary(&v, bytes.data(), bytes.size()) != 0)
            throw std::runtime_error("elliptic curve: out of memory");
    }
    ~Number() { mbedtls_mpi_free(&v); }
    Number(const Number&) = delete;
    Number& operator=(const Number&) = delete;
    Number(Number&&) = delete;
    Number& operator=(Number&&) = delete;
};

struct Point {
    mbedtls_ecp_point v{};
    Point() { mbedtls_ecp_point_init(&v); }
    ~Point() { mbedtls_ecp_point_free(&v); }
    Point(const Point&) = delete;
    Point& operator=(const Point&) = delete;
    Point(Point&&) = delete;
    Point& operator=(Point&&) = delete;
};

struct Group {
    mbedtls_ecp_group v{};
    std::size_t plen = 0;  // bytes of a coordinate, as mbedTLS counts them
    Group() { mbedtls_ecp_group_init(&v); }
    ~Group() { mbedtls_ecp_group_free(&v); }
    Group(const Group&) = delete;
    Group& operator=(const Group&) = delete;
    Group(Group&&) = delete;
    Group& operator=(Group&&) = delete;
};

// x||y with halves of any length into a point of the group; false if it is not on the curve.
bool load_point(const Group& group, ByteSpan xy, mbedtls_ecp_point& out) {
    const std::size_t half = xy.size() / 2;
    if (xy.empty() || xy.size() % 2 != 0)
        return false;
    Bytes encoded(1 + 2 * group.plen);
    encoded[0] = 4;  // uncompressed
    for (unsigned i = 0; i < 2; i++) {
        const ByteSpan from = xy.subspan(i * half, half);
        for (std::size_t n = 0; n < half; n++) {
            const std::size_t weight = half - 1 - n;  // of this byte, counted from the low end
            if (weight < group.plen) {
                encoded[1 + i * group.plen + group.plen - 1 - weight] = from[n];
            } else if (from[n] != 0) {
                return false;
            }
        }
    }
    return mbedtls_ecp_point_read_binary(&group.v, &out, encoded.data(), encoded.size()) == 0 &&
           mbedtls_ecp_check_pubkey(&group.v, &out) == 0;
}

// The generator goes in by its numbers: mbedTLS takes a point in binary only once the group
// has one, which tells it what kind of curve it is.
bool load_generator(Group& group, ByteSpan xy) {
    if (xy.empty() || xy.size() % 2 != 0)
        return false;
    static const char digits[] = "0123456789abcdef";
    std::string half[2];
    for (std::size_t i = 0; i < xy.size(); i++) {
        std::string& to = half[i < xy.size() / 2 ? 0 : 1];
        to += digits[xy[i] >> 4];
        to += digits[xy[i] & 15];
    }
    return mbedtls_ecp_point_read_string(&group.v.G, 16, half[0].c_str(), half[1].c_str()) == 0 &&
           mbedtls_ecp_check_pubkey(&group.v, &group.v.G) == 0;
}

void load_curve(const EcCurve& curve, Group& group) {
    const auto read = [](mbedtls_mpi& to, const Bytes& from) {
        if (from.empty() || mbedtls_mpi_read_binary(&to, from.data(), from.size()) != 0)
            throw std::invalid_argument("elliptic curve: a number is missing");
    };
    read(group.v.P, curve.p);
    read(group.v.A, curve.a);
    read(group.v.B, curve.b);
    read(group.v.N, curve.n);
    group.v.pbits = mbedtls_mpi_bitlen(&group.v.P);
    group.v.nbits = mbedtls_mpi_bitlen(&group.v.N);
    group.plen = mbedtls_mpi_size(&group.v.P);
    if (mbedtls_mpi_get_bit(&group.v.P, 0) == 0 || mbedtls_mpi_get_bit(&group.v.N, 0) == 0 ||
        !load_generator(group, curve.g))
        throw std::invalid_argument("elliptic curve: the numbers are no curve");
}

}  // namespace

Bytes ec_multiply(const EcCurve& curve, ByteSpan scalar, ByteSpan point) {
    Group group;
    load_curve(curve, group);
    Point in;
    Point out;
    const Number d(scalar);
    if (!load_point(group, point, in.v) || mbedtls_ecp_check_privkey(&group.v, &d.v) != 0)
        return {};
    // mbedTLS wants randomness to blind the steps; the result does not depend on it.
    Random blinding = Random::from_seed(scalar);
    Bytes encoded(1 + 2 * group.plen);
    std::size_t length = 0;
    if (mbedtls_ecp_mul(&group.v, &out.v, &d.v, &in.v, random_callback, &blinding) != 0 ||
        mbedtls_ecp_point_write_binary(&group.v, &out.v, MBEDTLS_ECP_PF_UNCOMPRESSED, &length, encoded.data(),
                                       encoded.size()) != 0 ||
        length != encoded.size())
        throw std::runtime_error("elliptic curve multiplication failed");
    const std::size_t half = std::max(point.size() / 2, group.plen);
    Bytes xy(2 * half);
    for (unsigned i = 0; i < 2; i++) {
        std::copy_n(encoded.begin() + static_cast<std::ptrdiff_t>(1 + i * group.plen), group.plen,
                    xy.begin() + static_cast<std::ptrdiff_t>(i * half + half - group.plen));
    }
    return xy;
}

bool ecdsa_verify(const EcCurve& curve, ByteSpan public_point, ByteSpan hash, ByteSpan rs) {
    Group group;
    load_curve(curve, group);
    Point q;
    if (rs.size() % 2 != 0 || !load_point(group, public_point, q.v))
        return false;
    const Number r(rs.first(rs.size() / 2));
    const Number s(rs.subspan(rs.size() / 2));
    return mbedtls_ecdsa_verify(&group.v, hash.data(), hash.size(), &q.v, &r.v, &s.v) == 0;
}

Bytes ecdsa_sign(const EcCurve& curve, ByteSpan private_number, ByteSpan hash, Random& random) {
    Group group;
    load_curve(curve, group);
    const Number d(private_number);
    if (mbedtls_ecp_check_privkey(&group.v, &d.v) != 0)
        return {};
    Number r;
    Number s;
    const std::size_t half = private_number.size();
    Bytes rs(2 * half);
    if (mbedtls_ecdsa_sign(&group.v, &r.v, &s.v, &d.v, hash.data(), hash.size(), random_callback, &random) != 0 ||
        mbedtls_mpi_write_binary(&r.v, rs.data(), half) != 0 ||
        mbedtls_mpi_write_binary(&s.v, rs.data() + half, half) != 0)
        throw std::runtime_error("elliptic curve signing failed");
    return rs;
}

Bytes rsa_private(const RsaPrivateKey& key, ByteSpan block) {
    if (block.size() != kRsaBytes)
        throw std::invalid_argument("RSA block must be 256 bytes");
    Random random = blinding_random(key);
    PkContext ctx;
    parse_private(ctx, key, random);
    Bytes out(kRsaBytes);
    if (mbedtls_rsa_private(ctx.rsa(), random_callback, &random, block.data(), out.data()) != 0)
        throw std::invalid_argument("RSA block is not below the modulus");
    return out;
}

Bytes rsa_sign_sha256(const RsaPrivateKey& key, ByteSpan digest32) {
    if (digest32.size() != 32)
        throw std::invalid_argument("SHA-256 digest must be 32 bytes");
    Random random = blinding_random(key);
    PkContext ctx;
    parse_private(ctx, key, random);
    Bytes out(kRsaBytes);
    if (mbedtls_rsa_pkcs1_sign(ctx.rsa(), random_callback, &random, MBEDTLS_MD_SHA256, 32, digest32.data(),
                               out.data()) != 0)
        throw std::runtime_error("RSA signing failed");
    return out;
}

bool rsa_verify_sha256(const RsaPublicKey& key, ByteSpan digest32, ByteSpan signature) {
    if (digest32.size() != 32 || signature.size() != kRsaBytes)
        return false;
    RsaContext ctx;
    load_public(ctx, key);
    return mbedtls_rsa_pkcs1_verify(&ctx.rsa, MBEDTLS_MD_SHA256, 32, digest32.data(), signature.data()) == 0;
}

Bytes sha256(ByteSpan data) {
    Bytes digest(32);
    if (mbedtls_sha256(data.data(), data.size(), digest.data(), 0) != 0)
        throw std::runtime_error("SHA-256 failed");
    return digest;
}

Bytes zlib_inflate(ByteSpan data, std::size_t max_output) {
    // Ends the stream on every path out of this function, including exceptions.
    struct Inflater {
        mz_stream stream{};
        Inflater() {
            if (mz_inflateInit(&stream) != MZ_OK)
                throw std::runtime_error("inflate setup failed");
        }
        ~Inflater() { mz_inflateEnd(&stream); }
        Inflater(const Inflater&) = delete;
        Inflater& operator=(const Inflater&) = delete;
        Inflater(Inflater&&) = delete;
        Inflater& operator=(Inflater&&) = delete;
    } inflater;
    mz_stream& stream = inflater.stream;
    Bytes out;
    std::array<unsigned char, 1 << 16> chunk{};
    std::size_t consumed = 0;
    int status = MZ_OK;
    while (status != MZ_STREAM_END) {
        // miniz counts in 32 bits, so feed input in pieces.
        const std::size_t feed = std::min<std::size_t>(data.size() - consumed, 1u << 30);
        stream.next_in = data.data() + consumed;
        stream.avail_in = static_cast<unsigned int>(feed);
        stream.next_out = chunk.data();
        stream.avail_out = static_cast<unsigned int>(chunk.size());
        status = mz_inflate(&stream, MZ_NO_FLUSH);
        const std::size_t produced = chunk.size() - stream.avail_out;
        consumed += feed - stream.avail_in;
        if (produced > max_output - out.size())
            throw FormatError("compressed data expands past the " + std::to_string(max_output) + "-byte limit");
        out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
        if (status == MZ_STREAM_END)
            break;
        const bool stalled = produced == 0 && feed == stream.avail_in;
        if ((status != MZ_OK && status != MZ_BUF_ERROR) || stalled)
            throw FormatError("compressed data is corrupt or ends early");
    }
    return out;
}

Bytes zlib_deflate(ByteSpan data) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(data.size()));
    Bytes out(size);
    if (mz_compress(out.data(), &size, data.data(), static_cast<mz_ulong>(data.size())) != MZ_OK)
        throw std::runtime_error("deflate failed");
    out.resize(size);
    return out;
}

}  // namespace vitaemu
