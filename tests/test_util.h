// Shared by the test files.
#pragma once

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>

#include "common/bytes.h"
#include "test_registry.h"

namespace vitaemu {

struct TestFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct TestSkip : std::runtime_error {
    using std::runtime_error::runtime_error;
};

#define CHECK(cond)                                                                                 \
    do {                                                                                            \
        if (!(cond))                                                                                \
            throw TestFailure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " #cond); \
    } while (0)

template <typename E, typename F>
bool throws(const F& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    }
    return false;
}

inline Bytes hex(std::string_view s) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(std::string(s.substr(i, 2)), nullptr, 16)));
    return out;
}

inline void put(Bytes& out, std::size_t off, ByteSpan data) {
    if (out.size() < off + data.size())
        out.resize(off + data.size());
    std::memcpy(out.data() + off, data.data(), data.size());
}

// Bytes for the chip at `address` (7 bits) on one of a VitaMachine's I2C buses, up to the microsecond in which
// the transfer is over.
template <typename Machine>
void i2c_write(Machine& m, unsigned bus, unsigned address, std::initializer_list<unsigned> bytes) {
    const std::uint32_t at = 0xE0500000 + 0x10000 * bus;
    const auto command = [&](std::uint32_t what, std::uint32_t done) {
        CHECK(m.arm_bus.write(at + 0x28, 4, 0xF) && m.arm_bus.write(at + 0x14, 4, what));
        std::uint32_t busy = 1;
        std::uint32_t status = 0;
        for (unsigned n = 0; n < 10'000 && busy; n++) {
            m.scheduler.advance(1'000'000);
            CHECK(m.arm_bus.read(at + 0x1C, 4, busy));
        }
        CHECK(!busy && m.arm_bus.read(at + 0x28, 4, status) && status == done);
    };
    CHECK(m.arm_bus.write(at + 0x10, 4, address));
    for (const unsigned byte : bytes)
        CHECK(m.arm_bus.write(at, 4, byte));
    command(static_cast<std::uint32_t>(bytes.size()) << 8 | 0x02, 1);
    command(0x04, 4);
}

inline std::filesystem::path scratch_dir(const std::string& name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("vitaemu_test_" + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

inline std::string env_or_skip(const char* name) {
    const char* value = std::getenv(name);
    if (!value || !*value)
        throw TestSkip(std::string(name) + " is not set");
    return value;
}

}  // namespace vitaemu
