#include "console/idstorage.h"

#include <algorithm>
#include <cstring>

namespace vitaemu {

namespace {

constexpr std::uint16_t kTableEntry = 0xFFF5, kFreeEntry = 0xFFFF, kFirstReserved = 0xFFF0;

std::uint16_t entry(const Bytes& data, std::size_t sector) { return rd16(data, sector * 2); }

void check_smi_keys(ByteSpan slot213, const SmiKeys& k) {
    if (slot213.size() != 32 || k.outer_seed.size() != 32 || k.inner_seed.size() != 32 || k.outer_key_iv.size() != 16 ||
        k.outer_iv.size() != 16 || k.inner_key_iv.size() != 16 || k.inner_iv.size() != 16)
        throw std::invalid_argument("SMI key material has the wrong size");
}

// second_loader derives each key by decrypting a seed with slot 0x213.
// A layer key: the seed encrypted with slot 0x213. second_loader starts Bigmac with
// direction 1 (encrypt), whatever the reference source's function name says.
Bytes derive(ByteSpan slot213, const Bytes& seed, const Bytes& iv) { return aes_cbc_encrypt(slot213, iv, seed); }

}  // namespace

IdStorage::IdStorage() : data_(kIdStorageSize, 0xFF) {
    for (std::size_t i = 0; i < kIdStorageTableSectors; i++)
        wr16(data_, i * 2, kTableEntry);
}

IdStorage IdStorage::from_bytes(ByteSpan data) {
    if (data.size() != kIdStorageSize) {
        throw FormatError("idstorage is " + std::to_string(data.size()) + " bytes; " + std::to_string(kIdStorageSize) +
                          " expected");
    }
    IdStorage out;
    out.data_.assign(data.begin(), data.end());
    for (std::size_t i = 0; i < kIdStorageTableSectors; i++) {
        if (entry(out.data_, i) != kTableEntry)
            throw FormatError("idstorage mapping table is not marked as a table");
    }
    return out;
}

std::optional<std::size_t> IdStorage::sector_of(std::uint16_t id) const {
    if (id >= kFirstReserved)
        return std::nullopt;
    for (std::size_t i = kIdStorageTableSectors; i < kIdStorageSectors; i++) {
        if (entry(data_, i) == id)
            return i;
    }
    return std::nullopt;
}

std::optional<Bytes> IdStorage::leaf(std::uint16_t id) const {
    const auto sector = sector_of(id);
    if (!sector)
        return std::nullopt;
    const auto from = data_.begin() + static_cast<std::ptrdiff_t>(*sector * kLeafSize);
    return Bytes(from, from + kLeafSize);
}

void IdStorage::set_leaf(std::uint16_t id, ByteSpan data) {
    if (id >= kFirstReserved)
        throw std::invalid_argument("idstorage leaf ID is reserved");
    if (data.size() > kLeafSize)
        throw std::invalid_argument("idstorage leaf data is longer than 512 bytes");
    auto sector = sector_of(id);
    if (!sector) {
        for (std::size_t i = kIdStorageTableSectors; i < kIdStorageSectors && !sector; i++) {
            if (entry(data_, i) == kFreeEntry)
                sector = i;
        }
        if (!sector)
            throw std::length_error("idstorage is full");
        wr16(data_, *sector * 2, id);
    }
    const auto leaf = std::span(data_).subspan(*sector * kLeafSize, kLeafSize);
    const auto rest = std::ranges::copy(data, leaf.begin()).out;
    std::fill(rest, leaf.end(), std::uint8_t{0xFF});
}

Bytes build_smi_leaf(std::uint32_t min_fw, ByteSpan slot213, const SmiKeys& keys, const RsaPrivateKey& signer) {
    check_smi_keys(slot213, keys);
    Bytes leaf(kLeafSize, 0);
    leaf[0] = 'S';
    leaf[1] = 'M';
    leaf[2] = 'I';
    wr16(leaf, 4, 1);  // version; the 16 bits after it stay zero
    wr32(leaf, 8, min_fw);
    wr32(leaf, 0x80, min_fw);

    // Inner layer over the payload area.
    const Bytes inner_key = derive(slot213, keys.inner_seed, keys.inner_key_iv);
    const Bytes payload = aes_cbc_encrypt(inner_key, keys.inner_iv, ByteSpan(leaf).subspan(0x80, 0x80));
    std::ranges::copy(payload, leaf.begin() + 0x80);

    // Signature over the plain part and the inner-encrypted payload.
    const Bytes signature = rsa_sign_sha256(signer, sha256(ByteSpan(leaf).first(0x100)));
    std::ranges::copy(signature, leaf.begin() + 0x100);

    // Outer layer over payload and signature, one chain.
    const Bytes outer_key = derive(slot213, keys.outer_seed, keys.outer_key_iv);
    const Bytes outer = aes_cbc_encrypt(outer_key, keys.outer_iv, ByteSpan(leaf).subspan(0x80, 0x180));
    std::ranges::copy(outer, leaf.begin() + 0x80);
    return leaf;
}

SmiContents open_smi_leaf(ByteSpan leaf_in, ByteSpan slot213, const SmiKeys& keys, const RsaPublicKey& verifier) {
    check_smi_keys(slot213, keys);
    if (leaf_in.size() != kLeafSize)
        throw FormatError("SMI leaf is not 512 bytes");
    Bytes leaf(leaf_in.begin(), leaf_in.end());
    if (leaf[0] != 'S' || leaf[1] != 'M' || leaf[2] != 'I' || leaf[3] > 1)
        throw FormatError("SMI leaf has the wrong magic");
    if (rd16(leaf, 4) > 1 || rd16(leaf, 6) != 0)
        throw FormatError("SMI leaf has an unknown version");
    for (std::size_t i = 0x0C; i < 0x80; i++) {
        if (leaf[i] != 0)
            throw FormatError("SMI leaf padding is not zero");
    }

    const Bytes outer_key = derive(slot213, keys.outer_seed, keys.outer_key_iv);
    const Bytes outer = aes_cbc_decrypt(outer_key, keys.outer_iv, ByteSpan(leaf).subspan(0x80, 0x180));
    std::ranges::copy(outer, leaf.begin() + 0x80);

    SmiContents out;
    out.signature_ok =
        rsa_verify_sha256(verifier, sha256(ByteSpan(leaf).first(0x100)), ByteSpan(leaf).subspan(0x100, 0x100));

    const Bytes inner_key = derive(slot213, keys.inner_seed, keys.inner_key_iv);
    const Bytes payload = aes_cbc_decrypt(inner_key, keys.inner_iv, ByteSpan(leaf).subspan(0x80, 0x80));
    out.min_fw = rd32(payload, 0);
    return out;
}

void write_default_leaves(IdStorage& storage) {
    const Bytes zero(kLeafSize, 0);
    for (std::uint16_t id = 0; id < 0x80; id++)
        storage.set_leaf(id, zero);
    static const char product[] = "PDEL100000010000";
    storage.set_leaf(0x115, ByteSpan(reinterpret_cast<const std::uint8_t*>(product), 16));
    storage.set_leaf(0x116, Bytes(4, 0));
    storage.set_leaf(0x117, Bytes(4, 0));
    storage.set_leaf(0x118, Bytes{0});
    storage.set_leaf(0x11A, Bytes{1});
    storage.set_leaf(0x11B, Bytes{0});
    storage.set_leaf(0x11C, Bytes{0});
}

}  // namespace vitaemu
