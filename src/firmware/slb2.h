// SLB2: the boot partition's directory of loader files.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct Slb2Entry {
    std::string name;
    std::uint64_t offset = 0, size = 0;  // in bytes from the start of the image
};

// Throws FormatError when the magic is wrong or an entry lies outside the image.
std::vector<Slb2Entry> parse_slb2(ByteSpan image);

// One file's bytes. Throws FormatError when the image has no file of that name.
Bytes slb2_read(ByteSpan image, std::string_view name);
// Overwrites one file in place; the directory is not touched. Throws FormatError when
// the file is missing or `data` is not exactly its size.
void slb2_replace(Bytes& image, std::string_view name, ByteSpan data);
// Gives a file another name of at most 31 bytes; it stays where it is. Throws FormatError when
// the file is missing.
void slb2_rename(Bytes& image, std::string_view from, std::string_view to);
// The bytes the directory accounts for, from the image's start to the end of its last file.
ByteSpan slb2_contents(ByteSpan image);

}  // namespace vitaemu
