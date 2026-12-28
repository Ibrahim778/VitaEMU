// The settings a console keeps in vd0:registry, as the PSP did: system.ireg names the categories and
// says where each is, system.dreg holds them in blocks of 512 bytes. docs/hardware/network.md, "A saved connection".
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

class Registry {
public:
    // The two files. FormatError if one is no registry, or a category's check sum is wrong.
    Registry(ByteSpan index, Bytes data);

    bool has(const std::string& category) const { return categories_.contains(category); }
    // "/CONFIG/NET/01/COMMON", "device". std::invalid_argument if there is no such key of that kind, or if the
    // text does not fit.
    std::uint32_t number(const std::string& category, const std::string& key) const;
    std::string text(const std::string& category, const std::string& key) const;
    void set_number(const std::string& category, const std::string& key, std::uint32_t value);
    void set_text(const std::string& category, const std::string& key, const std::string& value);

    const Bytes& data() const { return data_; }  // system.dreg; the index never changes here

private:
    using Blocks = std::vector<std::size_t>;  // where each begins in the data
    enum class Kind : std::uint8_t { Number = 2, Text = 3 };

    const Blocks& blocks(const std::string& category) const;
    Bytes read(const Blocks& blocks) const;
    void write(const Blocks& blocks, Bytes category);
    static std::size_t find(ByteSpan category, const std::string& key, Kind kind);

    std::map<std::string, Blocks> categories_;
    Bytes data_;
};

// The connection over a USB network adapter, which Settings offers only on a kit in development mode. True if
// that changed anything. std::runtime_error if it is to be saved and all places for connections are taken.
bool save_wired_connection(Registry& registry);
bool forget_wired_connection(Registry& registry);

}  // namespace vitaemu
