// Keys for SCE containers and loader images, read at run time from sceutils key files
// (keys.py, keys_internal.py, keys_external.py, keys_proto.py, keys_psp.py). No key is compiled in.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

enum class KeyType { Metadata = 0, Npdrm = 1 };
enum class SceType { Self = 1, Srvk = 2, Spkg = 3 };
enum class SelfType { None = 0, Kernel = 7, App = 8, Boot = 9, Secure = 0xB, User = 0xD };

struct KeyIv {
    Bytes key, iv;
    bool operator==(const KeyIv&) const = default;
};

class KeyStore {  // NOLINT(bugprone-exception-escape): MSVC's std::map allocates when moved
public:
    // Loads every sceutils key file in the directory. Throws std::runtime_error if the
    // directory holds none. Entries the parser cannot read are skipped, one warning each.
    static KeyStore load_sceutils_dir(const std::filesystem::path& dir, std::vector<std::string>* warnings = nullptr);

    void load_sceutils_text(std::string_view text, std::vector<std::string>* warnings = nullptr);

    // Every key registered for this container whose version range holds sysver and whose
    // revision is keyrev, in the order they were loaded. keyrev -1 matches any revision.
    std::vector<KeyIv> candidates(KeyType /*key_type*/, SceType /*sce_type*/, std::uint64_t sysver, int keyrev,
                                  SelfType /*self_type*/) const;

    // The ENC_KEY/ENC_IV style pairs of the key files: candidates for the loader images'
    // factory layer.
    const std::vector<KeyIv>& loader_keys() const { return loader_keys_; }

    // A key the chip has and no file of Sony's: a line "KIRK... = binascii.a2b_hex('..')",
    // by its whole name. nullptr if the files have none of that name.
    const Bytes* named(const std::string& name) const;

    std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        KeyType key_type{};
        SceType sce_type{};
        SelfType self_type{};
        int keyrev = 0;
        std::uint64_t minver = 0, maxver = 0;
        KeyIv value;
    };
    std::vector<Entry> entries_;
    std::vector<KeyIv> loader_keys_;
    std::map<std::string, Bytes> named_;
};

}  // namespace vitaemu
