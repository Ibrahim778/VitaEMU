// IdStorage: the eMMC partition of per-console data, and its SMI leaf.
// Layout: docs/boot/idstorage.md. The SMI steps follow psp2 second_loader/slb2.c
// (idStorageVerifyAndDecryptSmiLeaf).
#pragma once

#include <cstdint>
#include <optional>

#include "common/bytes.h"
#include "crypto/crypto.h"

namespace vitaemu {

inline constexpr std::size_t kIdStorageSectors = 1024;
inline constexpr std::size_t kIdStorageSize = kIdStorageSectors * 512;
inline constexpr std::size_t kIdStorageTableSectors = 32;
inline constexpr std::size_t kLeafSize = 512;
inline constexpr std::uint16_t kSmiLeaf = 0x80;

class IdStorage {
public:
    IdStorage();  // an empty table and no leaves
    // Throws FormatError when the size or the table's own entries are wrong.
    static IdStorage from_bytes(ByteSpan data);
    const Bytes& bytes() const { return data_; }

    // Stores up to 512 bytes, padded with 0xFF. A leaf keeps its sector when rewritten;
    // a new one takes the lowest free sector. Throws std::invalid_argument for a
    // reserved ID or oversized data, std::length_error when the partition is full.
    void set_leaf(std::uint16_t id, ByteSpan data);
    std::optional<Bytes> leaf(std::uint16_t id) const;
    // The sector a leaf is stored in.
    std::optional<std::size_t> sector_of(std::uint16_t id) const;

private:
    Bytes data_;
};

// The constants second_loader uses on the SMI leaf. In real use they come from the
// user's key file; tests make them up.
struct SmiKeys {
    Bytes outer_seed, outer_key_iv, outer_iv;  // 32, 16, 16 bytes
    Bytes inner_seed, inner_key_iv, inner_iv;
};

// Builds the SMI leaf for a console whose keyring slot 0x213 is `slot213`, signed with
// `signer`. Throws std::invalid_argument when a key has the wrong size.
Bytes build_smi_leaf(std::uint32_t min_fw, ByteSpan slot213, const SmiKeys& keys, const RsaPrivateKey& signer);

struct SmiContents {
    std::uint32_t min_fw = 0;  // from the encrypted payload
    bool signature_ok = false;
};
// Does what second_loader does: checks the plain part, removes the outer layer, checks
// the signature against `verifier`, removes the inner layer. Throws FormatError when
// the magic, version or zero padding is wrong.
SmiContents open_smi_leaf(ByteSpan leaf, ByteSpan slot213, const SmiKeys& keys, const RsaPublicKey& verifier);

// The leaves a new console starts with, apart from the SMI leaf. Certificate leaves are
// present and zero: see console.json's "not_generated".
void write_default_leaves(IdStorage& storage);

}  // namespace vitaemu
