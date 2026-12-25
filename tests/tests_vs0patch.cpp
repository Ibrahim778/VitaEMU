// The update's additions to vs0: the tar and mode-list readers, the FAT16 writer and putting
// them on a console's storage. Volumes are read back by the reader here, not by the writer.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "boot/install.h"
#include "common/io.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/vs0_patch.h"
#include "storage/emmc_layout.h"
#include "storage/fat16_volume.h"
#include "storage/volume_format.h"
#include "test_util.h"

using namespace vitaemu;
namespace fs = std::filesystem;

// Builders from tests.cpp.
Bytes tu_spkg(const Bytes& payload, std::uint8_t kind, std::uint64_t part, std::uint64_t total);
Bytes tu_pup(const std::vector<std::pair<std::uint64_t, Bytes>>& entries);
KeyStore tu_keys();

namespace {

// ---------------------------------------------------------------- made-up archives

constexpr std::int64_t kMtime = 1000000000;  // 2001-09-09 01:46:40 UTC
constexpr std::uint16_t kDate = (21 << 9) | (9 << 5) | 9, kTime = (1 << 11) | (46 << 5) | 20;

struct Member {
    std::string name;
    Bytes data;
    char type = '0';
    unsigned mode = 0750;
};

void checksum(Bytes& tar, std::size_t at) {
    std::memset(tar.data() + at + 148, ' ', 8);
    unsigned sum = 0;
    for (std::size_t i = 0; i < 512; i++)
        sum += tar[at + i];
    std::snprintf(reinterpret_cast<char*>(tar.data() + at + 148), 8, "%06o", sum);
}

Bytes make_tar(const std::vector<Member>& members) {
    Bytes tar;
    for (const Member& m : members) {
        const std::size_t at = tar.size();
        tar.resize(at + 512 + (m.data.size() + 511) / 512 * 512);
        char* h = reinterpret_cast<char*>(tar.data() + at);
        std::memcpy(h, m.name.data(), std::min<std::size_t>(m.name.size(), 100));
        std::snprintf(h + 100, 8, "%07o", m.mode);
        std::snprintf(h + 124, 12, "%011o", static_cast<unsigned>(m.data.size()));
        std::snprintf(h + 136, 12, "%011llo", static_cast<unsigned long long>(kMtime));
        h[156] = m.type;
        std::memcpy(h + 257, "ustar  ", 8);
        put(tar, at + 512, m.data);
        checksum(tar, at);
    }
    tar.resize(tar.size() + 1024);
    return tar;
}

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

Bytes pattern(std::size_t size, unsigned seed) {
    Bytes data(size);
    for (std::size_t i = 0; i < size; i++)
        data[i] = static_cast<std::uint8_t>(seed + i * 7 + i / 251);
    return data;
}

// ---------------------------------------------------------------- reading a volume back

struct Node {
    bool directory = false, has_long = false;
    std::uint8_t attributes = 0;
    std::string name, short_name;
    Bytes data;
    std::uint16_t time = 0, date = 0;
};

// Every file and directory by its path in lower case. Throws when the volume is not sound:
// copies of the table that differ, a cluster used twice, a chain of the wrong length, broken
// long names, two of one name, or (unless allowed) a cluster that nothing uses.
std::map<std::string, Node> fsck(BlockDevice& dev, std::uint32_t first, bool lost_allowed = false) {
    const Bytes boot = dev.read_bytes(std::uint64_t{first} * 512, 512);
    CHECK(rd16(boot, 0x0B) == 512);
    const std::uint32_t per = boot[0x0D], reserved = rd16(boot, 0x0E), fats = boot[0x10];
    const std::uint32_t roots = rd16(boot, 0x11), fat_sectors = rd16(boot, 0x16);
    const std::uint32_t total = rd16(boot, 0x13) ? rd16(boot, 0x13) : rd32(boot, 0x20);
    const std::uint32_t root_at = reserved + fats * fat_sectors, data_at = root_at + roots / 16;
    const std::uint32_t clusters = (total - data_at) / per;
    const Bytes fat = dev.read_bytes(std::uint64_t{first + reserved} * 512, std::uint64_t{fat_sectors} * 512);
    for (std::uint32_t copy = 1; copy < fats && !lost_allowed; copy++)
        CHECK(dev.read_bytes(std::uint64_t{first + reserved + copy * fat_sectors} * 512, fat.size()) == fat);
    std::set<std::uint32_t> used;
    const auto chain = [&](std::uint32_t c) {
        Bytes data;
        while (c < 0xFFF8) {
            CHECK(c >= 2 && c < clusters + 2);
            CHECK(used.insert(c).second);
            const Bytes piece = dev.read_bytes(std::uint64_t{first + data_at + (c - 2) * per} * 512, per * 512ull);
            data.insert(data.end(), piece.begin(), piece.end());
            c = rd16(fat, c * 2);
        }
        return data;
    };
    std::map<std::string, Node> out;
    const std::function<void(const Bytes&, const std::string&, std::uint32_t, std::uint32_t)> walk =
        [&](const Bytes& dir, const std::string& prefix, std::uint32_t self, std::uint32_t parent) {
            std::string long_name;
            int expect = 0;
            std::uint8_t sum = 0;
            std::set<std::string> names, shorts;
            for (std::size_t at = 0; at < dir.size() && dir[at] != 0; at += 32) {
                const std::uint8_t* e = dir.data() + at;
                if (e[0] == 0xE5) {
                    CHECK(expect == 0 && long_name.empty());
                    continue;
                }
                if (e[11] == 0x0F) {
                    if (e[0] & 0x40) {
                        expect = e[0] & 0x3F;
                        sum = e[13];
                        long_name.clear();
                    }
                    CHECK(expect != 0 && (e[0] & 0x3F) == expect && e[13] == sum && e[12] == 0 && e[26] == 0);
                    std::string piece;
                    for (const int i : {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30}) {
                        if (e[i] == 0 && e[i + 1] == 0)
                            break;
                        piece += static_cast<char>(e[i]);
                    }
                    long_name = piece + long_name;
                    expect--;
                    continue;
                }
                CHECK(expect == 0);
                const std::string raw(e, e + 11);
                CHECK(shorts.insert(raw).second);
                std::uint8_t mine = 0;
                for (int i = 0; i < 11; i++)
                    mine = static_cast<std::uint8_t>((mine >> 1) + (mine << 7) + e[i]);
                Node node;
                node.has_long = !long_name.empty();
                CHECK(!node.has_long || mine == sum);
                std::string base = raw.substr(0, 8), ext = raw.substr(8);
                base.erase(base.find_last_not_of(' ') + 1);
                ext.erase(ext.find_last_not_of(' ') + 1);
                node.short_name = ext.empty() ? base : base + "." + ext;
                node.name = node.has_long ? long_name : node.short_name;
                long_name.clear();
                node.attributes = e[11];
                node.directory = (e[11] & 0x10) != 0;
                node.time = rd16(dir, at + 22);
                node.date = rd16(dir, at + 24);
                const std::uint32_t cluster = rd16(dir, at + 26), size = rd32(dir, at + 28);
                if (raw[0] == '.') {
                    CHECK(node.directory && cluster == (raw[1] == '.' ? parent : self));
                    continue;
                }
                std::string key = node.name;
                std::transform(key.begin(), key.end(), key.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
                CHECK(names.insert(key).second);
                if (node.directory) {
                    CHECK(size == 0 && cluster != 0);
                    const Bytes inner = chain(cluster);
                    out[prefix + key] = node;
                    walk(inner, prefix + key + "/", cluster, self);
                } else {
                    Bytes data = cluster ? chain(cluster) : Bytes{};
                    CHECK(data.size() == (std::size_t{size} + per * 512 - 1) / (per * 512) * (per * 512));
                    data.resize(size);
                    node.data = std::move(data);
                    out[prefix + key] = node;
                }
            }
        };
    walk(dev.read_bytes(std::uint64_t{first + root_at} * 512, roots * 32ull), "", 0, 0);
    if (!lost_allowed)
        for (std::uint32_t c = 2; c < clusters + 2; c++)
            CHECK((rd16(fat, c * 2) == 0) == (used.count(c) == 0));
    return out;
}

// ---------------------------------------------------------------- a device that is watched

// Counts the sectors written, refuses any outside [from, to), and fails after `stop` writes.
class Watched final : public BlockDevice {
public:
    Watched(BlockDevice& under, std::uint64_t from, std::uint64_t to) : under_(under), from_(from), to_(to) {}
    std::uint64_t sector_count() const override { return under_.sector_count(); }
    void read(std::uint64_t lba, std::uint32_t count, std::span<std::uint8_t> out) override { under_.read(lba, count, out); }
    void write(std::uint64_t lba, std::uint32_t count, ByteSpan in) override {
        CHECK(lba >= from_ && lba + count <= to_);
        if (writes == stop)
            throw std::runtime_error("stopped");
        writes++;
        under_.write(lba, count, in);
    }
    std::size_t writes = 0, stop = ~std::size_t{0};

private:
    BlockDevice& under_;
    std::uint64_t from_, to_;
};

constexpr std::uint32_t kFirst = 0x800, kSectors = 0x10000;  // 32 MiB, clusters of 4 KiB

std::unique_ptr<MemoryBlockDevice> volume(std::uint32_t sectors = kSectors) {
    auto dev = std::make_unique<MemoryBlockDevice>(kFirst + sectors + 16);
    format_fat16(*dev, kFirst, sectors, 1);
    return dev;
}

Bytes whole(BlockDevice& dev) { return dev.read_bytes(0, dev.sector_count() * 512); }

// ---------------------------------------------------------------- the readers

void vs0_tar() {
    const Bytes tar = make_tar({{"app/", {}, '5', 0755}, {"app/a.bin", pattern(700, 1)}, {"app/empty", {}}});
    const std::vector<TarEntry> entries = read_tar(tar);
    CHECK(entries.size() == 3);
    CHECK(entries[0].path == "app" && entries[0].directory && entries[0].mode == 0755);
    CHECK(entries[1].path == "app/a.bin" && !entries[1].directory && entries[1].mode == 0750 && entries[1].mtime == kMtime);
    CHECK(Bytes(entries[1].data.begin(), entries[1].data.end()) == pattern(700, 1));
    CHECK(entries[2].data.empty());

    const auto bad = [](const Bytes& t) { return throws<FormatError>([&] { read_tar(t); }); };
    const Bytes good = make_tar({{"a", pattern(700, 1)}});
    Bytes t = good;
    t[0] = 'b';  // the header's checksum no longer fits
    CHECK(bad(t));
    CHECK(bad(Bytes(good.begin(), good.begin() + 1024)));  // the data is cut off
    CHECK(bad(Bytes(good.begin(), good.begin() + 1536)));  // no end
    CHECK(bad(Bytes(good.begin(), good.begin() + 100)));
    CHECK(bad(Bytes{}));
    t = good;
    t[257] = 'x';
    checksum(t, 0);
    CHECK(bad(t));
    t = good;
    t[124] = '9';  // not octal
    checksum(t, 0);
    CHECK(bad(t));
    t = good;
    std::memcpy(t.data() + 124, "77777777777", 11);
    checksum(t, 0);
    CHECK(bad(t));
    for (const char type : {'1', '2', '3', 'L', 'x'})
        CHECK(bad(make_tar({{"a", {}, type}})));
    for (const char* name : {"", "/a", "../a", "a/../b", "a/..", "./a", "a//b", "a\\b", "c:/a", "a/", "a /b", "b."})
        CHECK(bad(make_tar({{name, pattern(1, 1)}})));
}

void vs0_chmod_list() {
    const std::vector<ChmodEntry> list =
        read_chmod_list(text("### serialNumber:1\n/app/:755:K\n/app/x/:750:K\r\n/app/x/a.bin:750:F\n/b:755:F\n\n"));
    CHECK(list.size() == 4);
    CHECK(list[0].path == "app" && list[0].directory && list[0].mode == 0755);
    CHECK(list[1].path == "app/x" && list[1].directory && list[1].mode == 0750);
    CHECK(list[2].path == "app/x/a.bin" && !list[2].directory && list[2].mode == 0750);
    CHECK(list[3].path == "b" && !list[3].directory && list[3].mode == 0755);
    for (const char* line : {"app/:755:K", "/app:755:K", "/app/:755:F", "/app/:700:K", "/app/:755:X", "/app/:755",
                             "/../a:750:F", "//:755:K", "/:755:K"})
        CHECK(throws<FormatError>([&] { read_chmod_list(text(line)); }));
}

// Which archives come out of an update: those for every console and for handhelds.
void vs0_unpack() {
    const fs::path dir = scratch_dir("vs0_unpack");
    const auto pkg = [](const std::string& payload, std::uint8_t kind, std::uint64_t consoles) {
        Bytes file = tu_spkg(text(payload), kind, 1, 2);
        wr64(file, static_cast<std::size_t>(rd64(file, 16)) + 0x28, consoles);  // the header is not encrypted
        return file;
    };
    write_file(dir / "test.pup", tu_pup({
                                     {0x301, pkg("every", 0x16, 0x1000000000000000ull)},
                                     {0x302, pkg("handheld", 0x16, 0x1000000100000000ull)},
                                     {0x303, pkg("tv", 0x16, 0x1000000200000000ull)},
                                     {0x304, pkg("modes one", 0x04, 0)},
                                     {0x305, pkg("modes two", 0x04, 0)},
                                 }));
    const PupImages pup = unpack_pup_to_memory(dir / "test.pup", tu_keys());
    CHECK(pup.report.failures.empty() && pup.images.empty() && pup.skipped.empty() && pup.package_versions.empty());
    CHECK(pup.vs0_tars == (std::vector<Bytes>{text("every"), text("handheld")}));
    CHECK(pup.vs0_chmods == (std::vector<Bytes>{text("modes one"), text("modes two")}));
    fs::remove_all(dir);
}

// ---------------------------------------------------------------- the writer

void fat16_write() {
    const auto dev = volume();
    Watched watched(*dev, kFirst, kFirst + kSectors);
    Fat16Volume fat(watched, kFirst);
    const std::uint32_t when = fat_time(kMtime);
    CHECK(when == (std::uint32_t{kDate} << 16 | kTime));
    CHECK(fat_time(0) == (std::uint32_t{(1 << 5) | 1} << 16));  // nothing before 1980

    std::map<std::string, Bytes> expect;
    const auto write = [&](const std::string& path, const Bytes& data, unsigned mode = 0750) {
        fat.write_file(path, data, mode, when);
        std::string key = path;
        std::transform(key.begin(), key.end(), key.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        expect[key] = data;
    };
    write("app/NPXS10095/stitch_core_prx.suprx", pattern(10000, 1));
    write("app/NPXS10095/empty.txt", {});
    write("app/04/001.png", pattern(4096, 2), 0755);
    write("app/README", pattern(1, 3));
    write("app/README.TXT", pattern(2, 3));
    write("app/bg0.png", pattern(3, 3));
    write("app/a name of more than thirteen letters, and two.dots.in.it", pattern(5, 4));
    write("app/.hidden", pattern(6, 4));
    write("app/thirteen_long", pattern(7, 4));
    for (int i = 0; i < 12; i++)  // one short name for all of them
        write("near/near_plugin_" + std::to_string(i) + ".rco", pattern(100 + i, 5));
    for (int i = 0; i < 200; i++)  // more than a cluster of entries
        write("many/file number " + std::to_string(i), pattern(static_cast<std::size_t>(i), 6));
    write("root_file.bin", pattern(9000, 7));

    write("app/bg0.png", pattern(20000, 8));                           // longer
    write("app/NPXS10095/STITCH_CORE_PRX.SUPRX", pattern(12, 9));      // shorter, found whatever the case
    write("app/04/001.png", {}, 0750);                                  // to nothing
    write("app/NPXS10095/empty.txt", pattern(5000, 10));               // and from nothing

    std::map<std::string, Node> nodes = fsck(*dev, kFirst);
    for (const auto& [path, data] : expect) {
        CHECK(nodes.count(path) && !nodes[path].directory);
        CHECK(nodes[path].data == data);
        CHECK(nodes[path].attributes == 0x26 && nodes[path].time == kTime && nodes[path].date == kDate);
    }
    std::size_t files = 0;
    for (const auto& [path, node] : nodes)
        files += !node.directory;
    CHECK(files == expect.size());
    CHECK(nodes["app"].attributes == 0x16 && nodes["app"].has_long && nodes["app"].short_name == "APP");
    CHECK(!nodes["app/04"].has_long && nodes["app/04/001.png"].short_name == "001.PNG");
    CHECK(!nodes["app/readme"].has_long && !nodes["app/readme.txt"].has_long);
    CHECK(nodes["app/bg0.png"].has_long && nodes["app/bg0.png"].short_name == "BG0.PNG");
    CHECK(nodes["app/thirteen_long"].short_name == "THIRTE~1");
    CHECK(nodes["app/npxs10095/stitch_core_prx.suprx"].name == "stitch_core_prx.suprx");  // the name stays
    std::set<std::string> shorts;
    for (int i = 0; i < 12; i++)
        shorts.insert(nodes["near/near_plugin_" + std::to_string(i) + ".rco"].short_name);
    CHECK(shorts.count("NEAR_P~1.RCO") && shorts.count("NEAR_P~9.RCO") && shorts.count("NEAR_~10.RCO") && shorts.size() == 12);

    // The same again changes nothing and writes nothing.
    const std::size_t writes = watched.writes;
    fat.write_file("app/bg0.png", expect["app/bg0.png"], 0750, when);
    CHECK(watched.writes == writes);
    // A volume opened afresh sees the same, and can go on.
    Fat16Volume again(watched, kFirst, kSectors);
    again.write_file("many/file number 3", pattern(8000, 11), 0755, when);
    nodes = fsck(*dev, kFirst);
    CHECK(nodes["many/file number 3"].data == pattern(8000, 11) && nodes["many/file number 3"].attributes == 0x24);
    CHECK(again.free_bytes() < fat.free_bytes() + 8192);
}

void fat16_read() {
    const auto dev = volume();
    const std::uint32_t when = fat_time(kMtime);
    {
        Fat16Volume fat(*dev, kFirst);
        fat.write_file("sm/rmauth_sm.self", pattern(9684, 11), 0755, when);
        fat.write_file("app/README.TXT", pattern(2, 3), 0750, when);
        fat.write_file("app/empty.bin", {}, 0750, when);
    }
    Fat16Volume fat(*dev, kFirst);
    CHECK(fat.read_file("sm/rmauth_sm.self") == pattern(9684, 11));  // several clusters, nested
    CHECK(fat.read_file("app/README.TXT") == pattern(2, 3));
    CHECK(fat.read_file("app/empty.bin") == Bytes{});               // an empty file
    CHECK(fat.read_file("SM/RMAUTH_SM.SELF") == pattern(9684, 11)); // found whatever the case
    CHECK(!fat.read_file("sm/missing.self").has_value());           // no such file
    CHECK(!fat.read_file("sm").has_value());                        // a directory is not a file
}

void fat16_modes() {
    const auto dev = volume();
    Fat16Volume fat(*dev, kFirst);
    fat.write_file("app/x/a.bin", pattern(10, 1), 0750, fat_time(kMtime));
    fat.make_directory("app/y", 0755, fat_time(kMtime));
    CHECK(fsck(*dev, kFirst)["app/y"].attributes == 0x14);
    CHECK(fat.set_mode("app", true, 0755));
    CHECK(fat.set_mode("APP/x", true, 0750));
    CHECK(fat.set_mode("app/x/a.bin", false, 0755));
    CHECK(!fat.set_mode("app/none", true, 0755));
    CHECK(!fat.set_mode("none/a.bin", false, 0755));
    CHECK(!fat.set_mode("app/x/a.bin/b", false, 0755));
    CHECK(!fat.set_mode("app/x/a.bin", true, 0750));  // not a directory
    std::map<std::string, Node> nodes = fsck(*dev, kFirst);
    CHECK(nodes["app"].attributes == 0x14 && nodes["app/x"].attributes == 0x16 && nodes["app/x/a.bin"].attributes == 0x24);
    CHECK(fat.set_mode("app/x/a.bin", false, 0750));
    CHECK(fsck(*dev, kFirst)["app/x/a.bin"].attributes == 0x26);
}

void fat16_refuses() {
    MemoryBlockDevice blank(kSectors);
    CHECK(throws<FormatError>([&] { Fat16Volume v(blank, 0); }));
    const auto dev = volume();
    CHECK(throws<FormatError>([&] { Fat16Volume v(*dev, kFirst, kSectors - 1); }));  // larger than its partition
    CHECK(throws<FormatError>([&] { Fat16Volume v(*dev, 0); }));

    Fat16Volume fat(*dev, kFirst);
    const std::uint32_t when = fat_time(kMtime);
    fat.write_file("dir/file", pattern(10, 1), 0750, when);
    Bytes before = whole(*dev);
    for (const char* name : {"", "a//b", "../a", "a/..", "a*b", "a\x01", "b.", "c "})
        CHECK(throws<std::invalid_argument>([&] { fat.write_file(name, {}, 0750, when); }));
    CHECK(throws<std::invalid_argument>([&] { fat.write_file(std::string(256, 'a'), {}, 0750, when); }));
    CHECK(throws<std::runtime_error>([&] { fat.write_file("dir/file/below", {}, 0750, when); }));
    CHECK(throws<std::runtime_error>([&] { fat.write_file("dir", {}, 0750, when); }));
    CHECK(throws<std::runtime_error>([&] { fat.make_directory("dir/file", 0750, when); }));

    // No room: nothing at all is written, not even the directories on the way.
    const std::uint64_t free = fat.free_bytes();
    CHECK(throws<std::runtime_error>([&] { fat.write_file("new/dir/big", Bytes(free - 4096), 0750, when); }));
    CHECK(throws<std::runtime_error>([&] { fat.write_file("dir/file", Bytes(free + 1), 0750, when); }));
    CHECK(whole(*dev) == before);
    fat.write_file("new/dir/big", Bytes(free - 2 * 4096, 0x5A), 0750, when);  // just fits
    CHECK(fat.free_bytes() == 0);
    fsck(*dev, kFirst);
    fat.write_file("dir/another", {}, 0750, when);  // needs no cluster
    before = whole(*dev);
    for (int i = 0; i < 200; i++) {  // until the directory would have to grow
        try {
            fat.write_file("dir/more " + std::to_string(i), {}, 0750, when);
        } catch (const std::runtime_error&) {
            break;
        }
        before = whole(*dev);
    }
    CHECK(whole(*dev) == before);
    fsck(*dev, kFirst);

    // The root cannot grow.
    const auto other = volume();
    Fat16Volume root(*other, kFirst);
    int made = 0;
    try {
        for (; made < 600; made++)
            root.write_file("F" + std::to_string(made), {}, 0750, when);
    } catch (const std::runtime_error&) {
    }
    CHECK(made == 512);
    CHECK(fsck(*other, kFirst).size() == 512);
}

// Stopped after any number of writes: every directory still reads, nothing that was there is
// harmed, and the file being written is as it was before or as it was to be.
void fat16_interrupted() {
    const std::uint32_t when = fat_time(kMtime);
    const auto set_up = [&](Fat16Volume& fat) {
        fat.write_file("app/keep", pattern(9000, 1), 0750, when);
        fat.write_file("app/change", pattern(6000, 2), 0750, when);
        for (int i = 0; i < 40; i++)  // the directory is nearly full
            fat.write_file("app/filler number " + std::to_string(i), {}, 0750, when);
    };
    struct {
        const char* path;
        Bytes data;
    } const cases[] = {{"app/change", pattern(13000, 3)},
                       {"app/a new file with a rather long name to make the directory grow by one cluster.bin", pattern(5000, 4)},
                       {"app/new/deeper/file.bin", pattern(5000, 5)}};
    for (const auto& c : cases) {
        for (std::size_t stop = 0;; stop++) {
            const auto dev = volume();
            {
                Fat16Volume fat(*dev, kFirst);
                set_up(fat);
            }
            Watched watched(*dev, kFirst, kFirst + kSectors);
            watched.stop = stop;
            bool done = true;
            try {
                Fat16Volume fat(watched, kFirst);
                fat.write_file(c.path, c.data, 0750, when);
            } catch (const std::runtime_error&) {
                done = false;
            }
            std::map<std::string, Node> nodes = fsck(*dev, kFirst, !done);
            CHECK(nodes["app/keep"].data == pattern(9000, 1));
            if (std::string(c.path) == "app/change")
                CHECK(nodes["app/change"].data == pattern(6000, 2) || nodes["app/change"].data == c.data);
            else
                CHECK(!nodes.count(c.path) || nodes[c.path].data == c.data);
            CHECK(!done || nodes[c.path].data == c.data);
            if (done) {
                CHECK(stop > 2);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------- on a console's storage

MasterBlock storage_with_vs0(BlockDevice& dev, std::uint32_t vs0_sectors) {
    const MasterBlock mb = make_layout({{PartCode::Os0, PartType::Fat16, false, 0x800},
                                        {PartCode::Vs0, PartType::Fat16, false, vs0_sectors},
                                        {PartCode::Sa0, PartType::Fat16, false, 0x800}},
                                       static_cast<std::uint32_t>(dev.sector_count()));
    dev.write_bytes(0, mb.serialise());
    return mb;
}

void vs0_apply() {
    MemoryBlockDevice dev(kSectors + 0x2000);
    const Partition vs0 = *storage_with_vs0(dev, kSectors).find(PartCode::Vs0, false);
    format_fat16(dev, vs0.offset, vs0.size, 1);
    {
        Fat16Volume fat(dev, vs0.offset);
        fat.write_file("app/old/eboot.bin", pattern(20000, 1), 0750, fat_time(kMtime));
        fat.write_file("vsh/shell/replaced.suprx", pattern(100, 2), 0750, fat_time(kMtime));
    }
    PupImages pup;
    Watched watched(dev, vs0.offset, vs0.offset + vs0.size);
    CHECK(apply_vs0_patches(pup, watched).empty() && watched.writes == 0);  // an update without any
    pup.vs0_tars = {make_tar({{"app/old/stitch.suprx", pattern(30000, 3)}, {"vsh/shell/replaced.suprx", pattern(5000, 4)}}),
                    make_tar({{"app/new/sce_sys/", {}, '5'}, {"app/new/sce_sys/bg0.png", pattern(10, 5)}})};
    pup.vs0_chmods = {text("### serialNumber:1\n/app/:755:K\n/app/old/stitch.suprx:750:F\n/app/absent/:750:K\n"),
                      text("/vsh/:755:K\n/vsh/shell/absent.suprx:750:F\n")};
    CHECK(!apply_vs0_patches(pup, watched).empty() && watched.writes > 0);
    std::map<std::string, Node> nodes = fsck(dev, vs0.offset);
    CHECK(nodes["app/old/eboot.bin"].data == pattern(20000, 1));
    CHECK(nodes["app/old/stitch.suprx"].data == pattern(30000, 3));
    CHECK(nodes["vsh/shell/replaced.suprx"].data == pattern(5000, 4));
    CHECK(nodes["app/new/sce_sys/bg0.png"].data == pattern(10, 5));
    CHECK(nodes["app"].attributes == 0x14 && nodes["vsh"].attributes == 0x14 && nodes["app/new"].attributes == 0x16);
    CHECK(!nodes.count("app/absent") && !nodes.count("vsh/shell/absent.suprx"));

    // Again: the same bytes. Only the modes a list changes back are written.
    const Bytes once = whole(dev);
    apply_vs0_patches(pup, watched);
    CHECK(whole(dev) == once);

    // A bad archive or list is found before anything is written.
    watched.writes = 0;
    pup.vs0_tars = {make_tar({{"first", pattern(10, 1)}}), Bytes(100, 1)};
    CHECK(throws<FormatError>([&] { apply_vs0_patches(pup, watched); }));
    pup.vs0_tars = {make_tar({{"first", pattern(10, 1)}})};
    pup.vs0_chmods = {text("nonsense")};
    CHECK(throws<FormatError>([&] { apply_vs0_patches(pup, watched); }));
    CHECK(watched.writes == 0);
    // No vs0 partition to put them on.
    MemoryBlockDevice none(kSectors);
    CHECK(throws<FormatError>([&] { apply_vs0_patches(pup, none); }));
}

// The 3.65 update's own archives on its own vs0.
void vs0_real_365() {
    const fs::path fw = env_or_skip("VITAEMU_FW_365");
    const fs::path keys = env_or_skip("VITAEMU_KEYS");
    const PupImages pup = unpack_pup_to_memory(fw / "PSP2UPDAT.PUP", KeyStore::load_sceutils_dir(keys));
    CHECK(pup.report.failures.empty());
    CHECK(pup.vs0_tars.size() == 1 && pup.vs0_chmods.size() == 2);
    const std::uint32_t sectors = 524288;
    MemoryBlockDevice dev(sectors + 0x2000);
    const Partition vs0 = *storage_with_vs0(dev, sectors).find(PartCode::Vs0, false);
    dev.write_bytes(vs0.offset, pup.images.at("vs0"));
    const std::map<std::string, Node> before = fsck(dev, vs0.offset);

    Watched watched(dev, vs0.offset, vs0.offset + vs0.size);
    for (const std::string& line : apply_vs0_patches(pup, watched))
        std::printf("  %s\n", line.c_str());
    std::map<std::string, Node> after = fsck(dev, vs0.offset);
    std::set<std::string> from_tar;
    for (const Bytes& tar : pup.vs0_tars)
        for (const TarEntry& e : read_tar(tar)) {
            std::string key = e.path;
            std::transform(key.begin(), key.end(), key.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            from_tar.insert(key);
            CHECK(after.count(key));
            CHECK(after[key].data == Bytes(e.data.begin(), e.data.end()));
            CHECK(after[key].attributes == 0x26);
            std::printf("  %s: %zu bytes, short %s%s\n", key.c_str(), after[key].data.size(), after[key].short_name.c_str(),
                        before.count(key) ? ", replaced" : "");
        }
    for (const auto& [path, node] : before) {
        CHECK(after.count(path));
        CHECK(from_tar.count(path) || after[path].data == node.data);
        CHECK(after[path].name == node.name && after[path].short_name == node.short_name);
        if (after[path].attributes != node.attributes)
            std::printf("  attributes of %s: 0x%02x -> 0x%02x\n", path.c_str(), node.attributes, after[path].attributes);
    }
    for (const auto& [path, node] : after) {
        if (before.count(path) || from_tar.count(path))
            continue;
        // What else is new can only be a directory on the way to one of them.
        const auto below = from_tar.lower_bound(path + "/");
        CHECK(node.directory && below != from_tar.end() && below->rfind(path + "/", 0) == 0);
        std::printf("  new directory %s, attributes 0x%02x\n", path.c_str(), node.attributes);
    }
    watched.writes = 0;
    apply_vs0_patches(pup, watched);
    CHECK(watched.writes == 0);
}

}  // namespace

void register_vs0patch_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["vs0_tar"] = vs0_tar;
    tests["vs0_chmod_list"] = vs0_chmod_list;
    tests["vs0_unpack"] = vs0_unpack;
    tests["fat16_write"] = fat16_write;
    tests["fat16_read"] = fat16_read;
    tests["fat16_modes"] = fat16_modes;
    tests["fat16_refuses"] = fat16_refuses;
    tests["fat16_interrupted"] = fat16_interrupted;
    tests["vs0_apply"] = vs0_apply;
    tests["vs0_real_365"] = vs0_real_365;
}
