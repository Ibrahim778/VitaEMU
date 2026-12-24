// What an update adds to vs0 after writing it: tar archives of files, and lists of the modes
// that paths are to have.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct TarEntry {
    std::string path;  // relative, without a trailing slash
    bool directory = false;
    unsigned mode = 0;
    std::int64_t mtime = 0;  // seconds since 1970, UTC
    ByteSpan data;           // into the archive
};

// Regular files and directories only. Throws FormatError for anything else, a damaged or cut
// off archive, and a path that is absolute or leads out of where it is put.
std::vector<TarEntry> read_tar(ByteSpan archive);

struct ChmodEntry {
    std::string path;  // as TarEntry's
    bool directory = false;
    unsigned mode = 0;  // 0750 or 0755
};

// Lines of "/path/:755:K" (a directory) or "/path/file:750:F"; lines beginning with # are
// comments. Throws FormatError for anything else.
std::vector<ChmodEntry> read_chmod_list(ByteSpan text);

}  // namespace vitaemu
