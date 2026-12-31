// An exFAT volume that has been in use, as the console's memory card: files put on it from
// outside.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "storage/block_device.h"

namespace vitaemu {

class ExFatVolume {
public:
    // The volume that begins at this sector. Throws FormatError when there is none.
    ExFatVolume(BlockDevice& dev, std::uint32_t first);

    // Writes a new file, "video/holiday.mp4", and the directories it needs. `when` is its
    // date and time as exFAT keeps them. Names are of plain ASCII. Throws
    // std::invalid_argument for a name that cannot be, std::runtime_error when there is
    // something of that name already or no room; the volume is then as it was, but for
    // directories made on the way.
    void add_file(std::string_view path, ByteSpan data, std::uint32_t when);

    std::uint64_t free_bytes() const;

private:
    struct Directory {
        std::uint32_t cluster, clusters;  // clusters: how many when they lie in a row, or 0
    };

    std::uint64_t sector_of(std::uint32_t cluster) const {
        return first_ + heap_ + std::uint64_t{cluster - 2} * per_cluster_;
    }
    std::uint32_t next(std::uint32_t cluster) const;
    Bytes read_chain(std::uint32_t cluster, std::uint32_t in_a_row, std::vector<std::uint32_t>* which = nullptr) const;
    // Where the entries of this name are in the directory's bytes, or -1.
    static std::ptrdiff_t find(ByteSpan directory, std::string_view name);
    std::vector<std::uint32_t> pick_clusters(std::uint64_t bytes) const;
    void take(const std::vector<std::uint32_t>& clusters);
    void add(const Directory& to, std::string_view name, bool directory, ByteSpan data, std::uint32_t when);

    BlockDevice& dev_;
    std::uint64_t first_;
    std::uint32_t fat_ = 0, heap_ = 0, clusters_ = 0, root_ = 0, per_cluster_ = 0;
    Bytes bitmap_;
    std::vector<std::uint32_t> bitmap_clusters_;
};

// The date and time in the form exFAT keeps them.
std::uint32_t exfat_time(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second);

}  // namespace vitaemu
