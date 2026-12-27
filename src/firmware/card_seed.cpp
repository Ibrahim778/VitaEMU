#include "firmware/card_seed.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "firmware/sce.h"

namespace vitaemu {

std::array<std::uint8_t, 32> rmauth_media_seed(ByteSpan module) {
    if (module.size() != kRmauthSize) {
        throw FormatError(
            "this firmware's rmauth_sm is not the one of 3.65: where it keeps the memory cards' seed is not known");
    }
    std::array<std::uint8_t, 32> seed{};
    std::copy(module.begin() + kRmauthSeedOffset, module.begin() + kRmauthSeedOffset + 32, seed.begin());
    return seed;
}

std::array<std::uint8_t, 32> rmauth_media_seed_from_self(ByteSpan rmauth_self, const KeyStore& keys) {
    const std::vector<SceSegment> segments = sce_decrypt(rmauth_self, keys);
    if (segments.empty())
        throw FormatError("rmauth_sm.self has nothing in it");
    return rmauth_media_seed(segments.front().data);
}

}  // namespace vitaemu
