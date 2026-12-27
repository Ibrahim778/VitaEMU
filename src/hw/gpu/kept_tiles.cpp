#include "hw/gpu/kept_tiles.h"

#include <algorithm>
#include <cstring>

#include "hw/gpu/lanes.h"

namespace vitaemu {

namespace {
constexpr std::uint64_t kFactor = 0x9E37'79B1, kStart = 0x9E37'79B9'7F4A'7C15;

// One step for 64 bits: they are mixed in, then the low half is multiplied and the high one added.
std::uint64_t step(std::uint64_t sum, std::uint64_t word) {
    sum ^= word;
    return (sum & 0xFFFF'FFFF) * kFactor + (sum >> 32);
}

#if VITAEMU_EIGHTS
// Sixteen sums side by side; gives how many words it has taken.
VITAEMU_AVX2 std::size_t sums_of(std::span<const std::uint32_t> words, std::uint64_t (&sums)[16]) {
    __m256i sum[4];
    for (unsigned n = 0; n < 4; n++)
        sum[n] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(sums + 4 * n));
    const __m256i factor = _mm256_set1_epi64x(static_cast<long long>(kFactor));
    std::size_t at = 0;
    for (; at + 32 <= words.size(); at += 32)
        for (unsigned n = 0; n < 4; n++) {
            const __m256i mixed = _mm256_xor_si256(
                sum[n], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(words.data() + at + 8 * n)));
            sum[n] = _mm256_add_epi64(_mm256_mul_epu32(mixed, factor), _mm256_srli_epi64(mixed, 32));
        }
    for (unsigned n = 0; n < 4; n++)
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(sums + 4 * n), sum[n]);
    _mm256_zeroupper();
    return at;
}
#endif
}  // namespace

std::uint64_t hash_of(std::span<const std::uint32_t> words) {
    std::size_t at = 0;
    std::uint64_t all = kStart ^ words.size();
#if VITAEMU_EIGHTS
    if (eights() && words.size() >= 32) {
        std::uint64_t sums[16];
        for (unsigned n = 0; n < 16; n++)
            sums[n] = kStart * (n + 1);
        at = sums_of(words, sums);
        for (const std::uint64_t sum : sums)
            all = step(step(all, sum), sum >> 32);
    }
#endif
    for (; at < words.size(); at++)
        all = step(all, words[at]);
    return step(step(all, 0), 0);
}

const std::uint32_t* KeptTiles::find(std::uint64_t hash, std::span<const std::uint32_t> from, std::uint64_t now) {
    wanted_ = nullptr;
    for (Tile& tile : tiles_) {
        if (tile.hash != hash)
            continue;
        tile.used = now;
        if (tile.from.size() == from.size() && !std::memcmp(tile.from.data(), from.data(), from.size_bytes()))
            return tile.colours.data();
        wanted_ = &tile;  // only seen, or other words with the same hash, whose turn is over
        return nullptr;
    }
    // Seen for the first time: that is all that is noted, in place of what was not used the longest.
    if (tiles_.size() < kMost) {
        tiles_.push_back({hash, now, {}, {}});
        return nullptr;
    }
    Tile& last =
        *std::min_element(tiles_.begin(), tiles_.end(), [](const Tile& a, const Tile& b) { return a.used < b.used; });
    last.hash = hash;
    last.used = now;
    last.from.clear();
    return nullptr;
}

std::size_t KeptTiles::keep(std::span<const std::uint32_t> from, std::span<const std::uint32_t> colours) {
    const auto room = [this] { return wanted_->from.capacity() + wanted_->colours.capacity(); };
    const std::size_t before = room();
    wanted_->from.assign(from.begin(), from.end());
    wanted_->colours.assign(colours.begin(), colours.end());
    return room() - before;
}

}  // namespace vitaemu
