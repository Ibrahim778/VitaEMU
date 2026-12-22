// What `vitaemu run` does once its inputs are open: stage 0, then the Cmep machine
// until it stops, with a report a person can read.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "console/console.h"
#include "core/diagnostics.h"
#include "machine/stage0.h"
#include "storage/block_device.h"

namespace vitaemu {

struct RunRequest {
    std::uint64_t max_instructions = 2'000'000'000;
    std::vector<Channel> trace;       // channels to print as they happen
    bool swap_smi_modulus = true;     // STANDINS 6
    MachineOptions machine;
    std::function<void(const std::string& line)> out;  // every line of the report
};

// Channel names as --trace takes them: mmio, uart, mailbox, emmc, syscon, event,
// separated by commas. Throws std::invalid_argument naming an unknown one.
std::vector<Channel> parse_trace_channels(const std::string& list);

// Returns the process exit status: 0 when the run ended where the emulator, as far
// as it is built, expects it to; 1 otherwise. Throws what stage 0 throws.
// What the syscon model needs from a console: its stores and the handshake keys.
SysconInputs syscon_inputs_for(const Console& console, const MachineKeys& keys);

int run_second_loader(BlockDevice& storage, const Console& console, const MachineKeys& keys, const RunRequest& request);

}  // namespace vitaemu
