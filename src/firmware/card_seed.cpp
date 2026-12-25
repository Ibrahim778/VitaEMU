#include "firmware/card_seed.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "firmware/sce.h"

namespace vitaemu {

std::array<std::uint8_t, 32> rmauth_media_seed(ByteSpan module) {
    if (module.size() < kRmauthSeedOffset + 32)
        throw std::out_of_range("rmauth_sm module too small for the media-key seed");
    std::array<std::uint8_t, 32> seed{};
    std::copy(module.begin() + kRmauthSeedOffset, module.begin() + kRmauthSeedOffset + 32, seed.begin());
    return seed;
}

std::array<std::uint8_t, 32> rmauth_media_seed_from_self(ByteSpan rmauth_self, const KeyStore& keys) {
    const std::vector<SceSegment> segments = sce_decrypt(rmauth_self, keys);
    if (segments.empty())
        throw std::out_of_range("rmauth_sm.self decrypted to no segments");
    return rmauth_media_seed(segments.front().data);
}

}  // namespace vitaemu
