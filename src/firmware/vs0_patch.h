// What an update adds to vs0 after writing it: tar archives of files, and a list of what of them
// goes where, with which mode.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct TarEntry {
    std::string path;  // relative, without a trailing slash
    bool directory = false;
    ByteSpan data;  // into the archive
};

// Regular files and directories only. Throws FormatError for anything else, a damaged or cut
// off archive, and a path that is absolute or leads out of where it is put.
std::vector<TarEntry> read_tar(ByteSpan archive);

struct Vs0Entry {
    std::string path;  // as TarEntry's
    bool directory = false;
    unsigned mode = 0;  // 0750 or 0755
};

// What of an update's archives goes onto vs0, in order.
struct Vs0List {
    std::uint32_t when = 0;  // the date of all of it, high half, and the time, as FAT keeps them
    std::vector<Vs0Entry> entries;
};

// A first line "### serialNumber: 0x4a713dc6", which is that date and time, and then lines of
// "/path/:755:K" (a directory) or "/path/file:750:F". Throws FormatError for anything else.
Vs0List read_vs0_list(ByteSpan text);

}  // namespace vitaemu
