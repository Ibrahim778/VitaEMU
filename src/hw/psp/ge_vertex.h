// How a vertex lies in memory: for the graphics engine's two ways with vertices, ge_vertex.cpp and
// ge_exact_vertex.cpp. Of the engine's own files only.
#pragma once

#include <cstdint>
#include <cstring>

#include "hw/psp/ge.h"

namespace vitaemu {

// Where each part of a vertex is. A format of 0: the part is not there.
struct Ge::Format {
    unsigned texture = 0, color = 0, normal = 0, position = 0, weight = 0, index = 0;
    unsigned weights = 0, morphs = 1;
    bool through = false;
    unsigned at_texture = 0, at_color = 0, at_normal = 0, at_position = 0, size = 0;
};

namespace ge {

inline constexpr unsigned kMostVertices = 0x10000;
// The primitive type that draws a curve's vertices as triangles, lines or points (PPM's three kinds).
inline constexpr unsigned kCurveType[] = {3, 1, 0};

// Integer parts of a vertex, as fractions of a whole.
inline float component(const std::uint8_t* p, unsigned format, bool is_signed, bool raw) {
    if (format == 3) {
        float f;
        std::memcpy(&f, p, 4);
        return f;
    }
    if (format == 1) {
        const float v = is_signed ? static_cast<float>(static_cast<std::int8_t>(p[0])) : static_cast<float>(p[0]);
        return raw ? v : v / 128.0f;
    }
    const auto u = static_cast<std::uint16_t>(p[0] | p[1] << 8);
    const float v = is_signed ? static_cast<float>(static_cast<std::int16_t>(u)) : static_cast<float>(u);
    return raw ? v : v / 32768.0f;
}

inline unsigned size_of(unsigned format) { return format == 3 ? 4 : format; }

}  // namespace ge

}  // namespace vitaemu
