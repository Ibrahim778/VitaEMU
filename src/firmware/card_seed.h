// The removable-media key seed, read at load time from the firmware's rmauth_sm module.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

// Offset of the 32-byte media-key seed within the decrypted rmauth_sm LOAD segment. The seed is
// the first 32 bytes of s_rmauthSeedTable, which rmauth_sm's command 2 feeds to AES-128-ECB to
// derive each card's ind_key. On 3.65 the table is at vaddr 0x80bba8 in the single LOAD segment
// (base 0x80b000), i.e. segment-relative offset 0xba8.
inline constexpr std::size_t kRmauthSeedOffset = 0xba8;
// The size of that segment on 3.65. Another firmware's is refused: a seed from the wrong place would
// only show as a card that the console turns away.
inline constexpr std::size_t kRmauthSize = 0xcc0;

// Reads the seed from a decrypted rmauth_sm LOAD segment (sce_decrypt(rmauth_sm.self).front().data).
// Throws FormatError if it is not 3.65's.
std::array<std::uint8_t, 32> rmauth_media_seed(ByteSpan module);

// Decrypts an rmauth_sm.self and reads its seed. Throws KeyError when no key fits, FormatError when
// the container is malformed or the module is not 3.65's.
std::array<std::uint8_t, 32> rmauth_media_seed_from_self(ByteSpan rmauth_self, const KeyStore& keys);

}  // namespace vitaemu
