#include "storage/exfat_volume.h"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <string>

namespace vitaemu {

namespace {

constexpr std::size_t kEntry = 32, kCharacters = 15;  // of a name in one entry
constexpr std::uint8_t kBitmap = 0x81, kFile = 0x85, kStream = 0xC0, kName = 0xC1;
constexpr std::uint32_t kEnd = 0xFFFFFFFF;
constexpr std::uint16_t kIsDirectory = 0x10, kArchive = 0x20;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

std::uint16_t rotate_and_add(std::uint16_t sum, std::uint8_t byte) {
    return static_cast<std::uint16_t>(std::rotr(sum, 1) + byte);
}

void check_name(std::string_view name) {
    const bool plain = std::ranges::all_of(name, [](char c) {
        return c >= ' ' && c <= '~' && std::string_view("\"*/:<>?\\|").find(c) == std::string_view::npos;
    });
    if (name.empty() || name.size() > 255 || name == "." || name == ".." || !plain)
        throw std::invalid_argument("\"" + std::string(name) + "\" cannot be a name on the memory card");
}

}  // namespace

std::uint32_t exfat_time(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second) {
    return (year - 1980) << 25 | month << 21 | day << 16 | hour << 11 | minute << 5 | second / 2;
}

ExFatVolume::ExFatVolume(BlockDevice& dev, std::uint32_t first) : dev_(dev), first_(first) {
    const Bytes boot = dev.read_bytes(first_ * kSectorSize, kSectorSize, "the exFAT volume");
    if (std::string_view(reinterpret_cast<const char*>(boot.data()) + 3, 8) != "EXFAT   " ||
        rd16(boot, 0x1FE) != 0xAA55 || boot[0x6C] != 9 || boot[0x6D] > 16)
        throw FormatError("there is no exFAT volume here");
    fat_ = rd32(boot, 0x50);
    heap_ = rd32(boot, 0x58);
    clusters_ = rd32(boot, 0x5C);
    root_ = rd32(boot, 0x60);
    per_cluster_ = 1u << boot[0x6D];
    const Bytes root = read_chain(root_, 0);
    for (std::size_t at = 0; at < root.size() && root[at] != 0; at += kEntry) {
        if (root[at] == kBitmap && !(root[at + 1] & 1))
            bitmap_ = read_chain(rd32(root, at + 0x14), 0, &bitmap_clusters_);
    }
    if (bitmap_.size() * 8 < clusters_)
        throw FormatError("the exFAT volume does not say which clusters are in use");
}

std::uint32_t ExFatVolume::next(std::uint32_t cluster) const {
    return rd32(dev_.read_bytes((first_ + fat_) * kSectorSize + std::uint64_t{cluster} * 4, 4), 0);
}

Bytes ExFatVolume::read_chain(std::uint32_t cluster, std::uint32_t in_a_row, std::vector<std::uint32_t>* which) const {
    Bytes data;
    for (std::uint32_t n = 0; cluster != kEnd && (!in_a_row || n < in_a_row); n++) {
        if (cluster < 2 || cluster - 2 >= clusters_ || n > clusters_)
            throw FormatError("the exFAT volume is damaged: a chain leads to cluster " + std::to_string(cluster));
        const Bytes part = dev_.read_bytes(sector_of(cluster) * kSectorSize, std::uint64_t{per_cluster_} * kSectorSize);
        data.insert(data.end(), part.begin(), part.end());
        if (which)
            which->push_back(cluster);
        cluster = in_a_row ? cluster + 1 : next(cluster);
    }
    return data;
}

std::ptrdiff_t ExFatVolume::find(ByteSpan directory, std::string_view name) {
    for (std::size_t at = 0; at < directory.size() && directory[at] != 0; at += kEntry) {
        if (directory[at] != kFile || at + (directory[at + 1] + 1u) * kEntry > directory.size() ||
            directory[at + kEntry + 3] != name.size())
            continue;
        const std::size_t names = (name.size() + kCharacters - 1) / kCharacters;
        bool same = directory[at + 1] > names;
        for (std::size_t i = 0; same && i < name.size(); i++) {
            const std::uint16_t c = rd16(directory, at + (2 + i / kCharacters) * kEntry + 2 + i % kCharacters * 2);
            same = c < 128 && upper(static_cast<char>(c)) == upper(name[i]);
        }
        if (same)
            return static_cast<std::ptrdiff_t>(at);
    }
    return -1;
}

std::uint64_t ExFatVolume::free_bytes() const {
    std::uint64_t free = 0;
    for (std::uint32_t c = 0; c < clusters_; c++)
        free += !(bitmap_[c / 8] >> (c % 8) & 1);
    return free * per_cluster_ * kSectorSize;
}

std::vector<std::uint32_t> ExFatVolume::pick_clusters(std::uint64_t bytes) const {
    const std::uint64_t each = std::uint64_t{per_cluster_} * kSectorSize;
    const std::uint64_t wanted = (bytes + each - 1) / each;
    std::vector<std::uint32_t> found;
    for (std::uint32_t c = 0; c < clusters_ && found.size() < wanted; c++) {
        if (!(bitmap_[c / 8] >> (c % 8) & 1))
            found.push_back(c + 2);
    }
    if (found.size() < wanted)
        throw std::runtime_error("the memory card has no room for " + std::to_string(bytes) + " bytes");
    return found;
}

void ExFatVolume::take(const std::vector<std::uint32_t>& clusters) {
    // The table of chains, a sector at a time.
    std::uint64_t sector = 0;
    Bytes table;
    const auto flush = [&] {
        if (!table.empty())
            dev_.write_bytes(sector, table);
    };
    for (std::size_t i = 0; i < clusters.size(); i++) {
        const std::uint64_t of = first_ + fat_ + clusters[i] / (kSectorSize / 4);
        if (table.empty() || of != sector) {
            flush();
            sector = of;
            table = dev_.read_bytes(sector * kSectorSize, kSectorSize);
        }
        wr32(table, clusters[i] % (kSectorSize / 4) * 4, i + 1 < clusters.size() ? clusters[i + 1] : kEnd);
        bitmap_[(clusters[i] - 2) / 8] |= static_cast<std::uint8_t>(1u << ((clusters[i] - 2) % 8));
    }
    flush();
    const std::size_t each = std::size_t{per_cluster_} * kSectorSize;
    for (std::size_t i = 0; i < bitmap_clusters_.size(); i++)
        dev_.write_bytes(sector_of(bitmap_clusters_[i]), ByteSpan(bitmap_).subspan(i * each, each));
}

void ExFatVolume::add(const Directory& to, std::string_view name, bool directory, ByteSpan data, std::uint32_t when) {
    std::vector<std::uint32_t> where;
    Bytes entries = read_chain(to.cluster, to.clusters, &where);
    const std::size_t names = (name.size() + kCharacters - 1) / kCharacters;
    const std::size_t wanted = 2 + names;
    std::size_t at = 0;
    std::size_t run = 0;
    for (; at < entries.size() && run < wanted; at += kEntry)
        run = entries[at] & 0x80 ? 0 : run + 1;
    if (run < wanted)
        throw std::runtime_error("no more names fit into that directory of the memory card");
    at -= run * kEntry;

    const std::vector<std::uint32_t> clusters = pick_clusters(data.size());
    const std::size_t each = std::size_t{per_cluster_} * kSectorSize;
    for (std::size_t i = 0; i < clusters.size(); i++) {
        Bytes part(each);
        const ByteSpan from = data.subspan(i * each, std::min(each, data.size() - i * each));
        std::ranges::copy(from, part.begin());
        dev_.write_bytes(sector_of(clusters[i]), part);
    }
    take(clusters);

    Bytes set(wanted * kEntry);
    set[0] = kFile;
    set[1] = static_cast<std::uint8_t>(wanted - 1);
    wr16(set, 4, directory ? kIsDirectory : kArchive);
    for (const std::size_t time : {0x08, 0x0C, 0x10})
        wr32(set, time, when);
    set[kEntry] = kStream;
    set[kEntry + 1] = 1;  // it may have clusters, and they are in the table of chains
    set[kEntry + 3] = static_cast<std::uint8_t>(name.size());
    std::uint16_t hash = 0;
    for (std::size_t i = 0; i < name.size(); i++) {
        hash = rotate_and_add(rotate_and_add(hash, static_cast<std::uint8_t>(upper(name[i]))), 0);
        wr16(set, (2 + i / kCharacters) * kEntry + 2 + i % kCharacters * 2, static_cast<std::uint8_t>(name[i]));
    }
    wr16(set, kEntry + 4, hash);
    wr64(set, kEntry + 8, data.size());
    wr32(set, kEntry + 0x14, clusters.empty() ? 0 : clusters[0]);
    wr64(set, kEntry + 0x18, data.size());
    for (std::size_t i = 0; i < names; i++)
        set[(2 + i) * kEntry] = kName;
    std::uint16_t sum = 0;
    for (std::size_t i = 0; i < set.size(); i++) {
        if (i != 2 && i != 3)
            sum = rotate_and_add(sum, set[i]);
    }
    wr16(set, 2, sum);
    std::ranges::copy(set, entries.begin() + static_cast<std::ptrdiff_t>(at));
    for (std::size_t i = at / each; i <= (at + set.size() - 1) / each; i++)
        dev_.write_bytes(sector_of(where[i]), ByteSpan(entries).subspan(i * each, each));
}

void ExFatVolume::add_file(std::string_view path, ByteSpan data, std::uint32_t when) {
    std::vector<std::string_view> names;
    for (std::string_view rest = path;;) {
        const std::size_t slash = rest.find('/');
        names.push_back(rest.substr(0, slash));
        check_name(names.back());
        if (slash == std::string_view::npos)
            break;
        rest.remove_prefix(slash + 1);
    }
    pick_clusters(data.size());  // before a directory is made for nothing
    Directory in{root_, 0};
    for (std::size_t i = 0; i < names.size(); i++) {
        const bool last = i + 1 == names.size();
        Bytes entries = read_chain(in.cluster, in.clusters);
        std::ptrdiff_t at = find(entries, names[i]);
        if (at >= 0 && (last || !(rd16(entries, static_cast<std::size_t>(at) + 4) & kIsDirectory))) {
            throw std::runtime_error(
                "the memory card already has a " +
                std::string(path.substr(0, static_cast<std::size_t>(names[i].data() - path.data()) + names[i].size())));
        }
        if (last) {
            add(in, names[i], false, data, when);
            return;
        }
        if (at < 0) {
            add(in, names[i], true, Bytes(std::size_t{per_cluster_} * kSectorSize), when);
            entries = read_chain(in.cluster, in.clusters);
            at = find(entries, names[i]);
        }
        const std::size_t stream = static_cast<std::size_t>(at) + kEntry;
        const std::uint64_t each = std::uint64_t{per_cluster_} * kSectorSize;
        in = {
            rd32(entries, stream + 0x14),
            entries[stream + 1] & 2 ? static_cast<std::uint32_t>((rd64(entries, stream + 0x18) + each - 1) / each) : 0};
    }
}

}  // namespace vitaemu
