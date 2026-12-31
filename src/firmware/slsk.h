// Loader images (second_loader, secure_kernel) in the format the Cmep's first loader
// reads. An .enc image carries the factory encryption layer only. An .enp image has a
// personalisation layer too: AES-128-CBC over the bytes from 0xE0 for
// decoded_size + 0x1E0 (metadata seeds, body HMAC, header signature and body), keyed
// per console on a real one.
//
// Header, firmware 0.940 to 3.74: 0x40 version string, 0x50 static key revoke block,
// 0xE0 six 0x20-byte key seeds, 0x1A0 HMAC-SHA256 of the encrypted body, 0x1C0 RSA
// signature, then the body at image_size.
#pragma once

#include <cstdint>
#include <vector>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

struct SlskHeader {
    std::uint32_t magic;              // 0x64B2C8E5
    std::uint32_t image_size;         // size of the header area; the body follows it
    std::uint32_t first_part_size;    // size of the version string at 0x40
    std::uint32_t second_part_size;   // size of the dynamic key revoke block
    std::uint32_t decoded_size;       // size of the body; the first loader allows 0x1C000
    std::uint16_t key_index;          // encryption key revision, 0 to 5
    std::uint16_t signing_key_index;  // signature public key revision, 0 to 15
};

SlskHeader parse_slsk(ByteSpan file);

// The limits the Cmep's first loader puts on a header before it uses it (psp2
// first_loader/boot.c, checkSecondLoaderHeader). Throws FormatError naming the rule.
void check_first_loader_limits(const SlskHeader& header);

// Removes the factory layer of an .enc image and returns the loader's code. Each
// candidate is tried in turn; one is accepted when the SHA-256 of the result equals the
// digest stored at offset 0x20 of the header. Throws KeyError when none is.
Bytes slsk_decrypt_factory(ByteSpan file, const std::vector<KeyIv>& candidates);

}  // namespace vitaemu
