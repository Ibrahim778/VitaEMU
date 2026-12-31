// The VIP's start code scanner, registers 9000-9011 of its first core.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace vitaemu {

class VipScanner {
public:
    // The local RAM the scanner sees, stored as the cores' RAM is (the core's byte at o is
    // window[o ^ 7]): bank 0's 8 KB from 0x2000, which the first firmware uses, and bank 1's 1 KB
    // from 0x1600, the second's. Bit 16 of a register's place chooses, and the place is taken
    // modulo the window's size, a power of two. `finished` raises interrupt 12 and may be empty.
    VipScanner(std::span<std::uint8_t> bank0, std::span<std::uint8_t> bank1, std::function<void()> finished);

    std::uint32_t read(unsigned reg) const;
    void write(unsigned reg, std::uint32_t value);
    void reset();

private:
    void run();
    std::uint32_t next(std::uint32_t place) const;
    void see(std::uint8_t byte);  // into the match so far
    std::span<std::uint8_t> window(std::uint32_t place) const { return window_[place >> 16 & 1]; }
    std::uint32_t mask(std::uint32_t place) const { return static_cast<std::uint32_t>(window(place).size() - 1); }
    std::uint8_t& at(std::uint32_t place) { return window(place)[(place & mask(place)) ^ 7]; }

    std::array<std::span<std::uint8_t>, 2> window_;
    std::function<void()> finished_;

    std::uint32_t enable_ = 0, mode_ = 0, read_ = 0, end_ = 0, write_ = 0;
    std::uint32_t stop_after_ = 0, pattern_ = 0, pattern_mask_ = 0, status_ = 0;
    std::uint32_t config_ = 0;  // register 9011 but for the match's bits
    unsigned zeros_ = 0;        // zero bytes just behind, 2 at most
    bool prefix_ = false;       // 00 00 01 is behind, the byte after it is not (modes 5 and 7)
};

}  // namespace vitaemu
