// The VIP's start code scanner, registers 9000-9011 of its first core.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace vitaemu {

class VipScanner {
public:
    // `window`: the local RAM the scanner sees, stored as the cores' RAM is (the core's byte at
    // o is window[o ^ 7]). Its size is a power of two; a register's place p is window offset
    // (p - base) modulo that. fw1: bank 0's 8 KB from 0x2000, base 0. fw2: bank 1's 1 KB from
    // 0x1600, base 0x10000. `finished` raises interrupt 12 and may be empty.
    VipScanner(std::span<std::uint8_t> window, std::function<void()> finished, std::uint32_t base = 0);

    std::uint32_t read(unsigned reg);
    void write(unsigned reg, std::uint32_t value);
    void reset();

private:
    void run();
    std::uint32_t next(std::uint32_t place) const;
    void see(std::uint8_t byte);  // into the match so far
    void catch_up();              // the bytes the core took itself after a find
    std::uint8_t& at(std::uint32_t place) { return window_[((place - base_) & mask_) ^ 7]; }

    std::span<std::uint8_t> window_;
    std::function<void()> finished_;
    std::uint32_t base_, mask_;

    std::uint32_t enable_ = 0, mode_ = 0, read_ = 0, end_ = 0, write_ = 0;
    std::uint32_t stop_after_ = 0, pattern_ = 0, pattern_mask_ = 0, status_ = 0;
    std::uint32_t config_ = 0;  // register 9011 but for the match's bits
    unsigned zeros_ = 0;        // zero bytes just behind, 2 at most
    bool prefix_ = false;       // 00 00 01 is behind, the byte after it is not (modes 5 and 7)
    bool found_ = false;        // the last run stopped at a find, at stopped_
    std::uint32_t stopped_ = 0;
};

}  // namespace vitaemu
