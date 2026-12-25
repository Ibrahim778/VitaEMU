// The check of a Vita memory card in the firmware's driver for that slot (SceMsif). Before it looks
// at what is on a card it asks for a proof that only Sony's cards have. For an ordinary SD card in
// the slot (--sd-card) that question is left out, in memory: nothing on the console's storage
// changes, and without that option nothing does. docs/STANDINS.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace vitaemu {

// Finds the function that asks, in each copy of the driver of 3.65 or 4.00 in `memory`, and lets it
// return 0 at once: the driver's own word for a card that needs no certificate. Where they are, also
// those that were changed before; none: nothing looks like it.
std::vector<std::size_t> skip_card_check(std::span<std::uint8_t> memory);

}  // namespace vitaemu
