// A monitor on the HDMI cable. It is nobody's: what it says of itself is made up here. It takes
// 1280 x 720 and 720 x 480, 60 pictures a second, and stereo sound, and has no HDCP.
// docs/hardware/hdmi.md.
#pragma once

#include <array>
#include <cstdint>

namespace vitaemu {

using Edid = std::array<std::uint8_t, 256>;

Edid hdmi_monitor_edid();

}  // namespace vitaemu
