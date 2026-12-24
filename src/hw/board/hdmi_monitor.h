// A monitor on the HDMI cable. It is nobody's: what it says of itself is made up here. It takes
// 1280 x 720 and 720 x 480, 60 pictures a second, and stereo sound, and has no HDCP.
// docs/hardware/hdmi.md.
#pragma once

#include <array>
#include <cstdint>

namespace vitaemu {

using Edid = std::array<std::uint8_t, 256>;

Edid hdmi_monitor_edid();

// A pixel on its screen that came with black at 16 and white at 235.
std::uint32_t hdmi_full_range(std::uint32_t pixel);

}  // namespace vitaemu
