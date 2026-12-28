// How the window's mouse and keys hold the console. No window is needed for it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

#include "hw/board/controls.h"

namespace motion_keys {

using Motion = vitaemu::Controls::Motion;

// A drag from one place to another, in points of the picture: 0.25 degree a point, up to 90
// degrees each way. Right lowers the right edge, up raises the top one.
inline void drag(Motion& m, int from_x, int from_y, int to_x, int to_y) {
    const auto tenths = [](int point) { return point * 5 / 2; };  // of the place, so that steps add up
    const auto held = [](int v) { return static_cast<std::int16_t>(std::clamp(v, -900, 900)); };
    m.roll = held(m.roll + tenths(to_x) - tenths(from_x));
    m.pitch = held(m.pitch + tenths(from_y) - tenths(to_y));
}

// Steps of the wheel, 5 degrees each; away from the user turns to the left.
inline void turn(Motion& m, int steps) {
    int yaw = (m.yaw + 50 * steps) % 3600;
    if (yaw > 1800) {
        yaw -= 3600;
    } else if (yaw < -1800) {
        yaw += 3600;
    }
    m.yaw = static_cast<std::int16_t>(yaw);
}

inline void flat(Motion& m) { m.pitch = m.roll = m.yaw = 0; }

// Upright, and from there back to flat.
inline void upright(Motion& m) {
    const bool is = m.pitch == 900 && m.roll == 0;
    m.pitch = is ? 0 : 900;
    m.roll = 0;
}

// The window's title: whose picture it is if not the panel's, how fast it all goes (run_rates.h) if that is known, and
// pitch and roll in degrees while the console is not level.
inline std::string title(const Motion& m, bool monitor = false, const std::string& rates = "") {
    std::string name = monitor ? "VitaEMU - the monitor on HDMI" : "VitaEMU";
    if (!rates.empty())
        name += " - " + rates;
    if (m.pitch == 0 && m.roll == 0)
        return name;
    const auto degrees = [](int tenths) {
        const int a = tenths < 0 ? -tenths : tenths;
        return (tenths < 0 ? "-" : "") + std::to_string(a / 10) + (a % 10 ? "." + std::to_string(a % 10) : "");
    };
    return name + " - pitch " + degrees(m.pitch) + ", roll " + degrees(m.roll);
}

}  // namespace motion_keys
