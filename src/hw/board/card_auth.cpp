#include "hw/board/card_auth.h"

#include <algorithm>
#include <stdexcept>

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

}  // namespace vitaemu
