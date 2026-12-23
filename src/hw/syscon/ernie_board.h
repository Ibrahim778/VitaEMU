// The syscon by itself: its processor with flash, RAM and registers, the pins that matter,
// the power button, and time. It runs the real firmware. docs/hardware/ernie.md.
#pragma once

#include <cstdint>
#include <memory>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

struct ErnieConfig {
    Bytes flash;               // 256 KiB: the firmware, and the NVS journal (hw/syscon/nvs_journal.h)
    Bytes scratchpad;          // 0x100 bytes, which the chip keeps over a reset
    bool power_button = true;  // held from the start until 20 ms after the link opens; false: never pressed
};

class ErnieBoard {
public:
    // Throws FormatError for a wrong size, or if the journal's area is neither erased nor a
    // journal: the firmware would format it, and the settings would be gone. `diagnostics`
    // must outlive the board. The addresses of its registers are the syscon's own.
    ErnieBoard(ErnieConfig config, Diagnostics& diagnostics);
    ~ErnieBoard();
    ErnieBoard(const ErnieBoard&) = delete;
    ErnieBoard& operator=(const ErnieBoard&) = delete;

    // One instruction or interrupt entry; or, asleep with nothing to do, the way to the
    // next event. False once the run has stopped.
    bool step();
    Picoseconds now() const;
    std::uint64_t instructions() const;
    bool sleeping() const;

    bool drives_high(unsigned port, unsigned bit) const;  // an output whose latch is 1
    bool board_power() const { return drives_high(9, 5); }
    bool link_open() const { return drives_high(5, 6); }

    ByteSpan flash() const;
    ByteSpan ram() const;  // from K0rCpu::kRamBase. Both hold secrets.

private:
    struct Parts;
    std::unique_ptr<Parts> parts_;
};

}  // namespace vitaemu
