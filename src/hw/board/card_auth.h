// The key derivation and media MAC a genuine PS Vita memory card authenticates with, built on
// the console's own shared seed -- no key material of its own. docs/hardware/msif.md.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/bytes.h"

namespace vitaemu {

// The 24-byte triple-DES media key the console and a genuine card both derive from the public
// 16-byte media id and the 32-byte shared seed:
//   bytes 0..15  = AES-128-ECB(seed[0:16],  mediaId)
//   bytes 16..23 = first 8 bytes of AES-128-ECB(seed[16:32], mediaId)
// (rmauth_sm derives a 32-byte individual key this way and keys triple-DES with its first 24
// bytes.) Throws std::invalid_argument unless seed is 32 bytes and media_id 16.
std::array<std::uint8_t, 24> card_media_key(ByteSpan seed, ByteSpan media_id);

// The Memory Stick media MAC: CMAC (OMAC1) over triple-DES. The block is 8 bytes, so the subkey
// reduction is 0x1b. Returns the 8-byte tag. In every use the firmware makes of it `message` is
// a whole number of 8-byte blocks. Throws std::invalid_argument for a key that is not 24 bytes.
std::array<std::uint8_t, 8> card_media_mac(ByteSpan key24, ByteSpan message);

// A genuine Vita memory card's side of the console's MAC challenge (commands 0x48-0x4A). It
// answers from a media id and the shared seed and holds no secret of its own. The 0x4B
// certificate -- the one part that needs a captured card -- is not here.
class CardAuth {
public:
    struct Identity {
        std::array<std::uint8_t, 16> media_id{};
        std::array<std::uint8_t, 7> media_parameters{};
        std::uint8_t capacity_exponent = 0;
    };
    // `seed` is the 32-byte shared seed, supplied at runtime; `certificate`, if given, is the
    // card's 512-byte ECDSA certificate (empty: none, so command 0x4B is refused). Throws
    // std::invalid_argument unless the seed is 32 bytes and the certificate 0 or 512.
    CardAuth(ByteSpan seed, const Identity& identity, ByteSpan certificate = {});
    // A card as it was read from a real one, in a file: what it answers to command 0x49 up to its
    // challenge (media id, parameters, capacity: 24 bytes), then, if there is one, its certificate
    // (512 bytes). Throws FormatError for a file of another size.
    static CardAuth from_file(ByteSpan seed, ByteSpan file);

    // Command 0x48: the host's challenge {hostChallenge[8], generation[1], reserved[23]} (32
    // bytes). Throws std::invalid_argument for another size.
    void begin(ByteSpan request);
    // Command 0x49: the card's 64-byte answer {card{mediaId[16], parameters[7], capacity[1],
    // cardChallenge[8]}, mac[8], serviceData[24]}; `card_challenge` is the 8 random bytes the card
    // offers. Throws std::invalid_argument for another size, std::logic_error before begin().
    std::array<std::uint8_t, 64> answer(ByteSpan card_challenge);
    // Command 0x4A: the host's proof {mac[8], reserved[24]} (32 bytes). The card accepts it.
    static void accept_proof(ByteSpan proof);
    const Identity& identity() const { return identity_; }
    // The 512-byte certificate the card presents at command 0x4B, or nullopt if it has none.
    const std::optional<std::array<std::uint8_t, 512>>& certificate() const { return certificate_; }

private:
    std::array<std::uint8_t, 32> seed_{};
    Identity identity_;
    std::array<std::uint8_t, 8> host_challenge_{};
    bool begun_ = false;
    std::optional<std::array<std::uint8_t, 512>> certificate_;
};

}  // namespace vitaemu
