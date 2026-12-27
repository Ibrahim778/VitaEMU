#include "console/backup.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>

#include "common/io.h"
#include "console/console.h"
#include "console/console_data.h"

namespace vitaemu {

namespace {

constexpr std::size_t kUdiSize = 0x200, kUdiOpenPsId = 0x100;
constexpr std::size_t kTokenAt = 0x400, kTokenSize = 0x80, kTokenFlag = 0x480, kSignatureAt = 0x5A0,
                      kSignatureSize = 0x100;
constexpr std::uint16_t kDevelopmentKit = 0x0101, kBoard = 0x0010;  // product code and sub code

[[noreturn]] void refuse(const std::string& why) { throw FormatError("the backup: " + why); }

Bytes part(const std::filesystem::path& dir, const char* name, std::size_t size) {
    Bytes data;
    try {
        data = read_file(dir / name);
    } catch (const std::exception&) {
        refuse(std::string("cannot read ") + name);
    }
    if (size && data.size() != size)
        refuse(std::string(name) + " is " + std::to_string(data.size()) + " bytes, not " + std::to_string(size));
    return data;
}

// TAG=DATA lines; a # and what follows it are a comment, spaces count for nothing.
std::map<std::string, std::string> settings(ByteSpan file) {
    std::map<std::string, std::string> found;
    std::string line;
    const auto end_line = [&] {
        line = line.substr(0, line.find('#'));
        std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
        if (const std::size_t at = line.find('='); at != std::string::npos) {
            if (!found.emplace(line.substr(0, at), line.substr(at + 1)).second)
                refuse("output.cfg has " + line.substr(0, at) + " twice");
        }
        line.clear();
    };
    for (std::uint8_t c : file)
        c == '\n' ? end_line() : line.push_back(static_cast<char>(c));
    end_line();
    return found;
}

int digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    c = static_cast<char>(c | 0x20);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// 16 bytes, as 32 digits.
Bytes identity(const std::map<std::string, std::string>& from, const char* tag) {
    const auto it = from.find(tag);
    if (it == from.end() || it->second.size() != 32 ||
        std::any_of(it->second.begin(), it->second.end(), [](char c) { return digit(c) < 0; }))
        refuse(std::string("output.cfg has no usable ") + tag);
    Bytes out(16);
    for (std::size_t i = 0; i < 16; i++)
        out[i] = static_cast<std::uint8_t>(digit(it->second[2 * i]) << 4 | digit(it->second[2 * i + 1]));
    return out;
}

std::uint32_t number(const std::map<std::string, std::string>& from, const char* tag) {
    const auto it = from.find(tag);
    char* end = nullptr;
    const unsigned long value = it == from.end() ? 0 : std::strtoul(it->second.c_str(), &end, 16);
    if (it == from.end() || it->second.empty() || *end || it->second.size() > 10)
        refuse(std::string("output.cfg has no usable ") + tag);
    return static_cast<std::uint32_t>(value);
}

std::uint32_t crc32(ByteSpan data) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (std::uint8_t b : data) {
        crc ^= b;
        for (int i = 0; i < 8; i++)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return ~crc;
}

}  // namespace

ConsoleBackup read_psp2etoi_backup(const std::filesystem::path& dir) {
    const std::map<std::string, std::string> cfg = settings(part(dir, "output.cfg", 0));
    const Bytes nvs = part(dir, "nvs.bin", kNvsSize);
    const auto input = cfg.find("INPUT");
    if (input == cfg.end() || input->second != "false")
        refuse("output.cfg is not one of a backup (INPUT is not false)");
    if (number(cfg, "NVS_OP0_OFFSET") != 0)
        refuse("output.cfg is not one of the whole storage (NVS_OP0_OFFSET)");
    if (number(cfg, "NVS_OP0_RWSIZE") != kNvsSize)
        refuse("output.cfg is not one of the whole storage (NVS_OP0_RWSIZE)");
    if (number(cfg, "NVS_OP0_BUFCRC") != crc32(nvs))
        refuse("nvs.bin is damaged, or not the one output.cfg was made with");

    ConsoleBackup out;
    out.ps_code = identity(cfg, "ConsoleID");
    out.open_psid = identity(cfg, "OpenPSID");
    std::error_code ec;
    if (std::filesystem::exists(dir / "udi.bin", ec)) {
        const Bytes udi = part(dir, "udi.bin", kUdiSize);
        if (!std::equal(out.ps_code.begin(), out.ps_code.end(), udi.begin()) ||
            !std::equal(out.open_psid.begin(), out.open_psid.end(), udi.begin() + kUdiOpenPsId))
            refuse("output.cfg and udi.bin are not of one console");
    }
    // Other loaders check a retail console's token, and other boards have other chips.
    // The high byte of each field is first.
    const auto field = [&](std::size_t at) { return out.ps_code[at] << 8 | out.ps_code[at + 1]; };
    if (field(4) != kDevelopmentKit)
        refuse("it is not of a development kit, and only those can be taken");
    if (field(6) != kBoard)
        refuse("the kit has another board than the one this emulator has (a PDEL-1000's)");

    if (!(nvs[kTokenFlag] & 1)) {
        const auto take = [&](std::size_t at, std::size_t size) {
            const auto from = nvs.begin() + static_cast<std::ptrdiff_t>(at);
            return Bytes(from, from + static_cast<std::ptrdiff_t>(size));
        };
        out.qa = ConsoleBackup::QaToken{take(kTokenAt, kTokenSize), take(kSignatureAt, kSignatureSize),
                                        take(kQaRecordSector * kSnvsSectorSize, kSnvsSectorSize)};
    }
    return out;
}

}  // namespace vitaemu
