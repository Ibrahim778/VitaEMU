// The key derivation and media MAC a genuine PS Vita memory card authenticates with, built on
// the console's own shared seed -- no key material of its own. docs/hardware/msif.md.
#pragma once

#include <array>
#include <cstdint>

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

}  // namespace vitaemu
