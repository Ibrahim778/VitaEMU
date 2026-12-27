#include "firmware/slb2.h"

#include <algorithm>

namespace vitaemu {

namespace {
constexpr std::uint32_t kSlb2Magic = 0x32424C53;  // "SLB2"
constexpr std::uint64_t kSectorSize = 0x200;
constexpr std::size_t kEntrySize = 0x30, kNameSize = 0x20;
constexpr std::size_t kMaxEntries = (kSectorSize - 0x20) / kEntrySize;
}  // namespace

std::vector<Slb2Entry> parse_slb2(ByteSpan image) {
    if (rd32(image, 0) != kSlb2Magic)
        throw FormatError("not an SLB2 image: wrong magic");
    const std::uint32_t count = rd32(image, 0x0C);
    if (count > kMaxEntries) {
        throw FormatError("SLB2 lists " + std::to_string(count) + " files; the header holds at most " +
                          std::to_string(kMaxEntries));
    }

    std::vector<Slb2Entry> entries;
    for (std::uint32_t i = 0; i < count; i++) {
        const std::uint64_t at = 0x20 + static_cast<std::uint64_t>(i) * kEntrySize;
        Slb2Entry entry;
        entry.offset = static_cast<std::uint64_t>(rd32(image, at)) * kSectorSize;
        entry.size = rd32(image, at + 4);
        const ByteSpan name = sub(image, at + 0x10, kNameSize);
        for (std::uint8_t c : name) {
            if (c == 0)
                break;
            entry.name.push_back(static_cast<char>(c));
        }
        if (entry.name.empty() || entry.name.find_first_of("/\\:") != std::string::npos || entry.name == ".." ||
            entry.name == ".")
            throw FormatError("SLB2 entry " + std::to_string(i) + " has an unusable file name");
        sub(image, entry.offset, entry.size);  // bounds check
        entries.push_back(std::move(entry));
    }
    return entries;
}

namespace {
Slb2Entry find_entry(ByteSpan image, std::string_view name) {
    for (const Slb2Entry& entry : parse_slb2(image)) {
        if (entry.name == name)
            return entry;
    }
    throw FormatError("SLB2 image has no file named " + std::string(name));
}
}  // namespace

Bytes slb2_read(ByteSpan image, std::string_view name) {
    const Slb2Entry entry = find_entry(image, name);
    const ByteSpan data = sub(image, entry.offset, entry.size);
    return Bytes(data.begin(), data.end());
}

void slb2_replace(Bytes& image, std::string_view name, ByteSpan data) {
    const Slb2Entry entry = find_entry(image, name);
    if (data.size() != entry.size) {
        throw FormatError("SLB2 file " + std::string(name) + " is " + std::to_string(entry.size) +
                          " bytes and cannot be replaced by " + std::to_string(data.size()) + " bytes");
    }
    std::ranges::copy(data, image.begin() + static_cast<std::ptrdiff_t>(entry.offset));
}

void slb2_rename(Bytes& image, std::string_view from, std::string_view to) {
    if (to.empty() || to.size() >= kNameSize)
        throw FormatError("\"" + std::string(to) + "\" cannot be an SLB2 file's name");
    const std::vector<Slb2Entry> entries = parse_slb2(image);
    for (std::size_t i = 0; i < entries.size(); i++) {
        if (entries[i].name != from)
            continue;
        const auto name = image.begin() + static_cast<std::ptrdiff_t>(0x20 + i * kEntrySize + 0x10);
        std::fill(std::ranges::copy(to, name).out, name + kNameSize, std::uint8_t{0});
        return;
    }
    throw FormatError("SLB2 image has no file named " + std::string(from));
}

ByteSpan slb2_contents(ByteSpan image) {
    const std::vector<Slb2Entry> entries = parse_slb2(image);
    if (entries.empty())
        throw FormatError("the SLB2 image has no files");
    const Slb2Entry& last = entries.back();
    return sub(image, 0, last.offset + (last.size + kSectorSize - 1) / kSectorSize * kSectorSize);
}

}  // namespace vitaemu
