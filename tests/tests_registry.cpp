// The console's settings in vd0:registry, and the connection that vitaemu-fw wired saves. docs/hardware/network.md.
#include <algorithm>
#include <cstdint>
#include <string>

#include "common/bytes.h"
#include "console/registry.h"
#include "crypto/crypto.h"
#include "test_util.h"

namespace vitaemu {

namespace {

struct Files {
    Bytes index, data;
    std::uint32_t left_over = 0x020C'F2B8;  // an address in the firmware's memory that it writes along with each record
};

// The check sum by the book, for a category of `count` blocks one behind the other.
void seal(Files& files, std::size_t block, std::size_t count) {
    Bytes all(files.data.begin() + static_cast<std::ptrdiff_t>(block * 512),
              files.data.begin() + static_cast<std::ptrdiff_t>((block + count) * 512));
    std::fill_n(all.begin() + 14, 4, std::uint8_t{0});
    const Bytes hash = sha1(all);
    for (std::size_t i = 0; i < 4; i++) {
        std::uint8_t sum = 0;
        for (std::size_t j = 0; j < 5; j++)
            sum ^= hash[i * 5 + j];
        files.data[block * 512 + 14 + i] = sum;
    }
}

void seal_index(Files& files) {
    std::fill_n(files.index.begin() + 8, 20, std::uint8_t{0});
    std::ranges::copy(sha1(files.index), files.index.begin() + 8);
}

void add(Files& files, std::uint16_t number, std::uint16_t parent, const std::string& name, std::uint16_t block,
         std::uint16_t count = 1) {
    const std::size_t at = 0xBC + number * std::size_t{60};
    wr32(files.index, at, files.left_over);
    wr16(files.index, at + 4, parent);
    wr16(files.index, at + 6, number);
    wr16(files.index, at + 12, count);
    std::ranges::copy(name, files.index.begin() + static_cast<std::ptrdiff_t>(at + 14));
    for (std::uint16_t i = 0; i < count; i++)
        wr16(files.index, at + 44 + i * std::size_t{2}, static_cast<std::uint16_t>(block + i));
}

void key(Files& files, std::size_t at, std::uint8_t kind, const std::string& name, std::uint32_t value) {
    files.data[at] = kind;
    std::ranges::copy(name, files.data.begin() + static_cast<std::ptrdiff_t>(at + 1));
    wr32(files.data, at + 28, value);
}

// A registry with room for `connections` of them, as the firmware makes it: all empty.
Files registry_files(int connections, std::uint32_t left_over = 0x020C'F2B8) {
    Files files{Bytes(0xBC + 1024 * 60, 0), Bytes(64 * 512, 0), left_over};
    std::ranges::copy(std::string("IRF"), files.index.begin() + 1);
    for (std::size_t i = 0; i < 1024; i++)
        wr16(files.index, 0xBC + i * 60 + 6, 0xFFFF);  // nobody's
    add(files, 700, 0xFFFF, "CONFIG", 0, 2);           // a parent may stand behind its children
    add(files, 5, 700, "NET", 2);
    seal(files, 0, 2);
    seal(files, 2, 1);
    for (int i = 1; i <= connections; i++) {
        const auto place = static_cast<std::uint16_t>(3 + i);
        const auto number = static_cast<std::uint16_t>(10 + i * 2);
        const std::string name = (i < 10 ? "0" : "") + std::to_string(i);
        add(files, number, 5, name, 2);
        wr16(files.index, 0xBC + number * std::size_t{60} + 6, static_cast<std::uint8_t>(name[0]));  // not its own
        add(files, static_cast<std::uint16_t>(number + 1), number, "COMMON", place);
        const std::size_t at = place * std::size_t{512};
        key(files, at + 32, 2, "conf_flag", 0);
        key(files, at + 64, 2, "conf_type", 0);
        key(files, at + 96, 3, "conf_name", 65 | 3 << 16 | 13U << 24);
        key(files, at + 128, 2, "enable_auto_connect", 1);
        key(files, at + 160, 2, "device", 0);
        seal(files, place, 1);
    }
    seal_index(files);
    return files;
}

TEST(registry_reads_and_writes) {
    const Files files = registry_files(2);
    Registry registry(files.index, files.data);
    const std::string at = "/CONFIG/NET/02/COMMON";
    CHECK(registry.has(at) && registry.has("/CONFIG") && !registry.has("/CONFIG/NET/03/COMMON"));
    CHECK(registry.number(at, "enable_auto_connect") == 1 && registry.text(at, "conf_name").empty());
    registry.set_number(at, "device", 0x1234'5678);
    registry.set_text(at, "conf_name", std::string(64, 'x'));
    CHECK(throws<std::invalid_argument>([&] { registry.set_text(at, "conf_name", std::string(65, 'x')); }));
    CHECK(throws<std::invalid_argument>([&] { registry.set_number(at, "conf_name", 1); }));
    CHECK(throws<std::invalid_argument>([&] { registry.number(at, "nothing"); }));
    CHECK(throws<std::invalid_argument>([&] { registry.number("/CONFIG/NET/03/COMMON", "device"); }));
    const Registry again(files.index, registry.data());  // its sums are right
    CHECK(again.number(at, "device") == 0x1234'5678 && again.text(at, "conf_name") == std::string(64, 'x'));
    CHECK(again.number("/CONFIG/NET/01/COMMON", "device") == 0);
}

// What the firmware leaves in front of a record is another one on each console.
TEST(registry_of_any_console) {
    for (const std::uint32_t left_over : {0x01FB'F2B8U, 0x0207'F2B8U, 0U}) {
        const Files files = registry_files(1, left_over);
        Registry registry(files.index, files.data);
        CHECK(registry.has("/CONFIG/NET/01/COMMON") && !registry.has("/CONFIG/NET/02/COMMON"));
        CHECK(save_wired_connection(registry));
    }
}

TEST(registry_refuses_damage) {
    Files files = registry_files(1);
    files.data[4 * 512 + 188]++;  // the value of "device"
    CHECK(throws<FormatError>([&] { Registry r(files.index, files.data); }));
    files = registry_files(1);
    files.index[0xBC + 5 * 60 + 14]++;
    CHECK(throws<FormatError>([&] { Registry r(files.index, files.data); }));
    files = registry_files(1);
    CHECK(throws<FormatError>([&] { Registry r(ByteSpan(files.index).first(100), files.data); }));
    CHECK(throws<FormatError>([&] { Registry r(files.index, Bytes(512, 0)); }));  // blocks that are not there
    add(files, 5, 999, "NET", 2);
    seal_index(files);
    CHECK(throws<FormatError>([&] { Registry r(files.index, files.data); }));  // its parent is not there
    add(files, 5, 5, "NET", 2);
    seal_index(files);
    CHECK(throws<FormatError>([&] { Registry r(files.index, files.data); }));  // its own parent
}

TEST(registry_wired_connection) {
    const Files files = registry_files(2);
    Registry registry(files.index, files.data);
    const std::string first = "/CONFIG/NET/01/COMMON";
    const std::string second = "/CONFIG/NET/02/COMMON";
    CHECK(!forget_wired_connection(registry) && registry.data() == files.data);
    CHECK(save_wired_connection(registry));
    CHECK(registry.number(first, "conf_flag") == 1 && registry.number(first, "device") == 1);
    CHECK(registry.text(first, "conf_name") == "USB Ethernet" && registry.number(second, "conf_flag") == 0);
    const Bytes saved = registry.data();
    CHECK(!save_wired_connection(registry) && registry.data() == saved);  // once is enough
    CHECK(forget_wired_connection(registry) && registry.data() == files.data);

    registry.set_number(first, "conf_flag", 1);  // someone's Wi-Fi stays as it is
    CHECK(save_wired_connection(registry) && registry.number(first, "device") == 0);
    CHECK(registry.number(second, "device") == 1);
    CHECK(forget_wired_connection(registry) && registry.number(first, "conf_flag") == 1);
    registry.set_number(second, "conf_flag", 1);
    CHECK(throws<std::runtime_error>([&] { save_wired_connection(registry); }));  // no place left
}

}  // namespace
}  // namespace vitaemu
