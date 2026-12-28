// The syscon's firmware as an update carries it: packets, each block of flash encrypted.
// docs/hardware/ernie.md, "The update package and the flash".
#pragma once

#include <cstdint>
#include <map>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

inline constexpr std::size_t kSysconBlockSize = 0x400;
inline constexpr std::size_t kSysconFlashSize = 0x40000;   // 256 KiB: the 78K0R boards
inline constexpr std::uint32_t kSysconBoard = 0x00416000;  // the board VitaEMU emulates
// The first handhelds' board. Same chip, same keys: an update for shop consoles has this one and not the kit's.
inline constexpr std::uint32_t kRetailSysconBoard = 0x00406000;
inline constexpr std::uint32_t kTelevisionSysconBoard = 0x00703030;  // the first PS TV's

struct SysconUpdateHeader {
    std::uint32_t version = 0;        // e.g. 0x0100060D
    std::uint32_t hardware_info = 0;  // the board it is for, e.g. 0x00416000
    std::uint32_t firmware_type = 0;  // 1 on every board this project knows
};
struct SysconUpdate {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
    SysconUpdateHeader header;
    std::map<std::uint32_t, Bytes> blocks;  // decrypted, by block number
};

// What the package says of itself. Needs no key and does not look at the blocks. Throws
// FormatError.
SysconUpdateHeader syscon_update_header(ByteSpan package);

// Decrypts every block and compares the package's SHA-1. Throws FormatError when it is not
// laid out as a package, KeyError when the checksum does not match (the wrong key, or
// damage).
SysconUpdate decrypt_syscon_update(ByteSpan package, const KeyIv& key);

// The chip's whole flash with these blocks in place and 0xFF, erased, everywhere else
// (docs/STANDINS.md, 83). Throws FormatError when a block lies outside it, when the board
// and version stored at 0xF00 are not the package's, or when the reset vector does not
// point into a block that is there.
Bytes syscon_flash_image(const SysconUpdate& update);

}  // namespace vitaemu
