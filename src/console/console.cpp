#include "console/console.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <stdexcept>
#include <string>

#include "common/io.h"
#include "common/numbers.h"
#include "firmware/motion_update.h"

namespace vitaemu {

namespace {

constexpr std::size_t kSlotSize = 32;
constexpr int kFormat = 2;
constexpr std::size_t kClockSize = 12;
constexpr unsigned kMemorySizeSwitch = 128, kPsTvSwitch = 152, kDevelopmentSwitch = 159;
constexpr unsigned kLeaveSwitchesSwitch = 203;     // the loader sets none that belong to the mode
constexpr std::uint32_t kCpVersion = 0x0004'1301;  // board 4, a PDEL-1000, with firmware 1.3.0.1

Bytes read_part(const std::filesystem::path& dir, const char* name, std::size_t expected) {
    Bytes data;
    try {
        data = read_file(dir / name);
    } catch (const std::exception&) {
        throw FormatError("console " + dir.string() + ": cannot read " + name);
    }
    if (expected != 0 && data.size() != expected) {
        throw FormatError("console " + dir.string() + ": " + name + " is " + std::to_string(data.size()) + " bytes; " +
                          std::to_string(expected) + " expected");
    }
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
    // SNVS sectors 0 and 1 are sealed when firmware is installed (console_data.cpp);
    // until then they are blank.
    std::fill(c.nvs_.begin(), c.nvs_.begin() + 0x40, std::uint8_t{0});
    // NVS bytes second_loader reads (docs/hardware/ernie.md):
    c.nvs_[0x480] = 1;  // bit 0 set: no QA token stored, so the loader skips its QA token check
    // 0x481 stays 0xFF: the loader does not ask the syscon to power the debug UART.
    // 0x4A0 stays 0xFF: no update in progress; it becomes the boot loader's first boot flag.
    // 0x486 stays 0xFF: no memory card (set_memory_card).
    c.nvs_[0x4C4] = 0;
    c.scratchpad_.assign(kScratchpadSize, 0);  // on a devkit: every DIP switch off (set_dip_switch)

    // Identity, at the places second_loader reads it. The MACs are added on install.
    Bytes leaf44(kLeafSize, 0);
    // The high byte of each field is first: company code 1, product code 0x0101 (a development
    // kit), product sub code 0x0010 (a PDEL-1000's board).
    leaf44[kPsCodeOffset + 3] = 0x01;
    leaf44[kPsCodeOffset + 4] = leaf44[kPsCodeOffset + 5] = 0x01;
    leaf44[kPsCodeOffset + 7] = 0x10;
    c.idstorage_.set_leaf(kPsCodeLeaf, leaf44);
    Bytes leaf46(kLeafSize, 0);
    const Bytes psid = random.bytes(16);
    std::ranges::copy(psid, leaf46.begin() + kOpenPsIdOffset);
    c.idstorage_.set_leaf(kOpenPsIdLeaf, leaf46);
    return c;
}

void Console::make_handheld() {
    Bytes leaf44 = *idstorage_.leaf(kPsCodeLeaf);
    leaf44[kPsCodeOffset + 5] = 0x05;
    idstorage_.set_leaf(kPsCodeLeaf, leaf44);
    static const char product[] = "PCH01004ZA010000";  // docs/boot/idstorage.md, leaf 0x115
    idstorage_.set_leaf(0x115, ByteSpan(reinterpret_cast<const std::uint8_t*>(product), 16));
    std::ranges::fill(scratchpad_, std::uint8_t{0});
}

void Console::make_test_kit() {
    make_handheld();
    Bytes leaf44 = *idstorage_.leaf(kPsCodeLeaf);
    leaf44[kPsCodeOffset + 5] = 0x02;
    idstorage_.set_leaf(kPsCodeLeaf, leaf44);
    idstorage_.set_leaf(0x115, bytes_in("PTEL100000010000"));
}

void Console::make_television() {
    make_handheld();
    // Product sub code 0x0201. By its bit 9 the kernel knows a PS TV; the rest is not checked against a real one.
    Bytes leaf44 = *idstorage_.leaf(kPsCodeLeaf);
    leaf44[kPsCodeOffset + 6] = 0x02;
    leaf44[kPsCodeOffset + 7] = 0x01;
    idstorage_.set_leaf(kPsCodeLeaf, leaf44);
    idstorage_.set_leaf(0x115, bytes_in("VTE01016AB220000"));
    idstorage_.set_leaf(0x11A, Bytes{0x11});
}

bool Console::television() const {
    const std::optional<Bytes> product = idstorage_.leaf(0x115);
    return from_shop() && product && text_in(*product).starts_with("VTE");
}

bool Console::from_shop() const {
    const Bytes code = ps_code();
    return code[4] != 0x01 || code[5] != 0x01;
}

bool Console::test_kit() const {
    const Bytes code = ps_code();
    return code[4] == 0x01 && code[5] == 0x02;
}

Console Console::create_from(Random& random, const ConsoleBackup& backup) {
    Console c = create(random);
    c.imported_ = true;
    Bytes leaf44(kLeafSize, 0);
    Bytes leaf46(kLeafSize, 0);
    std::ranges::copy(backup.ps_code, leaf44.begin() + kPsCodeOffset);
    std::ranges::copy(backup.open_psid, leaf46.begin() + kOpenPsIdOffset);
    c.idstorage_.set_leaf(kPsCodeLeaf, leaf44);
    c.idstorage_.set_leaf(kOpenPsIdLeaf, leaf46);
    if (backup.qa) {
        std::copy(backup.qa->token.begin(), backup.qa->token.end(), c.nvs_.begin() + 0x400);
        std::copy(backup.qa->signature.begin(), backup.qa->signature.end(), c.nvs_.begin() + 0x5A0);
        c.nvs_[0x480] &= 0xFE;  // there is a token
        c.qa_record_ = backup.qa->record;
    }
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
    installed_version_ = fw;
}

void Console::set_memory_card(bool on) { nvs_.at(0x486) = on ? 0xFE : 0xFF; }

bool Console::memory_card() const { return !(nvs_.at(0x486) & 1); }

bool Console::dip_switch(unsigned n) const {
    if (n > 255)
        throw std::invalid_argument("DIP switch " + std::to_string(n) + ": they are numbered 0 to 255");
    return (scratchpad_[kDipSwitchOffset + n / 8] >> (n % 8)) & 1;
}

// Eight little-endian words, so switch n (bit n & 31 of word n >> 5) is bit n & 7 of
// byte n >> 3.
void Console::check_dip_switch_can_be_set(unsigned n) {
    if (n > 255)
        throw std::invalid_argument("DIP switch " + std::to_string(n) + ": they are numbered 0 to 255");
    if (n >= 96 && n <= 127) {
        throw std::invalid_argument("DIP switch " + std::to_string(n) +
                                    " cannot be set: switches 96-127 are the ASLR seed, which second_loader "
                                    "replaces with a random number on every boot");
    }
}

void Console::set_dip_switch(unsigned n, bool on) { set_switch(scratchpad_, n, on); }

void Console::set_switch(Bytes& scratchpad, unsigned n, bool on) {
    check_dip_switch_can_be_set(n);
    std::uint8_t& byte = scratchpad[kDipSwitchOffset + n / 8];
    const auto bit = static_cast<std::uint8_t>(1u << (n % 8));
    byte = on ? (byte | bit) : (byte & static_cast<std::uint8_t>(~bit));
}

void Console::give_cp_words(Bytes& scratchpad, std::uint32_t time, std::uint32_t seconds) {
    const auto at = [](unsigned word) { return kDipSwitchOffset + 4 * word; };
    if (rd32(scratchpad, at(1)) == 0) {
        wr32(scratchpad, at(4),
             rd32(scratchpad, at(4)) | 1u << (kMemorySizeSwitch & 31) | 1u << (kDevelopmentSwitch & 31));
    }
    wr32(scratchpad, at(0), time);
    wr32(scratchpad, at(1), kCpVersion);
    wr32(scratchpad, at(2), seconds);
}

void Console::set_development_mode(bool on) {
    wr32(scratchpad_, kDipSwitchOffset + 4, kCpVersion);
    set_dip_switch(kMemorySizeSwitch, true);
    set_dip_switch(kDevelopmentSwitch, on);
    if (on)
        set_dip_switch(kLeaveSwitchesSwitch, false);
}

bool Console::development_mode() const {
    const bool new_one = rd32(scratchpad_, kDipSwitchOffset + 4) == 0;  // it gets the switch as it starts
    return new_one || dip_switch(kDevelopmentSwitch);
}

bool Console::plays_ps_tv() const { return dip_switch(kPsTvSwitch) && development_mode(); }

Bytes Console::ps_code() const {
    const Bytes leaf = *idstorage_.leaf(kPsCodeLeaf);
    return {leaf.begin() + kPsCodeOffset, leaf.begin() + kPsCodeOffset + 16};
}

Bytes Console::open_psid() const {
    const Bytes leaf = *idstorage_.leaf(kOpenPsIdLeaf);
    return {leaf.begin() + kOpenPsIdOffset, leaf.begin() + kOpenPsIdOffset + 16};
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
    save_syscon(dir);
    if (!syscon_update_.empty())
        write_file_atomic(dir / "syscon_update.bin", syscon_update_);
    save_motion(dir);
    save_cp(dir);
    if (!qa_record_.empty())
        write_file_atomic(dir / "qa_record.bin", qa_record_);
    const std::string version = std::format("0x{:08X}", installed_version_);
    std::string profile = from_shop() ? "handheld" : "dev";
    if (television())
        profile = "television";
    if (test_kit())
        profile = "test kit";
    const std::string json = std::string("{\n") + "  \"format\": " + std::to_string(kFormat) +
                             ",\n"
                             "  \"profile\": \"" +
                             profile +
                             "\",\n"
                             "  \"identity\": \"" +
                             (imported_ ? "imported" : "generated") +
                             "\",\n"
                             "  \"installed_version\": \"" +
                             version +
                             "\",\n"
                             "  \"generated\": [\"keyring\", \"idstorage\", \"nvs\", \"scratchpad\", \"smi_key\"],\n"
                             "  \"not_generated\": [\n"
                             "    \"idstorage leaves 0x000-0x007 and 0x020-0x027 (PSP certificates)\",\n"
                             "    \"idstorage leaves 0x040-0x04F (PSP2 certificates), except the PsCode and OpenPSID "
                             "sections the loader checks\",\n"
                             "    \"idstorage leaf 0x07E (certificate signature)\",\n"
                             "    \"idstorage leaves 0x116 and 0x118 (colour and audio parameters, set to zero)\",\n"
                             "    \"SNVS management data magic and version\"\n"
                             "  ],\n"
                             "  \"standins\": [\"SMI leaf signed by smi_key.der, not by SCE\"" +
                             (imported_ ? ", \"the imported identity is sealed with keys made by VitaEMU\"" : "") +
                             (motion_flash_.empty() ? "" : ", \"motion sensor calibration made by VitaEMU\"") +
                             "]\n"
                             "}\n";
    write_file_atomic(dir / "console.json", bytes_in(json));
}

void Console::save_motion(const std::filesystem::path& dir) const {
    if (!motion_flash_.empty())
        write_file_atomic(dir / "motion_flash.bin", motion_flash_);
}

void Console::save_cp(const std::filesystem::path& dir) const {
    if (!cp_firmware_)
        return;
    Bytes bytes(4);
    wr32(bytes, 0, *cp_firmware_);
    write_file_atomic(dir / "cp.bin", bytes);
}

void Console::save_syscon(const std::filesystem::path& dir) const {
    write_file_atomic(dir / "nvs.bin", nvs_);
    write_file_atomic(dir / "scratchpad.bin", scratchpad_);
    if (clock_) {
        Bytes bytes(kClockSize);
        wr32(bytes, 0, clock_->half_seconds);
        wr32(bytes, 4, static_cast<std::uint32_t>(clock_->stopped));
        wr32(bytes, 8, static_cast<std::uint32_t>(clock_->stopped >> 32));
        write_file_atomic(dir / "clock.bin", bytes);
    }
}

std::uint32_t Console::Clock::at(std::uint64_t now) const {
    return half_seconds + static_cast<std::uint32_t>(now > stopped ? 2 * (now - stopped) : 0);
}

Console Console::load(const std::filesystem::path& dir) {
    Console c;
    const Bytes json_bytes = read_part(dir, "console.json", 0);
    const std::string json(json_bytes.begin(), json_bytes.end());
    const std::string format = json_value(json, "format");
    if (format == "1") {
        throw FormatError("console " + dir.string() +
                          " is format 1, from before the loader's checks on console data were supported. "
                          "Create a new one with: vitaemu-fw console new <dir>");
    }
    if (format != std::to_string(kFormat))
        throw FormatError("console " + dir.string() + ": console.json is not format " + std::to_string(kFormat));
    const auto version = read_hex(json_value(json, "installed_version"));
    if (!version)
        throw FormatError("console " + dir.string() + ": console.json has no usable installed_version");
    c.installed_version_ = *version;
    const Bytes keyring = read_part(dir, "keyring.bin", owned_slots().size() * kSlotSize);
    std::size_t at = 0;
    for (std::uint32_t id : owned_slots()) {
        const auto from = keyring.begin() + static_cast<std::ptrdiff_t>(at);
        c.slots_[id].assign(from, from + kSlotSize);
        at += kSlotSize;
    }
    try {
        c.idstorage_ = IdStorage::from_bytes(read_part(dir, "idstorage.bin", kIdStorageSize));
    } catch (const FormatError& e) {
        if (std::string(e.what()).starts_with("console "))
            throw;
        throw FormatError("console " + dir.string() + ": idstorage.bin: " + e.what());
    }
    c.nvs_ = read_part(dir, "nvs.bin", kNvsSize);
    c.scratchpad_ = read_part(dir, "scratchpad.bin", kScratchpadSize);
    std::error_code ec;
    if (std::filesystem::exists(dir / "syscon_update.bin", ec))
        c.syscon_update_ = read_part(dir, "syscon_update.bin", 0);
    c.imported_ = json_value(json, "identity") == "imported";
    if (std::filesystem::exists(dir / "qa_record.bin", ec))
        c.qa_record_ = read_part(dir, "qa_record.bin", 32);
    if (std::filesystem::exists(dir / "motion_flash.bin", ec))
        c.motion_flash_ = read_part(dir, "motion_flash.bin", kMotionFlashSize);
    if (std::filesystem::exists(dir / "cp.bin", ec))
        c.cp_firmware_ = rd32(read_part(dir, "cp.bin", 4), 0);
    if (std::filesystem::exists(dir / "clock.bin", ec)) {
        const Bytes bytes = read_part(dir, "clock.bin", kClockSize);
        c.clock_ = Clock{rd32(bytes, 0), rd64(bytes, 4)};
    }
    try {
        c.smi_key_ = rsa_load_der(read_part(dir, "smi_key.der", 0));
    } catch (const FormatError& e) {
        if (std::string(e.what()).starts_with("console "))
            throw;
        throw FormatError("console " + dir.string() + ": smi_key.der is not a usable RSA key");
    }
    return c;
}

}  // namespace vitaemu
