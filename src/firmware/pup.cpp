#include "firmware/pup.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <map>

namespace vitaemu {

namespace {

const std::map<std::uint64_t, const char*> kPlainNames = {
    {0x100, "version.txt"},      {0x101, "license.xml"},      {0x200, "psp2swu.self"},     {0x204, "cui_setupper.self"},
    {0x400, "package_scewm.wm"}, {0x401, "package_sceas.as"}, {0x2005, "UpdaterES1.CpUp"}, {0x2006, "UpdaterES2.CpUp"},
};

// System package kinds, indexed by the type byte of the SPKG header. Names follow sceutils.
constexpr std::array<const char*, 28> kPackageKinds = {
    "unknown0",  "os0",          "unknown2",  "unknown3", "vs0_chmod",   "unknown5",  "unknown6",
    "unknown7",  "pervasive8",   "boot_slb2", "vs0",      "devkit_cp",   "motionC",   "bbmc",
    "unknownE",  "motionF",      "touch10",   "touch11",  "syscon12",    "syscon13",  "pervasive14",
    "unknown15", "vs0_tarpatch", "sa0",       "pd0",      "pervasive19", "unknown1A", "psp_emulist",
};

constexpr std::uint32_t kSceMagic = 0x00454353;

}  // namespace

Pup parse_pup(ByteSpan file) {
    if (file.size() < 0x80 || std::memcmp(file.data(), "SCEUF", 5) != 0)
        throw FormatError("not a PUP: the file does not start with SCEUF");

    Pup pup;
    pup.format_version = rd32(file, 0x08);
    pup.firmware_version = rd32(file, 0x10);
    pup.build = rd32(file, 0x14);
    const std::uint32_t count = rd32(file, 0x18);
    if (static_cast<std::uint64_t>(count) * 0x20 > file.size() - 0x80)
        throw FormatError("PUP entry table (" + std::to_string(count) + " entries) runs past the end of the file");

    std::map<unsigned, int> per_kind;
    for (std::uint32_t i = 0; i < count; i++) {
        const std::uint64_t at = 0x80 + static_cast<std::uint64_t>(i) * 0x20;
        PupEntry entry{rd64(file, at), rd64(file, at + 8), rd64(file, at + 16), {}};
        if (entry.offset > file.size() || entry.size > file.size() - entry.offset) {
            throw FormatError("PUP entry " + std::to_string(i) + " (offset " + std::to_string(entry.offset) +
                              ", size " + std::to_string(entry.size) + ") lies outside the file");
        }

        char buffer[64];
        if (const auto plain = kPlainNames.find(entry.type); plain != kPlainNames.end()) {
            entry.name = plain->second;
        } else {
            std::snprintf(buffer, sizeof buffer, "unknown-0x%llx.pkg", static_cast<unsigned long long>(entry.type));
            entry.name = buffer;
            const ByteSpan data =
                file.subspan(static_cast<std::size_t>(entry.offset), static_cast<std::size_t>(entry.size));
            if (data.size() >= 24 && rd32(data, 0) == kSceMagic && rd32(data, 4) == 3 &&
                (rd32(data, 8) & 0xFFFF00FFu) == 0x30040u) {
                const std::uint64_t header_length = rd64(data, 16);
                if (header_length < data.size() && data.size() - header_length > 4) {
                    const unsigned kind = rd8(data, header_length + 4);
                    if (kind < kPackageKinds.size()) {
                        std::snprintf(buffer, sizeof buffer, "%s-%02d.pkg", kPackageKinds[kind], per_kind[kind]++);
                        entry.name = buffer;
                    }
                }
            }
        }
        pup.entries.push_back(std::move(entry));
    }
    return pup;
}

}  // namespace vitaemu
