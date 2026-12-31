// The PS Vita update package ("SCEUF") container: a header and a table of entries.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct PupEntry {
    std::uint64_t type, offset, size;
    // File name as sceutils gives it: a fixed name for known plain entries,
    // "<kind>-<NN>.pkg" for system packages, "unknown-0x<type>.pkg" otherwise.
    std::string name;
};

struct Pup {
    std::uint32_t format_version = 0, firmware_version = 0, build = 0;
    std::vector<PupEntry> entries;
};

// Throws FormatError when the magic is wrong or an entry lies outside the file.
Pup parse_pup(ByteSpan file);

}  // namespace vitaemu
