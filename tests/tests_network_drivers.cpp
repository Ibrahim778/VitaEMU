// A shop console's drivers for the USB network adapters, made to stay. docs/STANDINS.md, 406.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "common/bytes.h"
#include "machine/network_drivers.h"
#include "test_util.h"

namespace vitaemu {

namespace {

// From `mov r5, r0` to the jump: laid out as in 3.74, with calls that go somewhere else.
const Bytes kSmsc = {0x05, 0x46, 0x11, 0xF0, 0x22, 0xEB, 0x10, 0xB1, 0x15, 0xF0, 0x80, 0x03, 0x56, 0xD0};
const Bytes kRealtek = {0x05, 0x46, 0x33, 0xF0, 0x44, 0xEA, 0x18, 0xB1, 0x55, 0xF0, 0x66, 0xEA, 0x00, 0x28, 0x5D, 0xD1};

void put(Bytes& memory, std::size_t at, const Bytes& code) {
    std::ranges::copy(code, memory.begin() + static_cast<std::ptrdiff_t>(at));
}

TEST(network_drivers_stay) {
    Bytes memory(0x3000, 0xFF);
    put(memory, 0x102, kSmsc);  // the kernel's package, and the module made of it
    put(memory, 0x1000, kSmsc);
    put(memory, 0x2000, kRealtek);
    put(memory, memory.size() - kRealtek.size(), kRealtek);
    const Bytes before = memory;
    const std::vector<std::size_t> changed = let_network_drivers_stay(memory);
    CHECK((changed == std::vector<std::size_t>{0x10E, 0x100C, 0x200E, 0x2FFE}));
    for (std::size_t at = 0; at < memory.size(); at += 2) {
        const bool jump = std::ranges::find(changed, at) != changed.end();
        CHECK(rd16(memory, at) == (jump ? 0xBF00 : rd16(before, at)));
    }
    const Bytes after = memory;
    CHECK(let_network_drivers_stay(memory).empty() && memory == after);
}

TEST(network_drivers_other_code) {
    // Any byte that counts is another, or the code is cut off, or at an odd address: it is left alone.
    for (const Bytes& code : {kSmsc, kRealtek}) {
        for (std::size_t i = 0; i < code.size(); i++) {
            const bool call = (i >= 2 && i < 6) || (code.size() == 16 && i >= 8 && i < 12);
            Bytes memory(0x40, 0xFF);
            put(memory, 0x10, code);
            memory[0x10 + i] ^= 0x01;
            const Bytes kept = memory;
            CHECK(let_network_drivers_stay(memory).empty() != call && (memory == kept) != call);
        }
        Bytes cut(code.begin(), code.end() - 1);
        CHECK(let_network_drivers_stay(cut).empty());
        Bytes odd(0x40, 0xFF);
        put(odd, 0x11, code);
        CHECK(let_network_drivers_stay(odd).empty());
    }
    CHECK(let_network_drivers_stay({}).empty());
}

}  // namespace
}  // namespace vitaemu
