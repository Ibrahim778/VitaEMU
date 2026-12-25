#include "storage/fat16_volume.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace vitaemu {

namespace {

constexpr std::size_t kEntry = 32, kPerSector = kSectorSize / kEntry;
constexpr std::size_t kCharacters = 13;  // of a long name in one entry
constexpr std::size_t kAt[kCharacters] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
constexpr std::uint8_t kHidden = 0x02, kSystem = 0x04, kLabel = 0x08, kIsDirectory = 0x10, kArchive = 0x20, kLongName = 0x0F;
constexpr std::uint8_t kDeleted = 0xE5, kLast = 0x40;
constexpr std::uint16_t kEnd = 0xFFFF;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

bool same_name(std::u16string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char16_t x, char y) {
        return x < 0x80 && upper(static_cast<char>(x)) == upper(y);
    });
}

std::uint8_t mode_bits(unsigned mode) {
    if (mode != 0750 && mode != 0755)
        throw std::invalid_argument("vs0 keeps only the modes 750 and 755");
    return mode == 0750 ? kSystem | kHidden : kSystem;
}

std::vector<std::string> split(std::string_view path) {
    std::vector<std::string> parts;
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = std::min(path.find('/', at), path.size());
        const std::string_view name = path.substr(at, end - at);
        const bool plain = std::all_of(name.begin(), name.end(), [](char c) {
            return c >= ' ' && c <= '~' && std::string_view("\"*:<>?\\|").find(c) == std::string_view::npos;
        });
        // A name ending in a dot or a space is not kept as it is.
        if (name.empty() || name.size() > 255 || !plain || name.back() == '.' || name.back() == ' ')
            throw std::invalid_argument("\"" + std::string(path) + "\" cannot be a path on vs0");
        parts.emplace_back(name);
        at = end + 1;
    }
    return parts;
}

// What a short name may be made of, apart from the dot.
bool short_character(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("$%'-_@~`!(){}^#&").find(c) != std::string_view::npos;
}

bool all_short(std::string_view part) { return std::all_of(part.begin(), part.end(), short_character); }

// The 11 bytes of an entry for "NAME.EXT"; empty when the name does not have that form.
std::string as_short(std::string_view name) {
    const std::size_t dot = name.find('.');
    const std::string_view base = name.substr(0, dot);
    const std::string_view ext = dot == std::string_view::npos ? std::string_view() : name.substr(dot + 1);
    if (base.empty() || base.size() > 8 || ext.size() > 3 || !all_short(base) || !all_short(ext))
        return {};
    std::string raw(11, ' ');
    raw.replace(0, base.size(), base);
    raw.replace(8, ext.size(), ext);
    return raw;
}

// A short name for a long one that none in the directory has yet.
std::string alias(std::string_view name, const std::set<std::string>& taken) {
    std::string up;
    for (const char c : name)
        up += upper(c);
    if (const std::string raw = as_short(up); !raw.empty() && !taken.count(raw))
        return raw;  // nothing but the case differs
    const std::size_t dot = up.find_last_of('.');
    const auto clean = [](std::string_view part, std::size_t most) {
        std::string out;
        for (const char c : part)
            if (c != ' ' && c != '.' && out.size() < most)
                out += short_character(c) ? c : '_';
        return out;
    };
    const bool has_ext = dot != std::string::npos && dot != 0;
    const std::string base = clean(std::string_view(up).substr(0, has_ext ? dot : up.size()), 8);
    const std::string ext = has_ext ? clean(std::string_view(up).substr(dot + 1), 3) : "";
    for (unsigned n = 1; n < 1000000; n++) {
        const std::string tail = "~" + std::to_string(n);
        std::string raw(11, ' ');
        const std::string front = base.substr(0, 8 - tail.size()) + tail;
        raw.replace(0, front.size(), front);
        raw.replace(8, ext.size(), ext);
        if (!taken.count(raw))
            return raw;
    }
    throw std::runtime_error("no short name is left for " + std::string(name));
}

std::uint8_t checksum(std::string_view raw) {
    std::uint8_t sum = 0;
    for (const char c : raw)
        sum = static_cast<std::uint8_t>((sum >> 1) + (sum << 7) + static_cast<std::uint8_t>(c));
    return sum;
}

bool long_name_needed(std::string_view name) { return as_short(name).empty(); }

std::size_t slots_for(std::string_view name) {
    return long_name_needed(name) ? (name.size() + kCharacters - 1) / kCharacters + 1 : 1;
}

void set_stamp(Bytes& entries, std::size_t at, std::uint32_t when) {
    wr16(entries, at + 22, static_cast<std::uint16_t>(when));
    wr16(entries, at + 24, static_cast<std::uint16_t>(when >> 16));
}

Bytes short_entry(std::string_view raw, std::uint8_t attributes, std::uint32_t cluster, std::uint32_t size, std::uint32_t when) {
    Bytes e(kEntry);
    std::copy(raw.begin(), raw.end(), e.begin());
    e[11] = attributes;
    wr16(e, 14, static_cast<std::uint16_t>(when));  // made and last written at the same time
    wr16(e, 16, static_cast<std::uint16_t>(when >> 16));
    set_stamp(e, 0, when);
    wr16(e, 26, static_cast<std::uint16_t>(cluster));
    wr32(e, 28, size);
    return e;
}

// The entries for a new name: the long name's, last part first, and then the short one.
Bytes entries_for(std::string_view name, const std::set<std::string>& taken, std::uint8_t attributes, std::uint32_t cluster,
                  std::uint32_t size, std::uint32_t when) {
    const bool with_long = long_name_needed(name);
    const std::string raw = with_long ? alias(name, taken) : as_short(name);
    Bytes out;
    for (std::size_t n = slots_for(name) - 1; n > 0; n--) {
        Bytes e(kEntry);
        e[0] = static_cast<std::uint8_t>(n | (out.empty() ? kLast : 0));
        e[11] = kLongName;
        e[13] = checksum(raw);
        const std::size_t first = (n - 1) * kCharacters;
        for (std::size_t i = 0; i < kCharacters; i++) {
            const std::size_t c = first + i;  // after the name a zero, then ones
            wr16(e, kAt[i], c < name.size() ? static_cast<std::uint8_t>(name[c]) : c == name.size() ? 0 : 0xFFFF);
        }
        out.insert(out.end(), e.begin(), e.end());
    }
    const Bytes last = short_entry(raw, attributes, cluster, size, when);
    out.insert(out.end(), last.begin(), last.end());
    return out;
}

std::set<std::string> short_names(const Bytes& entries) {
    std::set<std::string> names;
    for (std::size_t at = 0; at < entries.size() && entries[at] != 0; at += kEntry)
        if (entries[at] != kDeleted && entries[at + 11] != kLongName)
            names.emplace(entries.begin() + at, entries.begin() + at + 11);
    return names;
}

}  // namespace

std::uint32_t fat_time(std::int64_t seconds) {
    using namespace std::chrono;
    // What FAT can say: 1980 to 2107.
    constexpr std::int64_t kFirst = 315532800, kLast107 = 4354819198;
    const sys_seconds at{std::chrono::seconds(std::clamp(seconds, kFirst, kLast107))};
    const sys_days day = floor<days>(at);
    const year_month_day date(day);
    const hh_mm_ss time(at - day);
    return static_cast<std::uint32_t>(static_cast<int>(date.year()) - 1980) << 25 | static_cast<unsigned>(date.month()) << 21 |
           static_cast<unsigned>(date.day()) << 16 | static_cast<std::uint32_t>(time.hours().count()) << 11 |
           static_cast<std::uint32_t>(time.minutes().count()) << 5 | static_cast<std::uint32_t>(time.seconds().count() / 2);
}

Fat16Volume::Fat16Volume(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors) : dev_(dev), first_(first) {
    const Bytes boot = dev.read_bytes(std::uint64_t{first} * kSectorSize, kSectorSize, "the FAT16 volume");
    per_cluster_ = boot[0x0D];
    fat_at_ = rd16(boot, 0x0E);
    fats_ = boot[0x10];
    const std::uint32_t roots = rd16(boot, 0x11);
    fat_sectors_ = rd16(boot, 0x16);
    const std::uint32_t total = rd16(boot, 0x13) != 0 ? rd16(boot, 0x13) : rd32(boot, 0x20);
    root_ = fat_at_ + fats_ * fat_sectors_;
    root_sectors_ = roots / kPerSector;
    data_ = root_ + root_sectors_;
    if (rd16(boot, 0x1FE) != 0xAA55 || rd16(boot, 0x0B) != kSectorSize || per_cluster_ == 0 || (per_cluster_ & (per_cluster_ - 1)) != 0 ||
        fat_at_ == 0 || fats_ < 1 || fats_ > 2 || roots == 0 || roots % kPerSector != 0 || fat_sectors_ == 0 || total <= data_)
        throw FormatError("there is no FAT16 volume here");
    clusters_ = (total - data_) / per_cluster_;
    if (clusters_ < 4085 || clusters_ > 65524 || fat_sectors_ * (kSectorSize / 2) < clusters_ + 2)
        throw FormatError("there is no FAT16 volume here");
    if (total > sectors || std::uint64_t{first} + total > dev.sector_count())
        throw FormatError("the FAT16 volume says it is larger than its partition");
    fat_ = dev.read_bytes(std::uint64_t{first_ + fat_at_} * kSectorSize, std::uint64_t{fat_sectors_} * kSectorSize, "the FAT");
}

std::uint64_t Fat16Volume::free_bytes() const {
    std::uint64_t free = 0;
    for (std::uint32_t c = 2; c < clusters_ + 2; c++)
        free += next(c) == 0;
    return free * per_cluster_ * kSectorSize;
}

std::vector<std::uint32_t> Fat16Volume::chain(std::uint32_t cluster) const {
    std::vector<std::uint32_t> out;
    for (std::uint32_t c = cluster; c != 0 && c < 0xFFF8; c = next(c)) {
        if (c < 2 || c >= clusters_ + 2 || out.size() >= clusters_)
            throw FormatError("a chain of clusters on the FAT16 volume is broken");
        out.push_back(c);
        if (next(c) == 0)
            throw FormatError("a chain of clusters on the FAT16 volume is broken");
    }
    return out;
}

std::vector<std::uint32_t> Fat16Volume::pick(std::size_t count) const {
    std::vector<std::uint32_t> out;
    for (std::uint32_t c = 2; c < clusters_ + 2 && out.size() < count; c++)
        if (next(c) == 0)
            out.push_back(c);
    if (out.size() < count)
        throw std::runtime_error("vs0 has no room left");
    return out;
}

void Fat16Volume::set_next(std::uint32_t cluster, std::uint32_t value) {
    wr16(fat_, cluster * 2, static_cast<std::uint16_t>(value));
    changed_.insert(cluster * 2 / kSectorSize);
}

void Fat16Volume::take(const std::vector<std::uint32_t>& clusters) {
    for (std::size_t i = 0; i < clusters.size(); i++)
        set_next(clusters[i], i + 1 < clusters.size() ? clusters[i + 1] : kEnd);
}

void Fat16Volume::flush_fat() {
    for (const std::uint32_t sector : changed_)
        for (std::uint32_t copy = 0; copy < fats_; copy++)
            put(fat_at_ + copy * fat_sectors_ + sector, ByteSpan(fat_).subspan(sector * kSectorSize, kSectorSize));
    changed_.clear();
}

// Whole sectors, written only where they differ.
void Fat16Volume::put(std::uint32_t sector, ByteSpan data) {
    const std::uint64_t at = std::uint64_t{first_} + sector;
    const Bytes now = dev_.read_bytes(at * kSectorSize, data.size());
    if (!std::equal(data.begin(), data.end(), now.begin()))
        dev_.write(at, static_cast<std::uint32_t>(data.size() / kSectorSize), data);
}

void Fat16Volume::put_data(const std::vector<std::uint32_t>& clusters, ByteSpan data) {
    const std::size_t size = per_cluster_ * kSectorSize;
    Bytes buffer(size);
    for (std::size_t i = 0; i < clusters.size(); i++) {
        const std::size_t at = std::min(i * size, data.size()), n = std::min(size, data.size() - at);
        std::fill(std::copy_n(data.begin() + at, n, buffer.begin()), buffer.end(), std::uint8_t{0});
        put(sector_of(clusters[i]), buffer);
    }
}

void Fat16Volume::put_entries(const Directory& dir, std::size_t at, std::size_t size) {
    for (std::size_t s = at / kSectorSize; s <= (at + size - 1) / kSectorSize; s++)
        put(dir.sectors[s], ByteSpan(dir.entries).subspan(s * kSectorSize, kSectorSize));
}

std::optional<Bytes> Fat16Volume::read_file(std::string_view path) const {
    const std::vector<std::string> parts = split(path);
    if (parts.empty())
        return std::nullopt;
    Directory dir = open(0);
    Found found{};
    for (std::size_t depth = 0; depth < parts.size(); depth++) {
        if (!find(dir, parts[depth], found))
            return std::nullopt;
        const bool is_directory = (found.attributes & kIsDirectory) != 0;
        if (depth + 1 < parts.size()) {
            if (!is_directory)
                return std::nullopt;  // a file stands where a directory was named
            dir = open(found.cluster);
            continue;
        }
        if (is_directory)
            return std::nullopt;  // a directory is not a file
        Bytes out;
        for (const std::uint32_t c : chain(found.cluster)) {
            const Bytes cluster = dev_.read_bytes(std::uint64_t{first_ + sector_of(c)} * kSectorSize,
                                                  std::uint64_t{per_cluster_} * kSectorSize);
            out.insert(out.end(), cluster.begin(), cluster.end());
            if (out.size() >= found.size)
                break;
        }
        out.resize(found.size);
        return out;
    }
    return std::nullopt;
}

Fat16Volume::Directory Fat16Volume::open(std::uint32_t cluster) const {
    Directory dir;
    dir.cluster = cluster;
    if (cluster == 0) {
        for (std::uint32_t i = 0; i < root_sectors_; i++)
            dir.sectors.push_back(root_ + i);
    } else {
        for (const std::uint32_t c : chain(cluster))
            for (std::uint32_t i = 0; i < per_cluster_; i++)
                dir.sectors.push_back(sector_of(c) + i);
    }
    for (const std::uint32_t sector : dir.sectors) {
        const Bytes data = dev_.read_bytes(std::uint64_t{first_ + sector} * kSectorSize, kSectorSize);
        dir.entries.insert(dir.entries.end(), data.begin(), data.end());
    }
    return dir;
}

bool Fat16Volume::find(const Directory& dir, std::string_view name, Found& found) const {
    std::u16string long_name;
    std::uint8_t sum = 0;
    for (std::size_t at = 0; at < dir.entries.size() && dir.entries[at] != 0; at += kEntry) {
        const ByteSpan e = ByteSpan(dir.entries).subspan(at, kEntry);
        if (e[0] == kDeleted) {
            long_name.clear();
        } else if (e[11] == kLongName) {
            if (e[0] & kLast)
                long_name.clear();
            std::u16string piece;
            for (const std::size_t i : kAt) {
                if (rd16(e, i) == 0)
                    break;
                piece += static_cast<char16_t>(rd16(e, i));
            }
            long_name.insert(0, piece);
            sum = e[13];
        } else {
            const std::string_view raw(reinterpret_cast<const char*>(e.data()), 11);
            std::u16string short_name;
            for (std::size_t i = 0; i < 11; i++) {
                if (i == 8 && raw[8] != ' ')
                    short_name += u'.';
                if (raw[i] != ' ')
                    short_name += static_cast<std::uint8_t>(raw[i]);
            }
            const bool matches = same_name(short_name, name) || (checksum(raw) == sum && same_name(long_name, name));
            long_name.clear();
            if (matches && !(e[11] & kLabel) && raw[0] != '.') {
                found = {at, e[11], rd16(e, 26), rd32(e, 28)};
                return true;
            }
        }
    }
    return false;
}

// The first of `count` free entries in a row; past the end when the directory would have to grow.
std::size_t Fat16Volume::room_for(const Directory& dir, std::size_t count) {
    std::size_t first = 0, run = 0;
    bool ended = false;
    for (std::size_t n = 0; n < dir.entries.size() / kEntry && run < count; n++) {
        ended = ended || dir.entries[n * kEntry] == 0;
        if (!ended && dir.entries[n * kEntry] != kDeleted)
            run = 0;
        else if (run++ == 0)
            first = n;
    }
    return run ? first : dir.entries.size() / kEntry;
}

void Fat16Volume::write_file(std::string_view path, ByteSpan data, unsigned mode, std::uint32_t when) {
    add(path, false, data, mode, when);
}

void Fat16Volume::make_directory(std::string_view path, unsigned mode, std::uint32_t when) { add(path, true, {}, mode, when); }

void Fat16Volume::add(std::string_view path, bool directory, ByteSpan data, unsigned mode, std::uint32_t when) {
    const std::vector<std::string> parts = split(path);
    const std::uint8_t bits = mode_bits(mode);
    const std::size_t cluster_bytes = per_cluster_ * kSectorSize, per_cluster = per_cluster_ * kPerSector;
    if (data.size() > std::uint64_t{clusters_} * cluster_bytes)
        throw std::runtime_error("vs0 has no room left");
    const std::size_t data_clusters = (data.size() + cluster_bytes - 1) / cluster_bytes;
    const auto in_the_way = [&] { return std::runtime_error("\"" + std::string(path) + "\": a file and a directory are in each other's way"); };

    Directory parent = open(0);
    std::size_t depth = 0;
    Found found{};
    for (; depth < parts.size() && find(parent, parts[depth], found); depth++) {
        if (depth + 1 == parts.size())
            break;
        if (!(found.attributes & kIsDirectory))
            throw in_the_way();
        parent = open(found.cluster);
    }

    if (depth + 1 == parts.size() && find(parent, parts[depth], found)) {  // it is there
        if (directory != ((found.attributes & kIsDirectory) != 0))
            throw in_the_way();
        const std::size_t at = found.at;
        parent.entries[at + 11] = static_cast<std::uint8_t>((found.attributes & ~(kHidden | kSystem)) | bits);
        if (directory) {
            put_entries(parent, at, kEntry);
            return;
        }
        const std::vector<std::uint32_t> old = chain(found.cluster);
        bool same = found.size == data.size() && old.size() == data_clusters;
        for (std::size_t i = 0; same && i < old.size(); i++) {
            const std::size_t n = std::min(cluster_bytes, data.size() - i * cluster_bytes);
            const Bytes now = dev_.read_bytes(std::uint64_t{first_ + sector_of(old[i])} * kSectorSize, n);
            same = std::equal(now.begin(), now.end(), data.begin() + i * cluster_bytes);
        }
        set_stamp(parent.entries, at, when);
        if (same) {
            put_entries(parent, at, kEntry);
            return;
        }
        // The new contents beside the old, which are given up once the entry names the new.
        const std::vector<std::uint32_t> fresh = pick(data_clusters);
        put_data(fresh, data);
        take(fresh);
        flush_fat();
        wr16(parent.entries, at + 26, static_cast<std::uint16_t>(fresh.empty() ? 0 : fresh[0]));
        wr32(parent.entries, at + 28, static_cast<std::uint32_t>(data.size()));
        put_entries(parent, at, kEntry);
        for (const std::uint32_t c : old)
            set_next(c, 0);
        flush_fat();
        return;
    }

    // Everything that will be needed is found before anything is written.
    const std::size_t new_directories = parts.size() - depth - (directory ? 0 : 1);
    std::vector<std::size_t> sizes;  // of each new directory, in clusters
    for (std::size_t i = 0; i < new_directories; i++) {
        const std::size_t below = depth + i + 1;
        const std::size_t slots = 2 + (below < parts.size() ? slots_for(parts[below]) : 0);
        sizes.push_back((slots + per_cluster - 1) / per_cluster);
    }
    const std::size_t slots = slots_for(parts[depth]);
    const std::size_t at = room_for(parent, slots), have = parent.entries.size() / kEntry;
    const std::size_t growth = at + slots > have ? (at + slots - have + per_cluster - 1) / per_cluster : 0;
    if (growth && parent.cluster == 0)
        throw std::runtime_error("the root directory of vs0 is full");
    std::size_t needed = growth + (directory ? 0 : data_clusters);
    for (const std::size_t n : sizes)
        needed += n;
    const std::vector<std::uint32_t> free = pick(needed);

    std::size_t used = 0;
    const auto some = [&](std::size_t n) {
        const std::vector<std::uint32_t> out(free.begin() + used, free.begin() + used + n);
        used += n;
        return out;
    };
    const std::vector<std::uint32_t> more = some(growth);
    std::vector<std::vector<std::uint32_t>> made;
    for (const std::size_t n : sizes)
        made.push_back(some(n));

    // What the deepest new name points at first, then the directories from the inside out.
    std::uint32_t child = 0, size = 0;
    if (!directory) {
        const std::vector<std::uint32_t> clusters = some(data_clusters);
        put_data(clusters, data);
        take(clusters);
        child = clusters.empty() ? 0 : clusters[0];
        size = static_cast<std::uint32_t>(data.size());
    }
    for (std::size_t i = new_directories; i-- > 0;) {
        const std::size_t below = depth + i + 1;
        const std::uint32_t self = made[i][0], above = i ? made[i - 1][0] : parent.cluster;
        Bytes inside = short_entry(".          ", kIsDirectory, self, 0, when);
        const Bytes up = short_entry("..         ", kIsDirectory, above, 0, when);
        inside.insert(inside.end(), up.begin(), up.end());
        if (below < parts.size()) {
            const bool is_directory = i + 1 < new_directories;
            const Bytes entry = entries_for(parts[below], {}, static_cast<std::uint8_t>((is_directory ? kIsDirectory : kArchive) | bits),
                                            child, is_directory ? 0 : size, when);
            inside.insert(inside.end(), entry.begin(), entry.end());
        }
        put_data(made[i], inside);
        take(made[i]);
        child = self;
    }
    const bool is_directory = directory || new_directories > 0;
    const Bytes entry = entries_for(parts[depth], short_names(parent.entries),
                                    static_cast<std::uint8_t>((is_directory ? kIsDirectory : kArchive) | bits), child,
                                    is_directory ? 0 : size, when);
    put_data(more, {});
    take(more);
    flush_fat();
    if (growth) {
        // Linked in only now that the new clusters are marked as ends of their own.
        set_next(chain(parent.cluster).back(), more[0]);
        flush_fat();
        for (const std::uint32_t c : more)
            for (std::uint32_t i = 0; i < per_cluster_; i++)
                parent.sectors.push_back(sector_of(c) + i);
        parent.entries.resize(parent.sectors.size() * kSectorSize);
    }
    // Whatever follows the end of a directory must stay empty.
    const std::size_t from = at * kEntry, to = from + entry.size();
    bool past_end = false;
    for (std::size_t i = 0; i < to; i += kEntry)
        past_end = past_end || parent.entries[i] == 0;
    if (past_end)
        std::fill(parent.entries.begin() + to, parent.entries.begin() + (to + kSectorSize - 1) / kSectorSize * kSectorSize,
                  std::uint8_t{0});
    std::copy(entry.begin(), entry.end(), parent.entries.begin() + from);
    put_entries(parent, from, entry.size());
}

bool Fat16Volume::set_mode(std::string_view path, bool directory, unsigned mode) {
    const std::vector<std::string> parts = split(path);
    const std::uint8_t bits = mode_bits(mode);
    Directory parent = open(0);
    Found found{};
    for (std::size_t i = 0; i < parts.size(); i++) {
        if (!find(parent, parts[i], found))
            return false;
        if (i + 1 == parts.size())
            break;
        if (!(found.attributes & kIsDirectory))
            return false;
        parent = open(found.cluster);
    }
    if (directory != ((found.attributes & kIsDirectory) != 0))
        return false;
    parent.entries[found.at + 11] = static_cast<std::uint8_t>((found.attributes & ~(kHidden | kSystem)) | bits);
    put_entries(parent, found.at, kEntry);
    return true;
}

}  // namespace vitaemu
