#include "console/console.h"

#include <cstdio>
#include <ctime>
#include <string>

#include "common/io.h"

namespace vitaemu {

namespace {

constexpr std::size_t kSlotSize = 32;
constexpr int kFormat = 1;

Bytes read_part(const std::filesystem::path& dir, const char* name, std::size_t expected) {
    Bytes data;
    try {
        data = read_file(dir / name);
    } catch (const std::exception&) {
        throw FormatError("console " + dir.string() + ": cannot read " + name);
    }
    if (expected != 0 && data.size() != expected)
        throw FormatError("console " + dir.string() + ": " + name + " is " + std::to_string(data.size()) +
                          " bytes; " + std::to_string(expected) + " expected");
    return data;
}

// The value of a top-level "key": number or "key": "string" in the small JSON we write.
std::string json_value(const std::string& text, const std::string& key) {
    const std::size_t at = text.find("\"" + key + "\"");
    if (at == std::string::npos)
        return "";
    std::size_t p = text.find(':', at);
    if (p == std::string::npos)
        return "";
    p = text.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos)
        return "";
    if (text[p] == '"') {
        const std::size_t end = text.find('"', p + 1);
        return end == std::string::npos ? "" : text.substr(p + 1, end - p - 1);
    }
    const std::size_t end = text.find_first_of(",}\r\n", p);
    return text.substr(p, end == std::string::npos ? std::string::npos : end - p);
}

}  // namespace

const std::vector<std::uint32_t>& Console::owned_slots() {
    static const std::vector<std::uint32_t> slots = [] {
        std::vector<std::uint32_t> s;
        for (std::uint32_t i = 0x200; i <= 0x207; i++)
            s.push_back(i);
        for (std::uint32_t i = 0x20E; i <= 0x217; i++)
            s.push_back(i);
        for (std::uint32_t i : {0x600u, 0x601u, 0x602u, 0x606u, 0x607u})
            s.push_back(i);
        return s;
    }();
    return slots;
}

Console Console::create(Random& random) {
    Console c;
    for (std::uint32_t id : owned_slots())
        c.slots_[id] = random.bytes(kSlotSize);
    c.smi_key_ = rsa_generate_2048(random);
    write_default_leaves(c.idstorage_);
    c.nvs_.assign(kNvsSize, 0xFF);
    // SNVS, logical content. Sector 0: management data, all clear: storage and QA flags
    // initialised, no manufacturing or SD mode. Its magic, version and CMAC are not
    // known and stay zero. Sector 1: the firmware version words.
    std::fill(c.nvs_.begin(), c.nvs_.begin() + 0x40, std::uint8_t{0});
    c.nvs_[0x480] = 1;  // QA token flag: not set
    c.nvs_[0x4C4] = 0;
    return c;
}

Bytes Console::keyring_bytes() const {
    Bytes out;
    for (std::uint32_t id : owned_slots()) {
        const Bytes& value = slots_.at(id);
        out.insert(out.end(), value.begin(), value.end());
    }
    return out;
}

Bytes Console::fingerprint() const { return sha256(keyring_bytes()); }

ByteSpan Console::slot(std::uint32_t id) const {
    const auto it = slots_.find(id);
    if (it == slots_.end())
        throw std::out_of_range("keyring slot is not one the console owns");
    return it->second;
}

void Console::set_installed_version(std::uint32_t fw, const SmiKeys& keys) {
    idstorage_.set_leaf(kSmiLeaf, build_smi_leaf(fw, slot(0x213), keys, smi_key_));
    for (std::size_t i = 0; i < 4; i++)
        wr32(nvs_, 0x20 + i * 4, fw);
    installed_version_ = fw;
}

void Console::save(const std::filesystem::path& dir) const {
    std::filesystem::create_directories(dir);
    write_file_atomic(dir / "keyring.bin", keyring_bytes());
    write_file_atomic(dir / "smi_key.der", smi_key_.der);
    save_state(dir);
}

void Console::save_state(const std::filesystem::path& dir) const {
    std::error_code ec;
    if (!std::filesystem::exists(dir / "keyring.bin", ec))
        throw FormatError("console " + dir.string() + ": no keyring.bin; this is not a console directory");
    write_file_atomic(dir / "idstorage.bin", idstorage_.bytes());
    write_file_atomic(dir / "nvs.bin", nvs_);
    char version[16];
    std::snprintf(version, sizeof version, "0x%08X", installed_version_);
    const std::string json = std::string("{\n") +
        "  \"format\": " + std::to_string(kFormat) + ",\n"
        "  \"profile\": \"dev\",\n"
        "  \"installed_version\": \"" + version + "\",\n"
        "  \"generated\": [\"keyring\", \"idstorage\", \"nvs\", \"smi_key\"],\n"
        "  \"not_generated\": [\n"
        "    \"idstorage leaves 0x000-0x007 and 0x020-0x027 (PSP certificates)\",\n"
        "    \"idstorage leaves 0x040-0x04F (PSP2 certificates: ConsoleId, OpenPSID)\",\n"
        "    \"idstorage leaf 0x07E (certificate signature)\",\n"
        "    \"idstorage leaves 0x116 and 0x118 (colour and audio parameters, set to zero)\",\n"
        "    \"SNVS management data magic, version and CMAC\"\n"
        "  ],\n"
        "  \"standins\": [\"SMI leaf signed by smi_key.der, not by SCE\"]\n"
        "}\n";
    write_file_atomic(dir / "console.json", ByteSpan(reinterpret_cast<const std::uint8_t*>(json.data()), json.size()));
}

Console Console::load(const std::filesystem::path& dir) {
    Console c;
    const Bytes json_bytes = read_part(dir, "console.json", 0);
    const std::string json(json_bytes.begin(), json_bytes.end());
    if (json_value(json, "format") != std::to_string(kFormat))
        throw FormatError("console " + dir.string() + ": console.json is not format " + std::to_string(kFormat));
    try {
        c.installed_version_ = static_cast<std::uint32_t>(std::stoul(json_value(json, "installed_version"), nullptr, 16));
    } catch (const std::exception&) {
        throw FormatError("console " + dir.string() + ": console.json has no usable installed_version");
    }
    const Bytes keyring = read_part(dir, "keyring.bin", owned_slots().size() * kSlotSize);
    std::size_t at = 0;
    for (std::uint32_t id : owned_slots()) {
        c.slots_[id].assign(keyring.begin() + at, keyring.begin() + at + kSlotSize);
        at += kSlotSize;
    }
    try {
        c.idstorage_ = IdStorage::from_bytes(read_part(dir, "idstorage.bin", kIdStorageSize));
    } catch (const FormatError& e) {
        if (std::string(e.what()).rfind("console ", 0) == 0)
            throw;
        throw FormatError("console " + dir.string() + ": idstorage.bin: " + e.what());
    }
    c.nvs_ = read_part(dir, "nvs.bin", kNvsSize);
    try {
        c.smi_key_ = rsa_load_der(read_part(dir, "smi_key.der", 0));
    } catch (const FormatError& e) {
        if (std::string(e.what()).rfind("console ", 0) == 0)
            throw;
        throw FormatError("console " + dir.string() + ": smi_key.der is not a usable RSA key");
    }
    return c;
}

}  // namespace vitaemu
