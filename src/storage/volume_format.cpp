#include "storage/volume_format.h"

#include <algorithm>
#include <stdexcept>

namespace vitaemu {

namespace {

std::uint32_t divide_up(std::uint32_t value, std::uint32_t by) { return value / by + (value % by != 0); }

void put_text(Bytes& out, std::size_t at, std::string_view text) {
    std::ranges::copy(text, out.begin() + static_cast<std::ptrdiff_t>(at));
}

void put_boot_signature(Bytes& out) {
    out[0x1FE] = 0x55;
    out[0x1FF] = 0xAA;
}

// The mapping every exFAT volume must begin with (the first 128 characters), and then one
// run that leaves all the others as they are.
Bytes upcase_table() {
    Bytes table(130 * 2);
    for (std::uint16_t c = 0; c < 128; c++)
        wr16(table, c * 2u, c >= 'a' && c <= 'z' ? static_cast<std::uint16_t>(c - 32) : c);
    wr16(table, 128 * 2, 0xFFFF);
    wr16(table, 129 * 2, 0x10000 - 128);
    return table;
}

std::uint32_t rotate_and_add(std::uint32_t sum, std::uint8_t byte) { return ((sum >> 1) | (sum << 31)) + byte; }

}  // namespace

void format_fat16(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors, std::uint32_t serial) {
    constexpr std::uint32_t kReserved = 1;
    constexpr std::uint32_t kFats = 2;
    constexpr std::uint32_t kRootEntries = 512;
    constexpr std::uint32_t kRootSectors = 32;
    constexpr std::uint32_t kFewest = 4085;
    constexpr std::uint32_t kMost = 65524;  // clusters a FAT16 volume may have
    for (std::uint32_t cluster = 8; cluster <= 64; cluster *= 2) {
        // The table for as many clusters as there could be without any table: a little too long.
        const std::uint32_t fat = divide_up(sectors / cluster + 2, 256);
        const std::uint32_t before_data = kReserved + kFats * fat + kRootSectors;
        if (sectors <= before_data)
            break;
        const std::uint32_t clusters = (sectors - before_data) / cluster;
        if (clusters < kFewest)
            break;
        if (clusters > kMost)
            continue;
        Bytes head(std::size_t{before_data} * kSectorSize);
        head[0] = 0xEB;
        head[1] = 0x3C;
        head[2] = 0x90;
        put_text(head, 3, "VITAEMU ");
        wr16(head, 0x0B, kSectorSize);
        head[0x0D] = static_cast<std::uint8_t>(cluster);
        wr16(head, 0x0E, kReserved);
        head[0x10] = kFats;
        wr16(head, 0x11, kRootEntries);
        if (sectors < 0x10000) {
            wr16(head, 0x13, static_cast<std::uint16_t>(sectors));
        } else {
            wr32(head, 0x20, sectors);
        }
        head[0x15] = 0xF8;
        wr16(head, 0x16, static_cast<std::uint16_t>(fat));
        wr32(head, 0x1C, first);
        head[0x24] = 0x80;
        head[0x26] = 0x29;
        wr32(head, 0x27, serial);
        put_text(head, 0x2B, "NO NAME    ");
        put_text(head, 0x36, "FAT16   ");
        put_boot_signature(head);
        for (std::uint32_t copy = 0; copy < kFats; copy++)
            wr32(head, std::size_t{kReserved + copy * fat} * kSectorSize, 0xFFFFFFF8);
        dev.write_bytes(first, head);
        return;
    }
    throw std::invalid_argument("a FAT16 volume cannot have " + std::to_string(sectors) + " sectors");
}

void format_exfat(BlockDevice& dev, std::uint32_t first, std::uint32_t sectors, std::uint32_t serial) {
    constexpr std::uint32_t kShift = 6;
    constexpr std::uint32_t kCluster = 1u << kShift;  // 32 KiB
    constexpr std::uint32_t kClusterBytes = kCluster * kSectorSize;
    constexpr std::uint32_t kFatAt = 128;
    constexpr std::uint32_t kHeapAlign = 2048;
    if (sectors < 0x4000)
        throw std::invalid_argument("an exFAT volume of " + std::to_string(sectors) + " sectors is too small");
    const std::uint32_t fat = divide_up(sectors / kCluster + 2, 128);
    const std::uint32_t heap = divide_up(kFatAt + fat, kHeapAlign) * kHeapAlign;
    const std::uint32_t clusters = (sectors - heap) / kCluster;

    const Bytes upcase = upcase_table();
    const std::uint32_t bitmap_bytes = divide_up(clusters, 8);
    const std::uint32_t bitmap_clusters = divide_up(bitmap_bytes, kClusterBytes);
    const std::uint32_t upcase_cluster = 2 + bitmap_clusters;
    const std::uint32_t root_cluster = upcase_cluster + 1;
    const std::uint32_t used = bitmap_clusters + 2;

    // The boot region: the boot sector, eight more, the OEM's and a spare one, the checksum.
    Bytes boot(12 * kSectorSize);
    boot[0] = 0xEB;
    boot[1] = 0x76;
    boot[2] = 0x90;
    put_text(boot, 3, "EXFAT   ");
    wr64(boot, 0x40, first);
    wr64(boot, 0x48, sectors);
    wr32(boot, 0x50, kFatAt);
    wr32(boot, 0x54, fat);
    wr32(boot, 0x58, heap);
    wr32(boot, 0x5C, clusters);
    wr32(boot, 0x60, root_cluster);
    wr32(boot, 0x64, serial);
    wr16(boot, 0x68, 0x0100);
    boot[0x6C] = 9;
    boot[0x6D] = kShift;
    boot[0x6E] = 1;
    boot[0x6F] = 0x80;
    put_boot_signature(boot);
    for (std::size_t i = 1; i <= 8; i++)
        wr32(boot, (i + 1) * kSectorSize - 4, 0xAA550000);
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < 11 * kSectorSize; i++) {
        if (i != 0x6A && i != 0x6B && i != 0x70)  // the flags and the share in use may change
            sum = rotate_and_add(sum, boot[i]);
    }
    for (std::size_t i = 0; i < kSectorSize; i += 4)
        wr32(boot, 11 * kSectorSize + i, sum);

    Bytes table(std::size_t{fat} * kSectorSize);
    wr32(table, 0, 0xFFFFFFF8);
    wr32(table, 4, 0xFFFFFFFF);
    for (std::uint32_t c = 2; c < 2 + used; c++)
        wr32(table, std::size_t{c} * 4, c + 1 < upcase_cluster ? c + 1 : 0xFFFFFFFF);

    // The data area so far: the bitmap of clusters in use, the upper-case table, the root.
    Bytes data(std::size_t{used} * kClusterBytes);
    for (std::uint32_t i = 0; i < used; i++)
        data[i / 8] |= static_cast<std::uint8_t>(1u << (i % 8));
    std::ranges::copy(upcase, data.begin() + static_cast<std::ptrdiff_t>(std::size_t{bitmap_clusters} * kClusterBytes));
    std::uint32_t upcase_sum = 0;
    for (std::uint8_t byte : upcase)
        upcase_sum = rotate_and_add(upcase_sum, byte);
    const std::size_t root = std::size_t{root_cluster - 2} * kClusterBytes;
    data[root] = 0x81;
    wr32(data, root + 0x14, 2);
    wr64(data, root + 0x18, bitmap_bytes);
    data[root + 0x20] = 0x82;
    wr32(data, root + 0x24, upcase_sum);
    wr32(data, root + 0x34, upcase_cluster);
    wr64(data, root + 0x38, upcase.size());

    dev.write_bytes(first, boot);
    dev.write_bytes(first + 12, boot);
    dev.write_bytes(first + kFatAt, table);
    dev.write_bytes(first + heap, data);
}

}  // namespace vitaemu
