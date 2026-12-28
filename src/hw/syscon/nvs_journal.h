// The syscon's non-volatile storage as its firmware keeps it: a journal in the flash,
// and the part of the RAM that lives through a reset. docs/hardware/ernie.md, "The NVS
// journal" and "The kept RAM".
#pragma once

#include <cstdint>
#include <optional>

#include "common/bytes.h"

namespace vitaemu {

inline constexpr std::uint32_t kNvsJournalBase = 0x3C000;  // 16 blocks of 1 KiB
inline constexpr std::size_t kNvsJournalSize = 0x4000;
inline constexpr std::size_t kNvsStoreSize = 0xF80;  // 124 records: nvs.bin's 0xB60 bytes and what is behind them
inline constexpr std::size_t kNvsRecordSize = 0x20;
inline constexpr std::size_t kNvsOwn = 0xF40, kNvsOwnSize = 0x40;  // what the syscon keeps for itself

// How a board's firmware shares out the 16 blocks: data first, as many again for its next copy, then the changes.
struct NvsLayout {
    std::size_t data_blocks, first_change;
    std::size_t store_size, own;  // 31 records for each data block; the syscon's own kNvsOwnSize bytes are the last
};
inline constexpr NvsLayout kKitNvs{4, 8, kNvsStoreSize, kNvsOwn};
inline constexpr NvsLayout kHandheldNvs{3, 6, 0xBA0, 0xB60};  // board 0x00406000
// The one of the firmware in this flash, by the board it says it is for.
const NvsLayout& nvs_layout_of(ByteSpan flash);

inline constexpr std::uint32_t kKeptRamBase = 0xFD900;

// The journal of a chip whose storage holds these 0xB60 bytes, `own` (0x40 bytes, or nothing)
// at the layout's place for them, and FF elsewhere. Throws FormatError for another size.
Bytes make_nvs_journal(ByteSpan nvs, ByteSpan own = {}, const NvsLayout& layout = kKitNvs);

// kNvsOwn's bytes as the factory leaves them: the sticks' calibration, FF elsewhere.
Bytes factory_own_nvs();

// The store_size bytes a journal holds: the last record written, else the data block's.
// Throws FormatError for anything but a journal of make_nvs_journal that the firmware has
// added records to; one whose data it has moved to other blocks is refused too.
Bytes read_nvs_journal(ByteSpan journal, const NvsLayout& layout = kKitNvs);

// What the chip keeps at kKeptRamBase, with its mark and checksum: no reset cause, clock
// and alarm at 0, and the scratchpad's 0x100 bytes. Throws FormatError for another size.
// With a clock, in half seconds, it is the RAM of a chip that never lost its supply: it
// says that it was only reset, and the firmware then lets the clock run on.
Bytes make_kept_ram(ByteSpan scratchpad, std::optional<std::uint32_t> clock = std::nullopt);
inline constexpr std::size_t kKeptRamSize = 0x10E, kKeptClock = 6, kKeptScratchpad = 0x0E;

}  // namespace vitaemu
