#include "console/registry.h"

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

#include "crypto/crypto.h"

namespace vitaemu {
namespace {

constexpr std::size_t kIndexHeader = 0xBC, kHashAt = 8, kHashSize = 20;
constexpr std::size_t kRecord = 60, kRecords = 1024, kBlock = 512, kLine = 32;
constexpr std::uint32_t kRecordMark = 0x020C'F2B8;
constexpr std::uint16_t kNone = 0xFFFF;
constexpr std::size_t kMostBlocks = 7;  // in a record
constexpr std::size_t kSumAt = 14;      // in a category's first block

struct Record {
    std::uint16_t parent;
    std::string name;
    std::vector<std::size_t> blocks;
};

std::string name_at(ByteSpan data, std::size_t at, std::size_t most) {
    const std::string_view all = text_in(sub(data, at, most));
    return std::string(all.substr(0, all.find('\0')));
}

// SHA-1 of the whole category with nothing in the sum's place; each byte is five of the hash's, one after the other.
std::array<std::uint8_t, 4> sum_of(Bytes category) {
    std::fill_n(category.begin() + kSumAt, 4, std::uint8_t{0});
    const Bytes hash = sha1(category);
    std::array<std::uint8_t, 4> sum{};
    for (std::size_t i = 0; i < hash.size(); i++)
        sum[i / 5] ^= hash[i];
    return sum;
}

constexpr int kConnections = 30;
constexpr std::uint32_t kEthernet = 1;  // "device"; 0 is Wi-Fi

std::string connection(int number) {
    return std::string("/CONFIG/NET/") + (number < 10 ? "0" : "") + std::to_string(number) + "/COMMON";
}

bool is_wired(const Registry& registry, const std::string& at) {
    return registry.has(at) && registry.number(at, "conf_flag") && registry.number(at, "device") == kEthernet;
}

}  // namespace

Registry::Registry(ByteSpan index, Bytes data) : data_(std::move(data)) {
    if (index.size() != kIndexHeader + kRecords * kRecord || text_in(index.subspan(1, 3)) != "IRF")
        throw FormatError("this is not a registry's index");
    Bytes hashed(index.begin(), index.end());
    std::fill_n(hashed.begin() + kHashAt, kHashSize, std::uint8_t{0});
    if (!std::ranges::equal(sha1(hashed), index.subspan(kHashAt, kHashSize)))
        throw FormatError("the registry's index does not match its own hash");

    std::map<std::uint16_t, Record> records;
    for (std::size_t i = 0; i < kRecords; i++) {
        const ByteSpan record = index.subspan(kIndexHeader + i * kRecord, kRecord);
        if (rd32(record, 0) != kRecordMark)
            continue;
        const std::size_t count = rd16(record, 12);
        if (!count || count > kMostBlocks)
            throw FormatError("the registry has a category without a place");
        Record one{rd16(record, 4), name_at(record, 14, 28), {}};
        for (std::size_t block = 0; block < count; block++) {
            const std::size_t at = rd16(record, 44 + block * 2) * kBlock;
            sub(data_, at, kBlock);
            one.blocks.push_back(at);
        }
        records.emplace(static_cast<std::uint16_t>(i), std::move(one));
    }
    for (const auto& [number, record] : records) {
        std::string path = "/" + record.name;
        std::size_t depth = 0;
        for (std::uint16_t up = record.parent; up != kNone; up = records.at(up).parent) {
            if (!records.contains(up) || ++depth > kRecords)
                throw FormatError("the registry has a category that belongs nowhere");
            path.insert(0, "/" + records.at(up).name);
        }
        const Bytes category = read(record.blocks);
        if (!std::ranges::equal(sum_of(category), ByteSpan(category).subspan(kSumAt, 4)))
            throw FormatError("the registry's check sum of " + path + " is wrong");
        categories_.emplace(std::move(path), record.blocks);
    }
}

const Registry::Blocks& Registry::blocks(const std::string& category) const {
    const auto found = categories_.find(category);
    if (found == categories_.end())
        throw std::invalid_argument("the registry has no " + category);
    return found->second;
}

Bytes Registry::read(const Blocks& blocks) const {
    Bytes all;
    for (const std::size_t at : blocks) {
        all.insert(all.end(), data_.begin() + static_cast<std::ptrdiff_t>(at),
                   data_.begin() + static_cast<std::ptrdiff_t>(at + kBlock));
    }
    return all;
}

void Registry::write(const Blocks& blocks, Bytes category) {
    std::ranges::copy(sum_of(category), category.begin() + kSumAt);
    for (std::size_t i = 0; i < blocks.size(); i++) {
        std::copy_n(category.begin() + static_cast<std::ptrdiff_t>(i * kBlock), kBlock,
                    data_.begin() + static_cast<std::ptrdiff_t>(blocks[i]));
    }
}

// A key's line: its kind, its name (27), and a number, or a text's size, its lines and the first of them.
std::size_t Registry::find(ByteSpan category, const std::string& key, Kind kind) {
    for (std::size_t at = kLine; at < category.size(); at += kLine) {
        if (category[at] == static_cast<std::uint8_t>(kind) && name_at(category, at + 1, 27) == key)
            return at;
    }
    throw std::invalid_argument("the registry has no key " + key + " of that kind");
}

std::uint32_t Registry::number(const std::string& category, const std::string& key) const {
    const Bytes all = read(blocks(category));
    return rd32(all, find(all, key, Kind::Number) + 28);
}

std::string Registry::text(const std::string& category, const std::string& key) const {
    const Bytes all = read(blocks(category));
    const std::size_t at = find(all, key, Kind::Text);
    return name_at(all, all[at + 31] * kLine, rd16(all, at + 28));
}

void Registry::set_number(const std::string& category, const std::string& key, std::uint32_t value) {
    Bytes all = read(blocks(category));
    wr32(all, find(all, key, Kind::Number) + 28, value);
    write(blocks(category), std::move(all));
}

void Registry::set_text(const std::string& category, const std::string& key, const std::string& value) {
    Bytes all = read(blocks(category));
    const std::size_t at = find(all, key, Kind::Text);
    const std::size_t first = all[at + 31] * kLine;
    const std::size_t size = rd16(all, at + 28);
    sub(all, first, size);
    if (value.size() >= size)
        throw std::invalid_argument("\"" + value + "\" is too long for the registry's " + key);
    const auto place = all.begin() + static_cast<std::ptrdiff_t>(first);
    std::fill_n(place, size, std::uint8_t{0});
    std::ranges::copy(value, place);
    write(blocks(category), std::move(all));
}

bool save_wired_connection(Registry& registry) {
    std::optional<std::string> free;
    for (int i = 1; i <= kConnections; i++) {
        const std::string at = connection(i);
        if (is_wired(registry, at))
            return false;
        if (!free && registry.has(at) && !registry.number(at, "conf_flag"))
            free = at;
    }
    if (!free)
        throw std::runtime_error("this console has no place left for a connection: delete one in Settings");
    registry.set_text(*free, "conf_name", "USB Ethernet");
    registry.set_number(*free, "conf_type", 0);
    registry.set_number(*free, "device", kEthernet);
    registry.set_number(*free, "enable_auto_connect", 1);
    registry.set_number(*free, "conf_flag", 1);
    return true;
}

bool forget_wired_connection(Registry& registry) {
    bool changed = false;
    for (int i = 1; i <= kConnections; i++) {
        const std::string at = connection(i);
        if (!is_wired(registry, at))
            continue;
        registry.set_text(at, "conf_name", "");
        registry.set_number(at, "device", 0);
        registry.set_number(at, "conf_flag", 0);
        changed = true;
    }
    return changed;
}

}  // namespace vitaemu
