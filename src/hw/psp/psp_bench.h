// A test bench for the PSP hardware: our own plain ELF is put into main memory, the core is set
// going at its entry, and the ARM's part is played as far as the picture needs it (the banks and
// the LCD DMA). No kernel and no Sony code run here, and no real Vita starts a program so.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/display/picture.h"
#include "hw/psp/kermit.h"

namespace vitaemu {

class PspBench {
public:
    static constexpr unsigned kWidth = 480, kHeight = 272;
    // The end of main memory as the core sees it, less a little: where its stack starts.
    static constexpr std::uint32_t kStack = 0x8BFFF000;

    PspBench();
    ~PspBench() = default;
    PspBench(const PspBench&) = delete;
    PspBench& operator=(const PspBench&) = delete;
    PspBench(PspBench&&) = delete;
    PspBench& operator=(PspBench&&) = delete;

    // A 32-bit little-endian MIPS executable whose segments lie in main memory (by their
    // virtual addresses). Then the core starts at its entry, in kernel mode with all three
    // coprocessors usable and interrupts off. std::runtime_error for anything else.
    void load(ByteSpan elf);
    void run(Picoseconds time) { kermit_->run(time); }

    Picoseconds now() const { return scheduler_.now(); }
    Kermit& kermit() { return *kermit_; }
    const Diagnostics& diag() const { return diag_; }
    // What the LCD DMA last brought the ARM; black before the first.
    const Picture& picture() const { return picture_; }
    std::uint64_t pictures() const { return pictures_; }

private:
    static void arm_write(Device& device, Addr offset, std::uint32_t value) { device.write(offset, 4, value); }
    void take_picture();

    Scheduler scheduler_;
    Diagnostics diag_;
    std::shared_ptr<Ram> edram_, main_, buffer_;
    std::unique_ptr<Kermit> kermit_;
    Picture picture_;
    std::uint64_t pictures_ = 0;
    bool loaded_ = false;
};

}  // namespace vitaemu
