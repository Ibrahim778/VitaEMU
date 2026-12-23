// The syscon's firmware as an update carries it: packets, each block of flash encrypted.
// docs/hardware/ernie.md, "The update package and the flash".
#pragma once

#include <cstdint>
#include <map>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

inline constexpr std::size_t kSysconBlockSize = 0x400;

struct SysconUpdateHeader {
    std::uint32_t version = 0;        // e.g. 0x0100060D
    std::uint32_t hardware_info = 0;  // the board it is for, e.g. 0x00416000
    std::uint32_t firmware_type = 0;  // 1 on every board this project knows
};
struct SysconUpdate {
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

}  // namespace vitaemu
