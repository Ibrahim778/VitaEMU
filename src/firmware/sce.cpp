#include "firmware/sce.h"

#include <algorithm>

#include "crypto/crypto.h"

namespace vitaemu {

namespace {

constexpr std::uint32_t kSceMagic = 0x00454353;
constexpr std::size_t kMetadataInfoSize = 64;
constexpr std::size_t kMetadataHeaderSize = 32;
constexpr std::size_t kMetadataSectionSize = 48;
constexpr std::uint32_t kEncryptionAes128Ctr = 3;
constexpr std::uint32_t kCompressionDeflate = 2;

struct KeyLookup {
    std::uint64_t sysver;
    SelfType self_type;
};

KeyLookup key_lookup(ByteSpan file, const SceHeader& header) {
    switch (header.type) {
    case SceType::Self: {
        const std::uint64_t appinfo = rd64(file, 0x38);
        return {rd64(file, appinfo + 0x10), static_cast<SelfType>(rd32(file, appinfo + 0x0C))};
    }
    case SceType::Srvk:
        return {rd64(file, header.header_length + 8), SelfType::None};
    case SceType::Spkg:
        return {rd64(file, header.header_length + 0x10) << 16, SelfType::None};
    }
    throw FormatError("unknown SCE container type");
}

bool all_zero(ByteSpan data) {
    return std::all_of(data.begin(), data.end(), [](std::uint8_t b) { return b == 0; });
}

}  // namespace

SceHeader parse_sce_header(ByteSpan file) {
    if (rd32(file, 0) != kSceMagic)
        throw FormatError("not an SCE container: wrong magic");
    SceHeader h{};
    h.version = rd32(file, 4);
    if (h.version != 3)
        throw FormatError("unsupported SCE container version " + std::to_string(h.version));
    h.platform = rd8(file, 8);
    h.key_revision = rd8(file, 9);
    const std::uint16_t type = rd16(file, 10);
    if (type < 1 || type > 3)
        throw FormatError("unsupported SCE container type " + std::to_string(type));
    h.type = static_cast<SceType>(type);
    h.metadata_offset = rd32(file, 12);
    h.header_length = rd64(file, 16);
    h.data_length = rd64(file, 24);
    return h;
}

SpkgInfo spkg_info(ByteSpan file) {
    const SceHeader h = parse_sce_header(file);
    if (h.type != SceType::Spkg)
        throw FormatError("not a system package");
    const std::uint64_t at = h.header_length;
    return {rd32(file, at + 4), rd64(file, at + 0x10), rd64(file, at + 0x60), rd64(file, at + 0x68), rd32(file, at + 0x0C),
            rd64(file, at + 0x28)};
}

std::vector<SceSegment> sce_decrypt(ByteSpan file, const KeyStore& keys) {
    const SceHeader header = parse_sce_header(file);
    const KeyLookup lookup = key_lookup(file, header);
    if (lookup.self_type == SelfType::App)
        throw FormatError("application SELFs (NPDRM) are not supported yet");

    const std::uint64_t metadata_at = static_cast<std::uint64_t>(header.metadata_offset) + 48;
    if (header.header_length < metadata_at + kMetadataInfoSize + kMetadataHeaderSize)
        throw FormatError("SCE metadata is too short");
    const ByteSpan metadata = sub(file, metadata_at, header.header_length - metadata_at);

    const auto candidates = keys.candidates(KeyType::Metadata, header.type, lookup.sysver, header.key_revision,
                                            lookup.self_type);
    Bytes info;
    for (const KeyIv& candidate : candidates) {
        Bytes trial = aes_cbc_decrypt(candidate.key, candidate.iv, metadata.first(kMetadataInfoSize));
        // The key and IV are each followed by 16 zero bytes; anything else is a wrong key.
        if (all_zero(ByteSpan(trial).subspan(16, 16)) && all_zero(ByteSpan(trial).subspan(48, 16))) {
            info = std::move(trial);
            break;
        }
    }
    if (info.empty())
        throw KeyError("no candidate key decrypted the metadata (" + std::to_string(candidates.size()) + " tried)");

    const ByteSpan rest = metadata.subspan(kMetadataInfoSize);
    const Bytes body = aes_cbc_decrypt(ByteSpan(info).first(16), ByteSpan(info).subspan(32, 16),
                                       rest.first(rest.size() - rest.size() % 16));
    const std::uint32_t section_count = rd32(body, 0x0C);
    const std::uint32_t key_count = rd32(body, 0x10);
    const std::uint64_t vault_at = kMetadataHeaderSize + static_cast<std::uint64_t>(section_count) * kMetadataSectionSize;
    sub(body, vault_at, static_cast<std::uint64_t>(key_count) * 16);  // bounds check

    auto vault = [&](std::int32_t index) {
        if (index < 0 || static_cast<std::uint32_t>(index) >= key_count)
            throw FormatError("SCE section refers to key " + std::to_string(index) + " outside the vault");
        return sub(body, vault_at + static_cast<std::uint64_t>(index) * 16, 16);
    };

    std::vector<SceSegment> segments;
    for (std::uint32_t i = 0; i < section_count; i++) {
        const std::uint64_t at = kMetadataHeaderSize + static_cast<std::uint64_t>(i) * kMetadataSectionSize;
        const std::uint64_t offset = rd64(body, at);
        const std::uint64_t size = rd64(body, at + 8);
        const std::uint32_t encryption = rd32(body, at + 0x20);
        const auto key_index = static_cast<std::int32_t>(rd32(body, at + 0x24));
        const auto iv_index = static_cast<std::int32_t>(rd32(body, at + 0x28));
        const std::uint32_t compression = rd32(body, at + 0x2C);
        if (encryption != kEncryptionAes128Ctr)
            continue;
        Bytes data = aes128_ctr(vault(key_index), vault(iv_index), sub(file, offset, size));
        if (compression == kCompressionDeflate && !data.empty())  // an empty one is marked so too
            data = zlib_inflate(data);
        segments.push_back({static_cast<int>(i), std::move(data)});
    }
    return segments;
}

}  // namespace vitaemu
