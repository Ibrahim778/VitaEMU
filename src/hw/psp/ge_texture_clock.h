// What reading textures costs the PSP's graphics engine: its cache of 8 KiB, and memory for what is not in it. A
// line is 16 bytes across and 8 rows down; 16 sets of 4, the one used longest ago goes. Only times: what the lines
// hold is not looked at, and neither is it for the real one's quirk that a line keeps what a texture before had there.
#pragma once

#include <array>
#include <cstdint>

namespace vitaemu {

class GeTextureClock {
public:
    // How a level lies in memory.
    struct Level {
        unsigned bits = 32;       // of a texel in the cache: 4, 8, 16, 32
        unsigned line = 0;        // clocks to bring one
    };
    static Level level(unsigned format, bool swizzled, bool video);

    void flush() { sets_ = {}; }
    // The texel is read. It is inside the texture.
    void read(const Level& level, unsigned number, unsigned x, unsigned y);
    std::uint64_t clocks() const { return clocks_; }  // since it was made
    std::uint64_t lines() const { return lines_; }    // brought since then

private:
    static constexpr unsigned kSets = 16, kWays = 4;
    std::array<std::array<std::uint32_t, kWays>, kSets> sets_{};  // the last used first; 0: none
    std::uint64_t clocks_ = 0, lines_ = 0;
};

}  // namespace vitaemu
