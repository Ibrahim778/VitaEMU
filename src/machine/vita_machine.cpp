#include "machine/vita_machine.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace vitaemu {

namespace {
constexpr std::uint32_t kHoldValue = 0x0001000F;  // the reset register with all four cores held
constexpr Picoseconds kSecond = 1'000'000'000'000ull;
}  // namespace

VitaMachine::VitaMachine(const MachineOptions& options) : cmep(options), options_(options) {
    if (options.arm_slice == 0 || options.cmep_slice == 0 || options.arm_ps_per_instruction == 0)
        throw std::invalid_argument("VitaMachine: a slice and the ARM instruction time must not be 0");

    // The ARM's address space: the scratch buffer twice, DRAM, its own two devices, and
    // the objects the Cmep's bus has for GPIO 0, the UARTs and pervasive. Nothing else:
    // the mailbox and the Cmep controller word join in stage 3.
    const std::shared_ptr<Ram> scratch = cmep.secure_ram0(), dram = cmep.dram();
    arm_bus.map_ram(armmap::scratch, scratch, 0, scratch->bytes().size(), "scratch buffer");
    arm_bus.map_ram(armmap::scratch_alias, scratch, 0, scratch->bytes().size(), "scratch buffer (0x1F000000)");
    arm_bus.map_ram(armmap::dram, dram, 0, dram->bytes().size(), "dram");
    scu_ = std::make_shared<Scu>();
    pl310_ = std::make_shared<Pl310>();
    arm_bus.map_device(armmap::scu, 0x100, scu_);
    arm_bus.map_device(armmap::pl310, 0x1000, pl310_);
    arm_bus.map_device(armmap::gpio0, 0x100, cmep.gpio_ptr(0));
    for (unsigned port = 0; port < cmepmap::uart_ports; port++)
        arm_bus.map_device(armmap::uart0 + 0x10000 * port, 0x100, cmep.uart_ptr(port));
    arm_bus.map_device(armmap::pervasive, 0x11000, cmep.pervasive_ptr());
    arm_bus.set_observer(&cmep.diag);

    cmep.diag.name_processor(kCmep, "cmep");
    for (unsigned n = 0; n < cores_.size(); n++) {
        cores_[n] = std::make_unique<ArmCore>(n, arm_bus, cmep.diag);
        cores_[n]->map_ram(armmap::scratch, scratch->bytes().data(), scratch->bytes().size());
        cores_[n]->map_ram(armmap::scratch_alias, scratch->bytes().data(), scratch->bytes().size());
        cores_[n]->map_ram(armmap::dram, dram->bytes().data(), dram->bytes().size());
        cmep.diag.name_processor(1 + n, "core " + std::to_string(n));
    }
    cmep.annotate = [this](MachineEvent& event) { annotate(event); };
}

ArmCore& VitaMachine::core(unsigned n) { return *cores_.at(n); }

std::uint64_t VitaMachine::instructions(unsigned processor) {
    return processor == kCmep ? cmep.cpu.instructions() : cores_[processor - kArm0]->instructions();
}

// The one place a processor's instructions become time. An ARM instruction takes
// arm_ps_per_instruction. A Cmep instruction takes one cycle of its clock (MepCpu:
// "one cycle is one instruction"), 10^12 / clock_hz picoseconds, which is not a whole
// number: the part of a picosecond left over is carried in `cmep_remainder` (in units
// of 1/clock_hz ps), so the Cmep's time does not depend on how its run was cut into
// slices. The rate used is the one in force when this is asked: a slice in which the
// guest changes the Cmep's clock is counted at the new rate throughout.
Picoseconds VitaMachine::elapsed(unsigned processor, std::uint64_t count, std::uint64_t& cmep_remainder) const {
    if (processor != kCmep)
        return count * options_.arm_ps_per_instruction;
    const std::uint64_t hz = cmep.cpu.clock_hz();
    if (hz == 0)
        throw std::logic_error("VitaMachine: the Cmep's clock rate is 0");
    const std::uint64_t carried = cmep_remainder + count * (kSecond % hz);
    cmep_remainder = carried % hz;
    return count * (kSecond / hz) + carried / hz;
}

// Every event of the machine comes through here before it is listed, from inside the
// slice of the processor that caused it, or from the host between runs.
void VitaMachine::annotate(MachineEvent& event) {
    if (running_ == kNobody) {
        event.time = scheduler.now();  // the host did it: the Cmep's count stands, as before
    } else {
        event.source = running_ == kCmep ? "cmep" : "arm" + std::to_string(running_ - kArm0);
        event.instruction = instructions(running_);
        std::uint64_t remainder = cmep_remainder_;
        event.time = time_[running_] + elapsed(running_, event.instruction - slice_start_, remainder);
    }
    if (event.kind == "progress") {
        const unsigned code = static_cast<unsigned>(std::stoul(event.text, nullptr, 16));
        progress_.push_back(Progress{event.source, code, event.instruction, event.time});
        if (until_ && code == *until_)
            reached_ = true;
    } else if (event.kind == "arm reset") {
        // Acted on when the slice is over: a core cannot be reset from inside its own
        // run, and the ARM can reach this register too.
        const std::uint32_t value = static_cast<std::uint32_t>(std::stoul(event.text, nullptr, 16));
        if (value == kHoldValue)
            reset_write_ = ResetWrite::Hold;
        else if (value != 0)
            cmep.diag.stop("unknown reset setting", "ARM reset register written with " + event.text +
                                                        ": only all four cores held (0x0001000f) and all released (0) are modelled");
        else if (reset_word_ == kHoldValue)
            reset_write_ = ResetWrite::Release;
        reset_word_ = value;
    }
}

// One write holds or releases all four cores (docs/STANDINS.md); only core 0 is run in
// this stage, so only it has anything to lose. The reset makes the core anew: held, it
// shows its reset state; released, what it executes is what is in memory now.
void VitaMachine::apply_reset_write(Picoseconds at) {
    const ResetWrite write = reset_write_;
    reset_write_ = ResetWrite::None;
    if (write == ResetWrite::None)
        return;
    released_ = write == ResetWrite::Release;
    asleep_[kArm0] = false;
    cores_[0]->reset();
    cmep.diag.event(Channel::Arm, released_ ? "arm0: leaves reset, at pc 00000000" : "arm0: held in reset");
    if (released_)
        time_[kArm0] = std::max(time_[kArm0], at);
}

RunResult VitaMachine::run_slice(unsigned processor, std::uint64_t count) {
    running_ = processor;
    slice_start_ = instructions(processor);
    cmep.diag.select_processor(processor);
    for (unsigned p = 0; p < kProcessors; p++)
        cmep.diag.set_processor_running(p, runnable(p) && !asleep_[p]);
    RunResult result;
    try {
        result = processor == kCmep ? cmep.cpu.run(count) : cores_[processor - kArm0]->run(count);
    } catch (...) {
        running_ = kNobody;
        cmep.diag.select_processor(0);
        throw;
    }
    time_[processor] += elapsed(processor, result.cycles, cmep_remainder_);
    running_ = kNobody;
    cmep.diag.select_processor(0);
    return result;
}

// The machine's clock is the time every awake processor has reached. With none awake
// it is the latest time any of them got to before it slept.
void VitaMachine::advance_clock() {
    Picoseconds awake = UINT64_MAX, latest = 0;
    for (unsigned p = 0; p < kProcessors; p++) {
        if (!runnable(p))
            continue;
        latest = std::max(latest, time_[p]);
        if (!asleep_[p])
            awake = std::min(awake, time_[p]);
    }
    const Picoseconds target = awake != UINT64_MAX ? awake : latest;
    if (target > scheduler.now())
        scheduler.advance(target - scheduler.now());
}

VitaMachine::End VitaMachine::run(std::uint64_t max_instructions, std::optional<unsigned> until) {
    until_ = until;
    reached_ = false;
    // The host may have put a value there without a write (stage 0 does).
    reset_word_ = cmep.pervasive().peek(Pervasive::kArmReset);
    End end = End::Stopped;
    try {
        end = run_loop(max_instructions);
    } catch (...) {
        until_.reset();
        throw;
    }
    until_.reset();
    return end;
}

VitaMachine::End VitaMachine::run_loop(std::uint64_t max_instructions) {
    std::uint64_t done = 0;
    apply_reset_write(scheduler.now());  // written by the host since the last run
    for (;;) {
        if (cmep.diag.stopped())
            return End::Stopped;
        if (reached_)
            return End::Reached;
        if (done >= max_instructions)
            return End::Budget;

        // A processor that is asleep has the machine's time.
        for (unsigned p = 0; p < kProcessors; p++)
            if (asleep_[p])
                time_[p] = std::max(time_[p], scheduler.now());
        // Smallest time first; at equal times one that is asleep is looked at before
        // one that is awake (or it would never be), and the Cmep before the ARM.
        unsigned order[kProcessors];
        for (unsigned p = 0; p < kProcessors; p++)
            order[p] = p;
        std::stable_sort(std::begin(order), std::end(order), [this](unsigned a, unsigned b) {
            return time_[a] != time_[b] ? time_[a] < time_[b] : asleep_[a] && !asleep_[b];
        });

        bool ran = false;
        for (unsigned p : order) {
            if (!runnable(p))
                continue;
            const std::uint64_t slice = p == kCmep ? options_.cmep_slice : options_.arm_slice;
            const RunResult result = run_slice(p, std::min(slice, max_instructions - done));
            if (result.reason == StopReason::Sleep && result.cycles == 0) {
                asleep_[p] = true;  // still asleep: nothing woke it
                continue;
            }
            if (result.reason == StopReason::Budget && result.cycles == 0)
                cmep.diag.stop("cpu error", "a processor was run and did nothing");  // or this loop would not end
            asleep_[p] = result.reason == StopReason::Sleep;
            done += result.cycles;
            apply_reset_write(time_[p]);
            ran = true;
            break;
        }
        if (ran) {
            advance_clock();
            continue;
        }
        if (cmep.diag.stopped())
            return End::Stopped;
        // Everything is asleep. Only something due on the clock can change that.
        const Picoseconds next = scheduler.until_next_event();
        if (next == UINT64_MAX)
            return End::Asleep;
        scheduler.advance(next);
    }
}

std::string VitaMachine::digest() const {
    std::string out;
    for (const Progress& p : progress_) {
        char code[16];
        std::snprintf(code, sizeof code, "0x%02x", p.code);
        out += p.source + " " + code + " " + std::to_string(p.instruction) + " " + std::to_string(p.time) + "\n";
    }
    return out;
}

}  // namespace vitaemu
