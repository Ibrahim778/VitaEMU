// A FAT16 volume that has been in use, as vs0: files put on it from outside, the way the
// updater does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "storage/block_device.h"

namespace vitaemu {

// Modes are 0750 or 0755. The volume keeps them as attribute bits: system for 755, system and
// hidden for 750. Names are of printable ASCII and are found whatever their case. Nothing is
// written that is already there, so doing the same twice changes nothing.
class Fat16Volume {
public:
    // The volume that begins at sector `first`, in a partition of `sectors`. Throws FormatError
    // when there is none or it says it is larger than that.
    Fat16Volume(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors = 0xFFFFFFFF);

    // Writes a file, "app/x/eboot.bin", and the directories it needs, or gives the file that is
    // there these contents. `when` is its date (high half) and time as FAT keeps them. Throws
    // std::invalid_argument for a name that cannot be, std::runtime_error when there is no
    // room or a file and a directory are in each other's way; nothing is then written. The data
    // goes first and the directory entry after it, so that a write cut short harms nothing.
    void write_file(std::string_view path, ByteSpan data, unsigned mode, std::uint32_t when);
    // As write_file, for a directory. One that is there keeps its date.
    void make_directory(std::string_view path, unsigned mode, std::uint32_t when);
    // False when there is no file (or, with `directory`, directory) at that path.
    bool set_mode(std::string_view path, bool directory, unsigned mode);
    // The bytes of the file at that path, or nothing when there is no file there (a directory
    // is not a file). Names are matched whatever their case, as find does.
    std::optional<Bytes> read_file(std::string_view path) const;

    std::uint64_t free_bytes() const;

private:
    struct Directory {
        std::uint32_t cluster = 0;  // 0: the root
        std::vector<std::uint32_t> sectors;
        Bytes entries;
    };
    struct Found {
        std::size_t at;  // of the short entry, in the directory's bytes
        std::uint8_t attributes;
        std::uint32_t cluster, size;
    };

    void add(std::string_view path, bool directory, ByteSpan data, unsigned mode, std::uint32_t when);
    Directory open(std::uint32_t cluster) const;
    bool find(const Directory& dir, std::string_view name, Found& found) const;
    std::vector<std::uint32_t> chain(std::uint32_t cluster) const;
    std::vector<std::uint32_t> pick(std::size_t count) const;
    std::uint32_t sector_of(std::uint32_t cluster) const { return data_ + (cluster - 2) * per_cluster_; }
    std::uint16_t next(std::uint32_t cluster) const { return rd16(fat_, cluster * 2); }
    void set_next(std::uint32_t cluster, std::uint32_t value);
    void take(const std::vector<std::uint32_t>& clusters);
    void flush_fat();
    void put(std::uint32_t sector, ByteSpan data);
    void put_data(const std::vector<std::uint32_t>& clusters, ByteSpan data);
    void put_entries(const Directory& dir, std::size_t at, std::size_t size);
    static std::size_t room_for(const Directory& dir, std::size_t count);

    BlockDevice& dev_;
    std::uint32_t first_;
    std::uint32_t per_cluster_ = 0, fat_at_ = 0, fat_sectors_ = 0, fats_ = 0;
    std::uint32_t root_ = 0, root_sectors_ = 0, data_ = 0, clusters_ = 0;  // sectors from first_
    Bytes fat_;
    std::set<std::uint32_t> changed_;  // sectors of the table
};

// Seconds since 1970 as a FAT date and time, in UTC, so the same on every host.
std::uint32_t fat_time(std::int64_t seconds);

}  // namespace vitaemu
