// Constants that live inside second_loader's own image and that the emulator needs in
// host code. They are read from the user's decrypted image at run time. This file and
// its table hold offsets and sizes only, never the values.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "common/bytes.h"
#include "console/console_data.h"

namespace vitaemu {

struct ImageConstantEntry {
    std::string_view name;
    std::uint32_t offset, size;
};

struct KnownImage {
    const char* sha256_hex;  // of the decrypted body, lower case
    const char* label;
    std::vector<ImageConstantEntry> entries;
};

const std::vector<KnownImage>& known_second_loaders();

// Throws FormatError for a body whose hash is not in the table, naming the hash.
ConsoleSeeds console_seeds_from(ByteSpan second_loader_body);
ConsoleSeeds console_seeds_from(ByteSpan second_loader_body, const std::vector<KnownImage>& table);

}  // namespace vitaemu
