#include "firmware/slsk.h"

#include <algorithm>

#include "crypto/crypto.h"
#include "firmware/sce.h"

namespace vitaemu {

namespace {

constexpr std::uint32_t kSlskMagic = 0x64B2C8E5;
constexpr std::size_t kBodyDigestOffset = 0x20;  // SHA-256 of the decrypted body

}  // namespace

SlskHeader parse_slsk(ByteSpan file) {
    SlskHeader h{};
    h.magic = rd32(file, 0x00);
    if (h.magic != kSlskMagic)
        throw FormatError("not a loader image: wrong magic");
    h.image_size = rd32(file, 0x04);
    h.first_part_size = rd32(file, 0x08);
    h.second_part_size = rd32(file, 0x0C);
    h.decoded_size = rd32(file, 0x10);
    h.key_index = rd16(file, 0x14);
    h.signing_key_index = rd16(file, 0x16);
    if (h.decoded_size == 0 || h.decoded_size % 16 != 0)
        throw FormatError("loader image body size " + std::to_string(h.decoded_size) + " is not a multiple of 16");
    sub(file, h.image_size, h.decoded_size);  // bounds check
    return h;
}

void check_first_loader_limits(const SlskHeader& h) {
    const std::uint64_t size = h.image_size;
    if (size < 0x2B0 || size >= 0x10000)
        throw FormatError("loader header size " + std::to_string(size) + " is outside 0x2B0 to 0xFFFF");
    if (h.first_part_size >= size || h.second_part_size >= size ||
        std::uint64_t{h.first_part_size} + h.second_part_size + 0x2B0 != size)
        throw FormatError("loader header parts do not add up to the header size");
    if (h.decoded_size >= 0x1BC00 || std::uint64_t{h.decoded_size} + size >= 0x1BC00) {
        throw FormatError("loader image of " + std::to_string(std::uint64_t{h.decoded_size} + size) +
                          " bytes is over the first loader's limit of 0x1BC00");
    }
    if (h.signing_key_index >= 16)
        throw FormatError("loader signature key revision " + std::to_string(h.signing_key_index) + " is over 15");
    if (h.key_index >= 6)
        throw FormatError("loader key revision " + std::to_string(h.key_index) + " is over 5");
}

Bytes slsk_decrypt_factory(ByteSpan file, const std::vector<KeyIv>& candidates) {
    const SlskHeader header = parse_slsk(file);
    const ByteSpan body = sub(file, header.image_size, header.decoded_size);
    const ByteSpan expected = sub(file, kBodyDigestOffset, 32);
    for (const KeyIv& candidate : candidates) {
        if (candidate.key.size() != 16 || candidate.iv.size() != 16)
            continue;
        Bytes plain = aes_cbc_decrypt(candidate.key, candidate.iv, body);
        const Bytes digest = sha256(plain);
        if (std::equal(digest.begin(), digest.end(), expected.begin()))
            return plain;
    }
    throw KeyError("no loader key decrypted the image (" + std::to_string(candidates.size()) + " tried)");
}

}  // namespace vitaemu
