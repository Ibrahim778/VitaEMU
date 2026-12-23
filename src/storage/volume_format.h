// Empty FAT16 and exFAT volumes, for the partitions a console's factory formats.
#pragma once

#include <cstdint>

#include "storage/block_device.h"

namespace vitaemu {

// Both write an empty volume of `sectors` 512-byte sectors at `first`. The same arguments
// always give the same bytes: `serial` is the volume's serial number. They throw
// std::invalid_argument when the file system cannot describe a volume of that size.
// What the data area held before is left there, unreachable.
void format_fat16(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors, std::uint32_t serial);
void format_exfat(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors, std::uint32_t serial);

}  // namespace vitaemu
