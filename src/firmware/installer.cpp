#include "firmware/installer.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>

#include "common/io.h"
#include "firmware/pup.h"
#include "firmware/sce.h"
#include "firmware/slb2.h"
#include "firmware/slsk.h"

namespace vitaemu {

namespace {

namespace fs = std::filesystem;

bool ends_with(const std::string& s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string segment_name(const std::string& file, int index) {
    char suffix[16];
    std::snprintf(suffix, sizeof suffix, ".seg%02d", index);
    return file + suffix;
}

// Decrypts an SCE container and writes its segments next to each other in `dir`.
// Returns the segment indices written.
std::vector<int> decrypt_to_segments(ByteSpan file, const std::string& name, const fs::path& dir,
                                     const KeyStore& keys) {
    std::vector<int> written;
    for (const SceSegment& segment : sce_decrypt(file, keys)) {
        write_file(dir / segment_name(name, segment.index), segment.data);
        written.push_back(segment.index);
    }
    return written;
}

void append_file(std::ofstream& out, const fs::path& source) {
    std::ifstream in(source, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open " + source.string());
    // Not `out << in.rdbuf()`: that sets failbit when the source is empty.
    std::vector<char> buffer(1 << 20);
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        out.write(buffer.data(), in.gcount());
    }
    if (in.bad() || !out)
        throw std::runtime_error("cannot append " + source.string());
}

void unpack_slb2_image(ByteSpan image, const fs::path& out, const KeyStore& keys, UnpackReport& report) {
    const fs::path raw_dir = out / "SLB2";
    const fs::path dec_dir = out / "SLB2_dec";
    fs::create_directories(raw_dir);
    fs::create_directories(dec_dir);

    const auto entries = parse_slb2(image);
    report.log.push_back("SLB2: " + std::to_string(entries.size()) + " files");
    for (const Slb2Entry& entry : entries) {
        const ByteSpan data =
            image.subspan(static_cast<std::size_t>(entry.offset), static_cast<std::size_t>(entry.size));
        try {
            write_file(raw_dir / entry.name, data);
            report.log.push_back("  SLB2/" + entry.name + " (" + std::to_string(entry.size) + " bytes)");
            if (ends_with(entry.name, ".enc")) {
                const std::string stem = entry.name.substr(0, entry.name.size() - 4);
                write_file(dec_dir / (stem + ".bin"), slsk_decrypt_factory(data, keys.loader_keys()));
                report.log.push_back("  SLB2_dec/" + stem + ".bin");
            } else if (ends_with(entry.name, ".enp")) {
                report.log.push_back("  " + entry.name + ": has a second encryption layer, left as stored");
            } else if (entry.name == "kprx_auth_sm.self") {
                report.log.push_back("  " + entry.name + ": secure module, left as stored");
            } else {
                const auto segments = decrypt_to_segments(data, entry.name, dec_dir, keys);
                report.log.push_back("  SLB2_dec/" + entry.name + ": " + std::to_string(segments.size()) + " segments");
            }
        } catch (const std::exception& e) {
            report.failures.push_back("SLB2/" + entry.name + ": " + e.what());
        }
    }
}

}  // namespace

UnpackReport unpack_slb2(const fs::path& image, const fs::path& out, const KeyStore& keys) {
    UnpackReport report;
    const Bytes data = read_file(image);
    unpack_slb2_image(data, out, keys, report);
    return report;
}

UnpackReport unpack_pup(const fs::path& pup_path, const fs::path& out, const KeyStore& keys) {
    UnpackReport report;
    const Bytes file = read_file(pup_path);
    const Pup pup = parse_pup(file);

    const fs::path raw_dir = out / "PUP";
    const fs::path dec_dir = out / "PUP_dec";
    fs::create_directories(raw_dir);
    fs::create_directories(dec_dir);

    char line[160];
    std::snprintf(line, sizeof line, "PUP format %u, firmware 0x%08X, build %u, %zu entries", pup.format_version,
                  pup.firmware_version, pup.build, pup.entries.size());
    report.log.push_back(line);

    // One payload image per group: multi-part packages share a group named after their
    // kind and are joined in part order; a single-part package is its own group.
    struct Part {
        std::uint64_t index;
        fs::path segment;
    };
    std::map<std::string, std::vector<Part>> groups;

    for (const PupEntry& entry : pup.entries) {
        const ByteSpan data(file.data() + entry.offset, static_cast<std::size_t>(entry.size));
        try {
            write_file(raw_dir / entry.name, data);
        } catch (const std::exception& e) {
            report.failures.push_back("entry " + entry.name + ": " + e.what());
            continue;
        }
        std::snprintf(line, sizeof line, "  PUP/%s (type 0x%llx, %llu bytes)", entry.name.c_str(),
                      static_cast<unsigned long long>(entry.type), static_cast<unsigned long long>(entry.size));
        report.log.push_back(line);

        if (!ends_with(entry.name, ".pkg"))
            continue;
        if (entry.name.rfind("unknown-0x", 0) == 0) {
            report.log.push_back("  " + entry.name + ": not a system package, left as stored");
            continue;
        }
        try {
            const auto segments = decrypt_to_segments(data, entry.name, dec_dir, keys);
            report.log.push_back("  PUP_dec/" + entry.name + ": " + std::to_string(segments.size()) + " segments");
            // Segment 2 is the payload.
            if (std::find(segments.begin(), segments.end(), 2) == segments.end())
                continue;
            const std::string base = entry.name.substr(0, entry.name.size() - 4);  // without ".pkg"
            const std::string kind = base.substr(0, base.rfind('-'));
            if (kind == "vs0_tarpatch")
                continue;  // each part is a separate archive, not a piece of one image
            const SpkgInfo info = spkg_info(data);
            const fs::path segment = dec_dir / segment_name(entry.name, 2);
            if (info.total_parts > 1)
                groups[kind].push_back({info.part_index, segment});
            else
                groups[base].push_back({1, segment});
        } catch (const std::exception& e) {
            report.failures.push_back("package " + entry.name + ": " + e.what());
        }
    }

    for (auto& [name, parts] : groups) {
        try {
            // Stable, so parts with the same index keep package order, as sceutils has it.
            std::stable_sort(parts.begin(), parts.end(),
                             [](const Part& a, const Part& b) { return a.index < b.index; });
            const fs::path image = dec_dir / (name + ".bin");
            std::ofstream joined(image, std::ios::binary | std::ios::trunc);
            if (!joined)
                throw std::runtime_error("cannot create " + image.string());
            for (const Part& part : parts)
                append_file(joined, part.segment);
            joined.close();
            report.log.push_back("  PUP_dec/" + name + ".bin <- " + std::to_string(parts.size()) + " part(s)");
        } catch (const std::exception& e) {
            report.failures.push_back("payload " + name + ".bin: " + e.what());
        }
    }

    // A partition shipped as one package is "<kind>-00"; give it the plain partition name.
    for (const char* kind : {"os0", "vs0", "sa0", "pd0"}) {
        const fs::path lone = dec_dir / (std::string(kind) + "-00.bin");
        std::error_code error;
        if (fs::exists(lone) && !fs::exists(dec_dir / (std::string(kind) + "-01.bin"))) {
            fs::rename(lone, dec_dir / (std::string(kind) + ".bin"), error);
            if (error)
                report.failures.push_back(std::string("payload ") + kind + ".bin: cannot rename: " + error.message());
        }
    }

    const fs::path slb2 = dec_dir / "boot_slb2-00.bin";
    if (fs::exists(slb2)) {
        try {
            const Bytes image = read_file(slb2);
            unpack_slb2_image(image, out, keys, report);
        } catch (const std::exception& e) {
            report.failures.push_back(std::string("boot_slb2: ") + e.what());
        }
    } else {
        report.failures.push_back("no boot_slb2 payload was produced, so there is no SLB2 to unpack");
    }
    return report;
}

PupImages unpack_pup_to_memory(const fs::path& pup_path, const KeyStore& keys) {
    PupImages out;
    const Bytes file = read_file(pup_path);
    const Pup pup = parse_pup(file);
    out.version = pup.firmware_version;

    struct Part {
        std::uint64_t index;
        Bytes payload;
    };
    std::map<std::string, std::vector<Part>> groups;
    for (const PupEntry& entry : pup.entries) {
        if (!ends_with(entry.name, ".pkg") || entry.name.rfind("unknown-0x", 0) == 0)
            continue;
        const ByteSpan data(file.data() + entry.offset, static_cast<std::size_t>(entry.size));
        const std::string base = entry.name.substr(0, entry.name.size() - 4);
        const std::string kind = base.substr(0, base.rfind('-'));
        try {
            const SpkgInfo info = spkg_info(data);
            const bool wanted = kind == "boot_slb2" || kind == "os0" || kind == "vs0" || kind == "sa0" || kind == "pd0";
            const bool addition = kind == "vs0_tarpatch" || kind == "vs0_chmod";
            if (addition) {
                // An archive says itself which model it is for; of a list, the PUP's entry does.
                constexpr std::uint64_t kListForPsTv = 0x231;
                if ((info.platform & 0xFFFF) == 2 || (kind == "vs0_chmod" && entry.type == kListForPsTv)) {
                    out.report.log.push_back(entry.name + ": for the PS TV, not used");
                    continue;
                }
            } else if (!wanted) {
                if (std::find(out.skipped.begin(), out.skipped.end(), kind) == out.skipped.end())
                    out.skipped.push_back(kind);
                if (kind == "devkit_cp")
                    out.cp_version = static_cast<std::uint32_t>(info.update_version);
                if (kind != "pervasive8" && kind != "motionC")
                    continue;
            }
            for (SceSegment& segment : sce_decrypt(data, keys)) {
                if (segment.index != 2)  // the payload
                    continue;
                if (wanted) {
                    groups[kind].push_back({info.total_parts > 1 ? info.part_index : 1, std::move(segment.data)});
                    out.package_versions[info.type] = static_cast<std::uint32_t>(info.update_version);
                } else if (kind == "vs0_tarpatch") {
                    out.vs0_tars.push_back(std::move(segment.data));
                } else if (kind == "vs0_chmod") {
                    out.vs0_lists.push_back(std::move(segment.data));
                } else if (kind == "motionC") {
                    out.motion_updates[info.target] = std::move(segment.data);
                } else {
                    out.syscon_updates.push_back(std::move(segment.data));
                }
            }
        } catch (const std::exception& e) {
            out.report.failures.push_back("package " + entry.name + ": " + e.what());
        }
    }
    for (auto& [name, parts] : groups) {
        std::stable_sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.index < b.index; });
        Bytes& image = out.images[name];
        for (Part& part : parts) {
            image.insert(image.end(), part.payload.begin(), part.payload.end());
            Bytes().swap(part.payload);
        }
        out.report.log.push_back(name + ": " + std::to_string(image.size()) + " bytes from " +
                                 std::to_string(parts.size()) + " package(s)");
    }
    return out;
}

}  // namespace vitaemu
