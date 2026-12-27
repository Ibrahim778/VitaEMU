#include "hw/board/hdmi_monitor.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <numeric>

namespace vitaemu {

namespace {

// How a picture is sent, in the 18 bytes that VESA's EDID standard has for it.
struct Timing {
    unsigned clock = 0;                                  // 10 kHz
    unsigned width = 0, blank = 0, front = 0, sync = 0;  // pixels
    unsigned height = 0, lines_blank = 0, lines_front = 0, lines_sync = 0;
    bool positive = false;  // both syncs
    bool fields = false;    // two to a picture; the lines above are those of one
};

constexpr Timing k720p{7425, 1280, 370, 110, 40, 720, 30, 5, 5, true};
constexpr Timing k480p{2700, 720, 138, 16, 62, 480, 45, 9, 6, false};
constexpr Timing k1080i{7425, 1920, 280, 88, 44, 540, 22, 2, 5, true, true};
constexpr unsigned kWide = 640, kHigh = 360;  // the screen, in millimetres

class Writer {
public:
    explicit Writer(std::uint8_t* at) : at_(at) {}
    void put(std::initializer_list<unsigned> bytes) {
        for (const unsigned b : bytes)
            *at_++ = static_cast<std::uint8_t>(b);
    }
    void timing(const Timing& t) {
        put({t.clock & 0xFF, t.clock >> 8, t.width & 0xFF, t.blank & 0xFF, t.width >> 8 << 4 | t.blank >> 8,
             t.height & 0xFF, t.lines_blank & 0xFF, t.height >> 8 << 4 | t.lines_blank >> 8, t.front & 0xFF,
             t.sync & 0xFF, (t.lines_front & 0xF) << 4 | (t.lines_sync & 0xF),
             t.front >> 8 << 6 | t.sync >> 8 << 4 | t.lines_front >> 4 << 2 | t.lines_sync >> 4, kWide & 0xFF,
             kHigh & 0xFF, kWide >> 8 << 4 | kHigh >> 8, 0, 0, (t.fields ? 0x80u : 0u) | (t.positive ? 0x1Eu : 0x18u)});
    }

private:
    std::uint8_t* at_;
};

void close(std::uint8_t* block) {  // its 128 bytes add up to 0
    block[127] = static_cast<std::uint8_t>(0u - std::accumulate(block, block + 127, 0u));
}

}  // namespace

Edid hdmi_monitor_edid() {
    Edid out{};
    constexpr unsigned kMaker = 26 << 10 | 26 << 5 | 26;  // "ZZZ"
    Writer base(out.data());
    base.put({0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0});
    base.put({kMaker >> 8, kMaker & 0xFF, 1, 0, 0, 0, 0, 0});  // product 1, no serial number
    base.put({1, 2026 - 1990, 1, 3});                          // made in week 1; EDID 1.3
    base.put({0x80, kWide / 10, kHigh / 10, 120, 0x0A});       // digital, gamma 2.2, RGB, the first timing is its own
    base.put({0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54});  // the primaries of sRGB
    base.put({0x20, 0, 0});                                                  // 640 x 480
    for (unsigned i = 0; i < 8; i++)
        base.put({1, 1});
    base.timing(k720p);
    base.timing(k480p);
    base.put({0, 0, 0, 0xFC, 0, 'V', 'i', 't', 'a', 'E', 'M', 'U', '\n', ' ', ' ', ' ', ' ', ' '});
    base.put(
        {0, 0, 0, 0xFD, 0, 59, 61, 31, 46, 8, 0, '\n', ' ', ' ', ' ', ' ', ' ', ' '});  // 59-61 Hz, 31-46 kHz, 80 MHz
    base.put({1});                                                                      // one more block
    close(out.data());
    // CEA-861: the three pictures by number, sound, two speakers, and that it is HDMI, at 1.0.0.0
    Writer more(out.data() + 128);
    more.put({2, 3, 4 + 18, 0x41});
    more.put({2 << 5 | 3, 0x80 | 4, 2, 5});
    more.put({1 << 5 | 3, 0x09, 0x07, 0x07});
    more.put({4 << 5 | 3, 1, 0, 0});
    more.put({3 << 5 | 5, 0x03, 0x0C, 0x00, 0x10, 0x00});
    more.timing(k720p);
    more.timing(k1080i);
    close(out.data() + 128);
    return out;
}

std::uint32_t hdmi_full_range(std::uint32_t pixel) {
    std::uint32_t out = pixel & 0xFF000000;
    for (const unsigned at : {0u, 8u, 16u}) {
        const unsigned c = std::clamp(pixel >> at & 0xFFu, 16u, 235u) - 16;
        out |= (c * 255 + 109) / 219 << at;
    }
    return out;
}

}  // namespace vitaemu
