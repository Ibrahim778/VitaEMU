#include "hw/board/card_auth.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "crypto/crypto.h"

namespace vitaemu {

namespace {
// One CMAC subkey step for an 8-byte block: shift left one bit, and if the top bit was set, xor
// the reduction polynomial for a 64-bit block (0x1b) into the low byte.
std::array<std::uint8_t, 8> cmac_subkey_step(const std::array<std::uint8_t, 8>& in) {
    std::array<std::uint8_t, 8> out{};
    for (int i = 0; i < 8; i++)
        out[i] = static_cast<std::uint8_t>((in[i] << 1) | (i + 1 < 8 ? in[i + 1] >> 7 : 0));
    if (in[0] & 0x80)
        out[7] ^= 0x1b;
    return out;
}
}  // namespace

std::array<std::uint8_t, 24> card_media_key(ByteSpan seed, ByteSpan media_id) {
    if (seed.size() != 32 || media_id.size() != 16)
        throw std::invalid_argument("card_media_key needs a 32-byte seed and a 16-byte media id");
    const Bytes lo = aes_ecb_encrypt(seed.first(16), media_id);
    const Bytes hi = aes_ecb_encrypt(seed.subspan(16, 16), media_id);
    std::array<std::uint8_t, 24> key{};
    std::copy(lo.begin(), lo.begin() + 16, key.begin());
    std::copy(hi.begin(), hi.begin() + 8, key.begin() + 16);
    return key;
}

std::array<std::uint8_t, 8> card_media_mac(ByteSpan key24, ByteSpan message) {
    if (key24.size() != 24)
        throw std::invalid_argument("card_media_mac needs a 24-byte key");
    const auto encrypt = [&](const std::array<std::uint8_t, 8>& block) {
        const Bytes out = des_encrypt(key24, block);  // triple-DES, one 8-byte block, no chaining
        std::array<std::uint8_t, 8> result{};
        std::copy(out.begin(), out.begin() + 8, result.begin());
        return result;
    };
    // L = E(0); subkeys K1 = step(L), K2 = step(K1).
    const auto k1 = cmac_subkey_step(encrypt(std::array<std::uint8_t, 8>{}));
    const auto k2 = cmac_subkey_step(k1);

    std::array<std::uint8_t, 8> chain{};
    std::size_t off = 0;
    while (message.size() - off > 8) {  // CBC-MAC over every block but the last
        std::array<std::uint8_t, 8> block{};
        for (int i = 0; i < 8; i++)
            block[i] = chain[i] ^ message[off + i];
        chain = encrypt(block);
        off += 8;
    }
    std::array<std::uint8_t, 8> last{};
    const std::size_t rest = message.size() - off;
    for (std::size_t i = 0; i < rest && i < 8; i++)
        last[i] = message[off + i];
    // A whole final block mixes in K1; a short one (which the firmware never sends) is
    // zero-padded and mixes in K2 -- the firmware adds no 0x80 bit, so neither do we.
    const auto& subkey = rest == 8 ? k1 : k2;
    for (int i = 0; i < 8; i++)
        last[i] ^= chain[i] ^ subkey[i];
    return encrypt(last);
}

CardAuth::CardAuth(ByteSpan seed, const Identity& identity, ByteSpan certificate) : identity_(identity) {
    if (seed.size() != 32)
        throw std::invalid_argument("CardAuth needs a 32-byte seed");
    std::copy(seed.begin(), seed.end(), seed_.begin());
    if (!certificate.empty()) {
        if (certificate.size() != 512)
            throw std::invalid_argument("a card certificate is 512 bytes");
        certificate_.emplace();
        std::copy(certificate.begin(), certificate.end(), certificate_->begin());
    }
}

CardAuth CardAuth::from_file(ByteSpan seed, ByteSpan file) {
    constexpr std::size_t kIdentity = 24, kCertificate = 512;
    if (file.size() != kIdentity && file.size() != kIdentity + kCertificate)
        throw FormatError("a memory card's file has 24 bytes, or 536 with its certificate; this one has " +
                          std::to_string(file.size()));
    Identity id;
    std::copy_n(file.begin(), id.media_id.size(), id.media_id.begin());
    std::copy_n(file.begin() + 16, id.media_parameters.size(), id.media_parameters.begin());
    id.capacity_exponent = file[23];
    return CardAuth(seed, id, file.subspan(kIdentity));
}

void CardAuth::begin(ByteSpan request) {
    if (request.size() != 32)
        throw std::invalid_argument("command 0x48 takes 32 bytes");
    std::copy_n(request.begin(), 8, host_challenge_.begin());
    begun_ = true;
}

std::array<std::uint8_t, 64> CardAuth::answer(ByteSpan card_challenge) {
    if (card_challenge.size() != 8)
        throw std::invalid_argument("the card challenge is 8 bytes");
    if (!begun_)
        throw std::logic_error("command 0x49 before 0x48");
    std::array<std::uint8_t, 64> out{};
    std::copy(identity_.media_id.begin(), identity_.media_id.end(), out.begin());
    std::copy(identity_.media_parameters.begin(), identity_.media_parameters.end(), out.begin() + 16);
    out[23] = identity_.capacity_exponent;
    std::copy(card_challenge.begin(), card_challenge.end(), out.begin() + 24);
    // mac over card(32) || hostChallenge(8), keyed by the derived media key; service data stays 0.
    const auto key = card_media_key(seed_, identity_.media_id);
    std::array<std::uint8_t, 40> message{};
    std::copy_n(out.begin(), 32, message.begin());
    std::copy(host_challenge_.begin(), host_challenge_.end(), message.begin() + 32);
    const auto mac = card_media_mac(key, message);
    std::copy(mac.begin(), mac.end(), out.begin() + 32);
    return out;
}

void CardAuth::accept_proof(ByteSpan proof) {
    if (proof.size() != 32)
        throw std::invalid_argument("command 0x4A takes 32 bytes");
    // The emulated card accepts the host's proof; there is nothing to verify on this side.
    (void)proof;
}

}  // namespace vitaemu
