// One instruction of the 78K0R with all it may change, and a small machine to run it on.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/rl78/k0r.h"
#include "test_util.h"

namespace vitaemu {

struct K0rState {
    std::array<std::uint8_t, 8> r{};  // bank 0, in memory order: X A C B E D L H
    std::uint8_t psw = 0, es = 0, cs = 0;
    std::uint16_t sp = 0;
    std::uint32_t pc = 0;
    std::map<std::uint32_t, std::uint8_t> mem;  // RAM, flash, or registers of the rig's device

    std::uint8_t &x = r[0], &a = r[1], &c = r[2], &b = r[3];
    std::uint16_t rp(unsigned n) const {
        return static_cast<std::uint16_t>(r[2 * n] | r[2 * n + 1] << 8);
    }  // AX BC DE HL
    void rp(unsigned n, unsigned value) {
        r[2 * n] = static_cast<std::uint8_t>(value);
        r[2 * n + 1] = static_cast<std::uint8_t>(value >> 8);
    }
    void word(std::uint32_t addr, unsigned value) {
        mem[addr] = static_cast<std::uint8_t>(value);
        mem[addr + 1] = static_cast<std::uint8_t>(value >> 8);
    }
    void flags(bool z, bool ac, bool cy) {
        psw = static_cast<std::uint8_t>((psw & ~0x51) | (z ? 0x40 : 0) | (ac ? 0x10 : 0) | (cy ? 1 : 0));
    }
    void cy(bool on) { psw = static_cast<std::uint8_t>((psw & ~1) | (on ? 1 : 0)); }
    K0rState() = default;
    K0rState(const K0rState& o) : r(o.r), psw(o.psw), es(o.es), cs(o.cs), sp(o.sp), pc(o.pc), mem(o.mem) {}
    K0rState& operator=(const K0rState&) = delete;  // x, a, c and b are names into r
    K0rState(K0rState&&) = delete;
    K0rState& operator=(K0rState&&) = delete;
    ~K0rState() = default;
};

struct K0rCase {
    std::string text;                              // as the table has it
    Bytes code;                                    // at 0x02000
    std::function<void(K0rState&)> before, after;  // pc is behind the code unless `after` sets it
    unsigned clocks = 1;
    bool keeps_flags = false;  // Z, AC and CY stay, whatever they were
};

std::vector<K0rCase> transfer_cases(), arithmetic_cases(), bit_cases(), flow_cases();

// Runs the case, then again with Z, AC and CY set if it keeps them, with the ES: prefix
// in front if the table allows it, and behind an SKC that skips it. Throws TestFailure for any difference in
// registers, flags, clocks, RAM or device registers.
void run_case(const K0rCase& c);

struct K0rAccess {
    std::uint32_t addr;
    unsigned size;
    bool write;
    bool operator==(const K0rAccess&) const = default;
};

// 256 KiB of flash, 12 KiB of RAM, and registers at 0xF0000-0xF00FF and 0xFFF10-0xFFFFF
// that keep what is written.
struct K0rRig {
    Bytes flash = Bytes(K0rCpu::kFlashSize), ram = Bytes(K0rCpu::kRamSize);
    std::map<std::uint32_t, std::uint8_t> regs;
    std::vector<K0rAccess> log;
    Bus bus;
    Diagnostics diag;
    K0rCpu cpu{flash, ram, bus, diag};

    K0rRig();
    K0rRig(const K0rRig&) = delete;
    K0rRig& operator=(const K0rRig&) = delete;
    K0rRig(K0rRig&&) = delete;
    K0rRig& operator=(K0rRig&&) = delete;
    ~K0rRig() = default;
    std::uint8_t& at(std::uint32_t addr);  // storage behind an address
    void code(std::uint32_t addr, ByteSpan bytes) { put(flash, addr, bytes); }
    void rp(unsigned n, unsigned value) {
        cpu.set_reg(2 * n, static_cast<std::uint8_t>(value));
        cpu.set_reg(2 * n + 1, static_cast<std::uint8_t>(value >> 8));
    }
    // One instruction from 0x02000.
    RunResult step(const char* bytes);
};

}  // namespace vitaemu
