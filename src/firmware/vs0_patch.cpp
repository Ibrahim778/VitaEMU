#include "firmware/vs0_patch.h"

#include <algorithm>
#include <charconv>
#include <string_view>

namespace vitaemu {

namespace {

constexpr std::size_t kBlock = 512;

// A relative path that stays below where it is put.
std::string checked_path(std::string_view path) {
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = std::min(path.find('/', at), path.size());
        const std::string_view part = path.substr(at, end - at);
        const bool plain =
            std::ranges::all_of(part, [](char c) { return c >= ' ' && c <= '~' && c != '\\' && c != ':'; });
        if (part.empty() || !plain || part.back() == '.' || part.back() == ' ')
            throw FormatError("\"" + std::string(path) + "\" is not a path that can be put on vs0");
        at = end + 1;
    }
    return std::string(path);
}

std::uint64_t octal(ByteSpan field) {
    std::size_t at = 0;
    while (at < field.size() && field[at] == ' ')
        at++;
    const std::size_t first = at;
    std::uint64_t value = 0;
    for (; at < field.size() && field[at] >= '0' && field[at] <= '7'; at++)
        value = value * 8 + (field[at] - '0');
    if (at == first || (at < field.size() && field[at] != ' ' && field[at] != 0))
        throw FormatError("a tar header has a number that is not octal");
    return value;
}

std::string_view text_of(ByteSpan field) {
    const std::string_view all(reinterpret_cast<const char*>(field.data()), field.size());
    return all.substr(0, all.find('\0'));
}

}  // namespace

std::vector<TarEntry> read_tar(ByteSpan archive) {
    std::vector<TarEntry> entries;
    for (std::uint64_t at = 0;;) {
        const ByteSpan header = sub(archive, at, kBlock);  // the end is a block of zeros
        if (std::ranges::all_of(header, [](std::uint8_t b) { return b == 0; }))
            return entries;
        std::uint32_t sum = 0;
        for (std::size_t i = 0; i < kBlock; i++)
            sum += i >= 148 && i < 156 ? ' ' : header[i];
        const std::string_view magic(reinterpret_cast<const char*>(header.data()) + 257, 8);
        const bool posix = magic.substr(0, 6) == std::string_view("ustar\0", 6);
        if (!posix && magic != std::string_view("ustar  \0", 8))
            throw FormatError("not a tar archive");
        if (octal(header.subspan(148, 8)) != sum)
            throw FormatError("a tar header's checksum is wrong");

        TarEntry entry;
        const char type = static_cast<char>(header[156]);
        if (type != '0' && type != 0 && type != '5')
            throw FormatError("a tar entry is neither a file nor a directory");
        entry.directory = type == '5';
        std::string name(text_of(header.first(100)));
        // Only POSIX keeps the start of a long name here; GNU has other things in its place.
        if (const std::string_view prefix = text_of(header.subspan(345, 155)); posix && !prefix.empty())
            name = std::string(prefix).append("/").append(name);
        if (entry.directory && !name.empty() && name.back() == '/')
            name.pop_back();
        entry.path = checked_path(name);
        const std::uint64_t size = octal(header.subspan(124, 12));
        if (entry.directory && size != 0)
            throw FormatError("a tar directory entry has contents");
        entry.data = sub(archive, at + kBlock, size);
        at += kBlock + (size + kBlock - 1) / kBlock * kBlock;
        entries.push_back(std::move(entry));
    }
}

Vs0List read_vs0_list(ByteSpan text) {
    Vs0List list;
    std::string_view rest(reinterpret_cast<const char*>(text.data()), text.size());
    constexpr std::string_view kFirst = "### serialNumber: 0x";
    const std::size_t first_end = std::min(rest.find('\n'), rest.size());
    std::string_view first = rest.substr(0, first_end);
    if (first.ends_with('\r'))
        first.remove_suffix(1);
    const std::string_view digits = first.substr(std::min(kFirst.size(), first.size()));
    const auto [end_of, error] = std::from_chars(digits.data(), digits.data() + digits.size(), list.when, 16);
    if (!first.starts_with(kFirst) || digits.empty() || digits.size() > 8 || error != std::errc() ||
        end_of != digits.data() + digits.size())
        throw FormatError("a list for vs0 does not begin with its serial number");
    rest.remove_prefix(std::min(first_end + 1, rest.size()));
    while (!rest.empty()) {
        const std::size_t end = std::min(rest.find('\n'), rest.size());
        std::string_view line = rest.substr(0, end);
        rest.remove_prefix(std::min(end + 1, rest.size()));
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty())
            continue;
        const auto bad = [&] { return FormatError("\"" + std::string(line) + "\" is not a line of a list for vs0"); };
        if (line.size() < 8 || line.front() != '/')
            throw bad();
        const std::string_view tail = line.substr(line.size() - 6);
        Vs0Entry entry;
        if (tail == ":755:K" || tail == ":755:F") {
            entry.mode = 0755;
        } else if (tail == ":750:K" || tail == ":750:F") {
            entry.mode = 0750;
        } else {
            throw bad();
        }
        entry.directory = tail.back() == 'K';
        std::string_view path = line.substr(1, line.size() - 7);
        if (path.empty() || entry.directory != (path.back() == '/'))
            throw bad();
        if (entry.directory)
            path.remove_suffix(1);
        entry.path = checked_path(path);
        list.entries.push_back(std::move(entry));
    }
    return list;
}

}  // namespace vitaemu
