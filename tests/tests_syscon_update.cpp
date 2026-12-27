// The syscon's firmware as an update carries it: the package, and the flash image it
// makes. The packages here are made up, under made-up keys.
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "common/bytes.h"
#include "crypto/crypto.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/keys_page.h"
#include "firmware/sce.h"
#include "firmware/syscon_update.h"

#include "test_util.h"

using namespace vitaemu;

namespace {

Bytes counting(std::size_t size, std::uint8_t first) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(first + i * 7);
    return out;
}

struct Made {
    std::uint32_t version = 0x01020304, hardware_info = 0x00416000, firmware_type = 1;
    std::vector<std::pair<std::uint32_t, Bytes>> blocks;  // in file order, not encrypted
};

const KeyIv& made_key() {
    static const KeyIv key{counting(16, 0x21), counting(16, 0x84)};
    return key;
}

// Four blocks out of order. Two have the same contents, which one chain over all blocks
// encrypts differently.
Made made_update() {
    Made made;
    Bytes vectors = counting(kSysconBlockSize, 0x05), info = counting(kSysconBlockSize, 0x50);
    for (std::size_t n = 0; n < 64; n++)
        wr16(vectors, 2 * n, static_cast<std::uint16_t>(0xC000 + 2 * n));
    wr32(info, 0x300, made.hardware_info);
    wr32(info, 0x304, made.version);
    const Bytes same = counting(kSysconBlockSize, 0x99);
    made.blocks = {{0x30, same}, {0x00, vectors}, {0x03, info}, {0xEE, same}};
    return made;
}

Bytes packet(std::uint8_t type, std::uint8_t offset, std::uint16_t size, std::uint32_t a, std::uint32_t b) {
    Bytes p(0x10);
    p[0] = type;
    p[1] = offset;
    p[2] = static_cast<std::uint8_t>(size >> 8);
    p[3] = static_cast<std::uint8_t>(size);
    wr32(p, 4, a);
    wr32(p, 8, b);
    return p;
}

// The package as its packets, so that a test can spoil one.
std::vector<Bytes> made_packets(const Made& made, const KeyIv& key = made_key()) {
    std::vector<Bytes> packets = {packet(0x01, 0x10, 0, made.version, made.hardware_info),
                                  packet(0x02, 0x10, 0, 0, made.firmware_type)};
    Bytes plain;
    for (const auto& [number, data] : made.blocks)
        plain.insert(plain.end(), data.begin(), data.end());
    const Bytes secret = plain.empty() ? Bytes{} : aes_cbc_encrypt(key.key, key.iv, plain);
    std::size_t at = 0;
    for (const auto& [number, data] : made.blocks) {
        Bytes p = packet(0x10, 0x10, static_cast<std::uint16_t>(data.size()), number,
                         static_cast<std::uint32_t>(data.size()));
        p.insert(p.end(), secret.begin() + at, secret.begin() + at + data.size());
        at += data.size();
        packets.push_back(std::move(p));
    }
    Bytes sum = {0x20, 0x18, 0, 0};
    const Bytes digest = sha1(plain);
    sum.insert(sum.end(), digest.begin(), digest.end());
    packets.push_back(std::move(sum));
    return packets;
}

Bytes joined(const std::vector<Bytes>& packets) {
    Bytes out;
    for (const Bytes& p : packets)
        out.insert(out.end(), p.begin(), p.end());
    return out;
}

Bytes made_package(const Made& made, const KeyIv& key = made_key()) { return joined(made_packets(made, key)); }

// What an E thrown by f says; empty when it throws nothing. Anything else goes through.
template <typename E>
std::string said(const std::function<void()>& f) {
    try {
        f();
    } catch (const E& e) {
        return e.what();
    }
    return "";
}

void syscon_update_decrypts() {
    const Made made = made_update();
    const Bytes package = made_package(made);
    CHECK(package.size() == 0x20 + 4 * 0x410 + 0x18);
    const SysconUpdateHeader h = syscon_update_header(package);
    CHECK(h.version == 0x01020304 && h.hardware_info == 0x00416000 && h.firmware_type == 1);
    // One chain over all blocks in file order: restarted at each block, or run in the order
    // of the block numbers, it gives something else.
    const SysconUpdate u = decrypt_syscon_update(package, made_key());
    CHECK(u.header.version == h.version && u.header.hardware_info == h.hardware_info && u.blocks.size() == 4);
    for (const auto& [number, data] : made.blocks)
        CHECK(u.blocks.at(number) == data);
}

void syscon_update_wrong_key() {
    const Bytes package = made_package(made_update());
    const auto refused = [&](const Bytes& file, const KeyIv& key) {
        const std::string what = said<KeyError>([&] { (void)decrypt_syscon_update(file, key); });
        CHECK(what.find("0x00416000") != std::string::npos && what.find("checksum") != std::string::npos);
        for (const char* digits : {"0123456789abcdef", "0123456789ABCDEF"}) {
            std::string text;
            for (std::uint8_t b : key.key)
                text += {digits[b >> 4], digits[b & 15]};
            CHECK(what.find(text) == std::string::npos && what.find(text.substr(0, 8)) == std::string::npos);
        }
    };
    KeyIv other = made_key();
    other.key[15] ^= 1;
    refused(package, other);
    other = made_key();
    other.iv[0] ^= 1;
    refused(package, other);
    Bytes damaged = package;
    damaged[damaged.size() - 0x18 - 1] ^= 0x10;
    refused(damaged, made_key());
    damaged = package;
    damaged.back() ^= 1;
    refused(damaged, made_key());
}

void syscon_update_bad_layout() {
    const std::vector<Bytes> good = made_packets(made_update());
    const auto refused = [](const Bytes& file, const char* why) {
        CHECK(said<FormatError>([&] { (void)decrypt_syscon_update(file, made_key()); }).find(why) != std::string::npos);
    };
    const auto without = [&](std::size_t first, std::size_t count) {
        std::vector<Bytes> p = good;
        p.erase(p.begin() + first, p.begin() + first + count);
        return joined(p);
    };
    const auto with = [&](std::size_t at, const Bytes& extra) {
        std::vector<Bytes> p = good;
        p.insert(p.begin() + at, extra);
        return joined(p);
    };
    // The second block's packet, number 0, changed.
    const auto block = [&](const std::function<void(Bytes&)>& change) {
        std::vector<Bytes> p = good;
        change(p[3]);
        return joined(p);
    };
    const Bytes whole = joined(good);
    const auto cut = [&](std::size_t bytes) { return Bytes(whole.begin(), whole.end() - bytes); };

    refused({}, "too short");
    refused({1, 0x10, 0}, "too short");
    refused(cut(0x18 + 5), "outside the package");
    refused(cut(5), "outside the package");
    refused(cut(0x18 + 0x400 + 3), "outside the package");  // in the last block's own header
    Bytes longer = whole;
    longer.push_back(0);
    refused(longer, "bytes after the end");

    refused(without(0, 1), "expected type 0x01");
    refused(without(1, 1), "expected type 0x02");
    refused(without(6, 1), "ends without a packet of type 0x20");
    refused(without(2, 4), "no block");
    refused(with(1, good[0]), "expected type 0x02");
    refused(with(1, good[2]), "expected type 0x02");
    refused(with(3, good[1]), "0x02 at offset 0x00000430");  // after the first block
    refused(with(2, packet(0x03, 0x10, 0, 0, 0)), "0x03 at offset 0x00000020");
    refused(with(2, packet(0x77, 0x10, 0, 0, 0)), "0x77 at offset 0x00000020");
    for (std::size_t n : {0u, 1u, 6u}) {  // a packet that is not laid out as every other of its type
        std::vector<Bytes> p = good;
        p[n][1] ^= 4;
        refused(joined(p), "layout");
        p = good;
        p[n][3] = 1;
        refused(joined(p), "layout");
    }

    refused(block([](Bytes& p) { wr32(p, 8, 0x3F0); }), "block 0x00000000");
    refused(block([](Bytes& p) { p[2] = 3; }), "block 0x00000000");
    refused(block([](Bytes& p) { p[1] = 0; }), "block 0x00000000");
    refused(block([](Bytes& p) { p[1] = 0x11; }), "block 0x00000000");
    refused(block([](Bytes& p) { wr32(p, 4, 0x180); }), "block 0x00000180");
    refused(block([](Bytes& p) { wr32(p, 4, 0xFFFFFFFF); }), "block 0xffffffff");
    refused(block([](Bytes& p) { wr32(p, 4, 0x30); }), "block 0x00000030");  // there already

    // The header alone: the same two packets, and nothing said of what follows them.
    const auto header_refused = [](const Bytes& file, const char* why) {
        CHECK(said<FormatError>([&] { (void)syscon_update_header(file); }).find(why) != std::string::npos);
    };
    header_refused({}, "too short");
    header_refused({1, 0x10, 0}, "too short");
    header_refused(without(0, 1), "expected type 0x01");
    header_refused(without(1, 1), "expected type 0x02");
    CHECK(syscon_update_header(cut(0x500)).version == 0x01020304);
}

void syscon_flash_image_built() {
    const SysconUpdate u = decrypt_syscon_update(made_package(made_update()), made_key());
    const Bytes image = syscon_flash_image(u);
    CHECK(image.size() == 0x40000);
    for (std::uint32_t b = 0; b < 0x100; b++) {
        const Bytes got(image.begin() + b * 0x400, image.begin() + (b + 1) * 0x400);
        CHECK(got == (u.blocks.count(b) ? u.blocks.at(b) : Bytes(0x400, 0xFF)));
    }
    const auto refused = [&](const std::function<void(SysconUpdate&)>& change, const char* why) {
        SysconUpdate changed = u;
        change(changed);
        CHECK(said<FormatError>([&] { (void)syscon_flash_image(changed); }).find(why) != std::string::npos);
    };
    refused([](SysconUpdate& c) { c.blocks[0x100] = Bytes(0x400); }, "block 0x00000100");
    refused([](SysconUpdate& c) { c.blocks[0xFFFFFFFF] = Bytes(0x400); }, "block 0xffffffff");
    refused([](SysconUpdate& c) { c.blocks.erase(0); }, "block 0x00000000");
    refused([](SysconUpdate& c) { c.blocks.erase(3); }, "block 0x00000003");
    refused([](SysconUpdate& c) { c.header.version++; }, "version");
    refused([](SysconUpdate& c) { c.header.hardware_info = 0x00415200; }, "board");
    refused([](SysconUpdate& c) { wr16(c.blocks[0], 0, 0x1000); }, "reset vector 0x1000");
    refused([](SysconUpdate& c) { wr16(c.blocks[0], 0, 0xFFFF); }, "reset vector 0xffff");
}

// The 3.65 update: numbers and sizes only, never contents.
void syscon_update_real() {
    const std::filesystem::path firmware = env_or_skip("VITAEMU_FW_365"), keys = env_or_skip("VITAEMU_KEYS");
    const KeysPage page = KeysPage::load(keys / "keys_page.txt");
    const PupImages pup = unpack_pup_to_memory(firmware / "PSP2UPDAT.PUP", KeyStore::load_sceutils_dir(keys));
    CHECK(pup.report.failures.empty());
    struct Row {
        std::uint32_t board, version;
        std::size_t blocks;
        bool operator==(const Row&) const = default;
    };
    std::vector<Row> seen;
    for (const Bytes& package : pup.syscon_updates) {
        const SysconUpdateHeader h = syscon_update_header(package);
        const SysconUpdate u = decrypt_syscon_update(package, page.syscon_update_key(h.hardware_info));
        std::printf("  board 0x%08x version 0x%08x blocks %zu\n", h.hardware_info, h.version, u.blocks.size());
        seen.push_back({h.hardware_info, h.version, u.blocks.size()});
        const Bytes image = syscon_flash_image(u);
        CHECK(h.firmware_type == 1 && image.size() == kSysconFlashSize);
        if (h.hardware_info != kSysconBoard)
            continue;
        for (std::uint32_t b = 0; b < 0x100; b++)
            CHECK((u.blocks.count(b) == 1) == (b <= 0x03 || (b >= 0x30 && b <= 0xBB) || b == 0xEE));
        for (std::size_t n = 0; n < 64; n++)
            CHECK(u.blocks.count(rd16(image, 2 * n) / 0x400u) == 1);
        CHECK(rd16(image, 0) >= 0xC000);
    }
    CHECK(seen == (std::vector<Row>{{0x00102603, 0x01000306, 146},
                                    {0x00415200, 0x0100060D, 145},
                                    {0x00416000, 0x0100060D, 145},
                                    {0x00601000, 0x0100060B, 144}}));
}

}  // namespace

void register_syscon_update_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["syscon_update_decrypts"] = syscon_update_decrypts;
    tests["syscon_update_wrong_key"] = syscon_update_wrong_key;
    tests["syscon_update_bad_layout"] = syscon_update_bad_layout;
    tests["syscon_flash_image_built"] = syscon_flash_image_built;
    tests["syscon_update_real"] = syscon_update_real;
}
