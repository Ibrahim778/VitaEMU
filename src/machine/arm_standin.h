// A host-side stand-in for the ARM processor's part in starting secure_kernel: it does
// only what ARM code could do through hardware (reset the Cmep, use the mailbox, write
// to shared memory). Scaffolding until the ARM itself runs (docs/STANDINS.md); the
// protocol is in docs/boot/secure-kernel.md.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "machine/cmep_machine.h"
#include "machine/stage0.h"

namespace vitaemu {

struct ArmScript {
    Addr kbl_params = 0x1F000100;     // where second_loader leaves the KBL parameter block
    Addr shared_buffer = 0x40100000;  // request arguments: must be in TrustZone DRAM
    Addr log_buffer = 0x40110000;     // what the one request hands the kernel
    std::uint32_t log_size = 0x1000;
    std::uint64_t slice = 2000;       // instructions the Cmep runs between the ARM's looks at the mailbox
};

class ArmStandIn {
public:
    static constexpr std::uint32_t kRequestSetLogBuffer = 0x00080901;

    struct Result {
        bool loaded = false;            // first_loader took the kernel image (its word 1)
        bool kernel_up = false;         // the kernel sent 0x101
        bool ready = false;             // the kernel sent 0x102
        bool request_sent = false;
        bool request_answered = false;
        std::uint32_t reply = 0;        // the kernel's answer to the request: 1 is success
        std::vector<std::uint32_t> messages;  // every word taken from the Cmep, in order
        std::vector<std::string> log;         // lines the kernel left in its log buffer
        CmepMachine::End end = CmepMachine::End::Budget;
        bool out_of_instructions = false;  // the failure is the instruction limit, nothing else
        std::string failure;            // why the script did not run to its end; empty if it did
        // The kernel is up, answered the request with success, and sleeps waiting for more.
        bool ok() const {
            return failure.empty() && kernel_up && ready && request_answered && reply == 1 &&
                   end == CmepMachine::End::Waiting;
        }
    };

    ArmStandIn(CmepMachine& machine, const MachineKeys& keys, ArmScript script = {});
    // Called with one line for each thing the stand-in does or sees.
    std::function<void(const std::string&)> on_step;

    // Needs the machine as second_loader left it when it released the ARM. Resets the
    // Cmep, has the kernel loaded, and plays the ARM's side until the request has been
    // answered and the kernel sleeps again, the run stops, or the instructions run out.
    Result run(std::uint64_t max_instructions);

private:
    enum class Phase { Loading, Starting, WaitReady, Ready };
    void look();  // the ARM's look at the mailbox
    void took_code(std::uint32_t code);
    void took_flags(std::uint32_t flags);
    void fail(const std::string& why);
    void step(const std::string& line);

    CmepMachine& m_;
    const MachineKeys& keys_;
    ArmScript script_;
    Phase phase_ = Phase::Loading;
    Result r_;
};

}  // namespace vitaemu
