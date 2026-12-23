// The GPU, an SGX543MP4+: its registers, and what the driver sees of the program that its
// shader cores run for it, the microkernel. That program does not run: its commands are
// answered as it answers them. docs/hardware/gpu.md, STANDINS row 103.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/gpu_queues.h"
#include "hw/gpu/renderer.h"

namespace vitaemu {

class Sgx : public Device {  // 0xE8400000, size 0x20000
public:
    // bus is the memory; now is the machine's clock.
    Sgx(Bus& bus, Diagnostics& diag, std::function<Picoseconds()> now);

    const char* name() const override { return "gpu"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    std::function<void(bool level)> on_interrupt;

    // Pictures may be drawn on another thread while the machine goes on, which it cannot tell
    // (Renderer::apart). frame(): the display begins a new one. What went wrong with a picture
    // stops the machine at the second frame() after it, or at finish(), which waits for all.
    void draw_apart(bool on) { renderer_.apart(on); }
    void frame();
    void finish();

private:
    void start();
    void kick();
    void command(std::uint32_t function, const std::array<std::uint32_t, 8>& words);
    void misc_info(std::uint32_t at);
    void tell_host();
    void update();
    GpuMemory microkernel_memory();
    CodeBases code_bases();
    std::uint32_t& reg(Addr offset);

    Bus& bus_;
    Diagnostics& diag_;
    std::function<Picoseconds()> now_;
    GpuQueues queues_;
    Renderer renderer_;
    std::map<Addr, std::uint32_t> regs_;
    bool running_ = false;
    std::uint32_t control_ = 0;  // where the block that the driver made for the microkernel is
};

}  // namespace vitaemu
