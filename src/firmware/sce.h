// SCE containers (SELF, SRVK, SPKG): header parsing and segment decryption.
#pragma once

#include <cstdint>
#include <vector>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

struct SceHeader {
    std::uint32_t version;
    std::uint8_t platform, key_revision;
    SceType type;
    std::uint32_t metadata_offset;
    std::uint64_t header_length, data_length;
};

struct SceSegment {
    int index;  // position of the section in the metadata, as sceutils numbers its .segNN files
    Bytes data;
};

struct SpkgInfo {
    std::uint32_t type;
    std::uint64_t update_version, part_index, total_parts;
    std::uint32_t target;  // of a motion sensor chip's package: the board type it is for
    // Which consoles it is for. The updater takes the low half of an archive for vs0 as the
    // model: 0 every one, 1 the handheld, 2 the PS TV. The top digit is the kind of console.
    std::uint32_t platform;
};

// No key in the store decrypted the container's metadata.
struct KeyError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

SceHeader parse_sce_header(ByteSpan file);

// Decrypts every AES-CTR section and inflates the compressed ones. Throws KeyError when
// no candidate key fits, FormatError when the container is malformed.
std::vector<SceSegment> sce_decrypt(ByteSpan file, const KeyStore& keys);

// The system-package header that follows the SCE header of an SPKG.
SpkgInfo spkg_info(ByteSpan file);

}  // namespace vitaemu
