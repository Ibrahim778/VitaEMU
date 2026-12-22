// An emulated console's identity: a directory of plain files, kept outside the
// repository. Everything in it is generated; console.json says which parts stand in
// for things only a real console has.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <vector>

#include "common/bytes.h"
#include "console/idstorage.h"
#include "crypto/crypto.h"

namespace vitaemu {

inline constexpr std::size_t kNvsSize = 0xB60;

class Console {
public:
    // The keyring slots a console owns, in the order keyring.bin stores them.
    static const std::vector<std::uint32_t>& owned_slots();

    static Console create(Random& random);
    // Throws FormatError naming the file that is missing, the wrong size or unreadable.
    static Console load(const std::filesystem::path& dir);
    void save(const std::filesystem::path& dir) const;
    // Writes only what an installation changes (idstorage, syscon storage, console.json)
    // into an existing console directory. The keys are written once, by save, and never
    // again: losing them would make the console's storage unreadable for good.
    void save_state(const std::filesystem::path& dir) const;

    // 32 bytes. Throws std::out_of_range for a slot the console does not own.
    ByteSpan slot(std::uint32_t id) const;
    IdStorage& idstorage() { return idstorage_; }
    const IdStorage& idstorage() const { return idstorage_; }
    Bytes& nvs() { return nvs_; }
    const Bytes& nvs() const { return nvs_; }
    const RsaPrivateKey& smi_key() const { return smi_key_; }

    std::uint32_t installed_version() const { return installed_version_; }  // 0: nothing installed
    // Rewrites the SMI leaf and the version sector of the syscon's storage.
    void set_installed_version(std::uint32_t fw, const SmiKeys& keys);

    // SHA-256 of the keyring: identifies the console without revealing anything in it.
    Bytes fingerprint() const;

private:
    Console() = default;
    Bytes keyring_bytes() const;
    std::map<std::uint32_t, Bytes> slots_;
    IdStorage idstorage_;
    Bytes nvs_;
    RsaPrivateKey smi_key_;
    std::uint32_t installed_version_ = 0;
};

}  // namespace vitaemu
