// Whole-file reads and writes.
#pragma once

#include <filesystem>

#include "common/bytes.h"

namespace vitaemu {

// Throws std::runtime_error naming the path when the file cannot be read or written.
Bytes read_file(const std::filesystem::path& path);
void write_file(const std::filesystem::path& path, ByteSpan data);
// Writes beside the target and renames over it, so a failure part-way leaves the old
// file whole.
void write_file_atomic(const std::filesystem::path& path, ByteSpan data);

}  // namespace vitaemu
