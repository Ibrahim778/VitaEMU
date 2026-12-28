// A shop console's kernel has the drivers for the kit's two USB network adapters, and starts them, but
// they leave at once on such a console. This lets them stay, in the running console's memory. Nothing on the
// console's storage changes. docs/STANDINS.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace vitaemu {

// Finds in `memory` where each of the two drivers, as it starts, leaves for being on a shop console, and takes
// that jump out. It has to be done before the kernel starts them. Doing it again changes nothing. Where it was changed
// now; empty: it is not there, or was done already.
std::vector<std::size_t> let_network_drivers_stay(std::span<std::uint8_t> memory);

}  // namespace vitaemu
