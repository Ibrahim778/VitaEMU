// The motion chip's processor with memories, a device and a small program: for tests_cortexm.cpp and
// tests_cortexm_runs.cpp.
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cortexm_asm.h"
#include "cpu/cortexm/cortex_m3.h"
#include "test_util.h"

namespace vitaemu::cm3rig {
using namespace cm3asm;

constexpr std::uint32_t kFlash = 0x08000000, kRam = 0x20000000, kStack = 0x20005000, kDevice = 0x40000000;
constexpr std::uint32_t kMain = 0x08000200, kHandlers = 0x08000800, kData = 0x20000100;
constexpr std::uint32_t kN = 8, kZ = 4, kC = 2, kV = 1;

// Words of storage, but for: a write at 0xF00 raises the line it names, at 0xF04 lowers it, at
// 0xF08 does both at once.
struct TestDevice : Device {
    CortexM3* cpu = nullptr;
    std::array<std::uint32_t, 64> words{};
    std::vector<std::string> log;
    bool end_on_write = false;
    const char* name() const override { return "test device"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        if (offset >= 4 * words.size())
            throw UnmappedOffset("test device", offset);
        log.push_back("r" + std::to_string(offset) + "/" + std::to_string(size));
        return words[offset / 4] >> (8 * (offset & 3)) & (0xFFFFFFFFu >> (32 - 8 * size));
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        if (offset == 0xF00) {
            cpu->set_irq(value, true);
            return;
        }
        if (offset == 0xF04) {
            cpu->set_irq(value, false);
            return;
        }
        if (offset == 0xF08) {
            cpu->set_irq(value, true);
            cpu->set_irq(value, false);
            return;
        }
        if (offset >= 4 * words.size())
            throw UnmappedOffset("test device", offset);
        log.push_back("w" + std::to_string(offset) + "/" + std::to_string(size));
        const std::uint32_t mask = (0xFFFFFFFFu >> (32 - 8 * size)) << (8 * (offset & 3));
        words[offset / 4] = (words[offset / 4] & ~mask) | ((value << (8 * (offset & 3))) & mask);
        if (end_on_write)
            cpu->end_run();
    }
};

// Sees the writes a program makes to the flash.
struct FlashWrites : Device {
    std::vector<std::array<std::uint32_t, 3>> seen;
    const char* name() const override { return "flash writes"; }
    std::uint32_t read(Addr offset, unsigned /*size*/) override { throw UnmappedOffset("flash writes", offset); }
    void write(Addr offset, unsigned size, std::uint32_t value) override { seen.push_back({offset, size, value}); }
};

struct Rig {
    Bytes flash = Bytes(0x10000), ram = Bytes(0x5000);
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<TestDevice> dev = std::make_shared<TestDevice>();
    std::shared_ptr<FlashWrites> programmed = std::make_shared<FlashWrites>();
    CortexM3 cpu{{kFlash, flash}, {kRam, ram}, bus, diag};

    Rig() {
        dev->cpu = &cpu;
        bus.map_device(kDevice, 0x1000, dev);
        bus.map_device(kFlash, 0x10000, programmed);
        bus.set_observer(&diag);
        vector(0, kStack);
        vector(1, kMain | 1);
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig() = default;

    void vector(unsigned n, std::uint32_t value) { put32(flash, 4 * n, value); }
    static void put32(Bytes& to, std::size_t at, std::uint32_t v) {
        for (unsigned k = 0; k < 4; k++)
            to.at(at + k) = static_cast<std::uint8_t>(v >> (8 * k));
    }
    void load(const Asm& a) {
        const std::vector<std::uint8_t> code = a.bytes();
        const bool in_ram = a.base >= kRam;
        put(in_ram ? ram : flash, a.base - (in_ram ? kRam : kFlash), code);
        if (!in_ram)
            cpu.flash_changed(a.base, static_cast<std::uint32_t>(code.size()));
    }
    // The handler of exception n, at its own place.
    template <typename F>
    void handler(unsigned n, const F& body) {
        Asm a(kHandlers + 0x80 * n);
        vector(n, a.base | 1);
        body(a);
        load(a);
    }
    template <typename F>
    void main(const F& body) {
        Asm a(kMain);
        body(a);
        load(a);
        cpu.start(kFlash);
    }
    std::uint32_t mem32(std::uint32_t address) const {
        std::uint32_t v = 0;
        for (unsigned k = 0; k < 4; k++)
            v |= std::uint32_t{ram.at(address - kRam + k)} << (8 * k);
        return v;
    }
    void poke(std::uint32_t address, std::uint32_t v) { put32(ram, address - kRam, v); }
    std::uint32_t r(unsigned n) const { return cpu.reg(n); }
    std::uint32_t nzcv() const { return cpu.xpsr() >> 28; }
    RunResult run(std::uint64_t cycles = 100000) {
        const RunResult result = cpu.run(cycles);
        if (diag.stopped()) {
            throw TestFailure("stopped at " + std::to_string(diag.report().pc) + ": " + diag.report().kind + ": " +
                              diag.report().detail);
        }
        return result;
    }
    void halt() { CHECK(run().reason == StopReason::Sleep); }
    void step(unsigned n = 1) {
        for (unsigned k = 0; k < n; k++)
            run(1);
    }
};

}  // namespace vitaemu::cm3rig
