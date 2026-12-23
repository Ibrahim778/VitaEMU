#include "machine/vita_machine.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <utility>

#include "boot/loader_image.h"
#include "common/bytes.h"
#include "hw/register_list.h"
#include "hw/soc/soc_timer.h"

namespace vitaemu {

namespace {
using Kind = RegisterList::Kind;

// Blocks the loaders and the kernel write a few settings to: docs/hardware/interconnect.md.
void map_settings_blocks(Bus& bus) {
    const auto map = [&bus](Addr base, const char* name, std::map<Addr, Kind> registers) {
        bus.map_device(base, 0x1000, std::make_shared<RegisterList>(name, std::move(registers)));
    };
    constexpr Kind W = Kind::WriteOnly, RW = Kind::ReadWrite;
    map(0xE8000000, "sonyregbus", {{0x10, W}});
    map(0xE8301000, "grab", {{0x210, W}, {0x80C, W}, {0x880, W}, {0x90C, W}, {0x980, W}, {0xA0C, W}, {0xA80, W}, {0xB0C, W}, {0xB80, W}});
    // The DMA controllers, set up and not used. Controller 5's keyring: its key slots are
    // not here, only which of them the non-secure world may use.
    static constexpr std::pair<Addr, const char*> kDmac[] = {
        {0xE3000000, "dmac 0"}, {0xE3010000, "dmac 1"}, {0xE5000000, "dmac 2"},
        {0xE5010000, "dmac 3"}, {0xE0410000, "dmac 5"}, {0xE50C0000, "dmac 6"}};
    for (const auto& [base, name] : kDmac)
        map(base, name, {{0x100, W}, {0x104, W}});
    map(0xE0400000, "dmac 4", {{0x800, W}, {0x804, W}, {0x904, W}, {0x90C, W}, {0x914, W}, {0x91C, W}, {0x924, W}, {0x92C, W}, {0x934, W}, {0x93C, W}});
    map(cmepmap::dmac5_keyring, "dmac 5 keyring", {{0x400, W}, {0x404, W}});
    static constexpr const char* kInterconnect[] = {"interconnect 0", "interconnect 1", "interconnect 2",
                                                    "interconnect 3", "interconnect 4", "interconnect 5"};
    for (Addr n = 0; n < 6; n++)
        map(0xEC070000 + n * 0x100000, kInterconnect[n], {{0x78, W}, {0x7C, W}});
    // The VFP interrupt registers, a page for each core.
    static constexpr const char* kVfp[] = {"vfp interrupts 0", "vfp interrupts 1", "vfp interrupts 2", "vfp interrupts 3"};
    for (Addr n = 0; n < 4; n++)
        map(armmap::vfp_interrupts + 0x1000 * n, kVfp[n], {{0x000, W}, {0x100, W}});
    map(0xEC560000, "lpddr1 firewall", {{0x880, W}, {0x884, W}, {0x888, W}, {0x88C, W}});
    map(0xEC060000, "lpddr0 firewall", {{0x480, W}, {0x484, W}, {0x488, RW}, {0x48C, RW}, {0x4A0, RW}, {0x4A4, RW}, {0x4A8, RW}, {0x4AC, RW}});
}

constexpr std::uint32_t kHoldValue = 0x0001000F;  // the reset register with all four cores held
constexpr unsigned kWordTimerInterrupt = 128, kLongTimerInterrupt = 136;  // of the first of each
constexpr unsigned kMailboxInterrupt = 200;       // the Cmep's mailbox word is not 0; the next one: its second word
constexpr std::uint64_t kSharedSlice = 256;       // a lone ARM core's slice while the Cmep is awake
constexpr Picoseconds kSecond = 1'000'000'000'000ull;
constexpr Picoseconds kIdleSyscon = kSecond / 1000;    // how far it may be behind while no frame is open
constexpr Picoseconds kLinkPatience = 5 * kSecond;  // the syscon opens its link after 1.75 s
}  // namespace

VitaMachine::VitaMachine(const MachineOptions& options) : cmep(options), options_(options) {
    if (options.arm_slice == 0 || options.cmep_slice == 0 || options.arm_ps_per_instruction == 0)
        throw std::invalid_argument("VitaMachine: a slice and the ARM instruction time must not be 0");

    // The ARM's address space: the scratch buffer twice, DRAM and a second bank of it,
    // its own devices, and the objects the Cmep's bus has for GPIO 0, the UARTs,
    // pervasive, the first DDR controller and the eMMC's SD controller.
    const std::shared_ptr<Ram> scratch = cmep.secure_ram0(), dram = cmep.dram();
    arm_bus.map_ram(armmap::scratch, scratch, 0, scratch->bytes().size(), "scratch buffer");
    arm_bus.map_ram(armmap::scratch_alias, scratch, 0, scratch->bytes().size(), "scratch buffer (0x1F000000)");
    arm_bus.map_ram(armmap::dram, dram, 0, dram->bytes().size(), "dram");
    dram2_ = std::make_shared<Ram>(options.dram2_bytes);
    arm_bus.map_ram(armmap::dram2, dram2_, 0, dram2_->bytes().size(), "dram, second bank");
    compat_ram_ = std::make_shared<Ram>(armmap::compat_ram_size);
    arm_bus.map_ram(armmap::compat_ram, compat_ram_, 0, armmap::compat_ram_size, "compat ram");
    scu_ = std::make_shared<Scu>();
    pl310_ = std::make_shared<Pl310>();
    gic_ = std::make_unique<Gic>(cmep.diag);
    arm_bus.map_device(armmap::scu, 0x100, scu_);
    arm_bus.map_device(armmap::pl310, 0x1000, pl310_);
    arm_bus.map_device(armmap::gpio0, 0x100, cmep.gpio_ptr(0));
    for (unsigned port = 0; port < cmepmap::uart_ports; port++)
        arm_bus.map_device(armmap::uart0 + 0x10000 * port, 0x100, cmep.uart_ptr(port));
    arm_bus.map_device(armmap::pervasive, 0x11000, cmep.pervasive_ptr());
    arm_bus.map_device(armmap::ddrc0, 0x10000, cmep.ddrc_ptr());
    arm_bus.map_device(armmap::ddrc1, 0x10000, std::make_shared<Ddrc>(std::uint8_t{0x01}, std::uint8_t{0x14}, "ddrc 1"));
    // The eMMC's controller goes on writing through the Cmep's bus. The other two, for the
    // game card and the Wi-Fi chip, have nothing in them.
    arm_bus.map_device(armmap::sdif0, 0x100, cmep.sdif_ptr());
    arm_bus.map_device(armmap::sdif1, 0x100, std::make_shared<Sdif>(arm_bus, cmep.diag, "sdif1"));
    arm_bus.map_device(armmap::sdif2, 0x100, std::make_shared<Sdif>(arm_bus, cmep.diag, "sdif2"));
    arm_bus.map_device(armmap::gic_cpu, 0x100, gic_->cpu_interface());
    arm_bus.map_device(armmap::gic_distributor, 0x1000, gic_->distributor());
    // An access is the running core's, with the view of the world it is in; the host's
    // own are core 0's, secure.
    gic_->who = [this] {
        const bool arm = running_ != kNobody && running_ != kCmep;
        const unsigned core = arm ? running_ - kArm0 : 0;
        return Gic::Who{core, !arm || cores_[core]->secure()};
    };
    gic_->on_trace = [this](const std::string& what) { cmep.diag.event(Channel::Irq, "irq: " + what); };
    cmep.mailbox().on_message_line = [this](bool level) { gic_->set_line(kMailboxInterrupt, level); };
    cmep.mailbox().on_second_message_line = [this](bool level) { gic_->set_line(kMailboxInterrupt + 1, level); };
    arm_bus.map_device(armmap::mailbox, 0x60, cmep.mailbox().arm_side());
    cmep.mailbox().on_arm_post = [this] { on_arm_post(); };
    const auto control = std::make_shared<CmepControl>(cmep.diag, [this] { return cmep.boot_status().value(); });
    control->on_reset = [this](bool held) { on_cmep_reset(held); };
    arm_bus.map_device(armmap::cmep_control, 0x10, control);
    map_settings_blocks(arm_bus);
    map_timers();
    arm_bus.set_observer(&cmep.diag);

    cmep.diag.name_processor(kCmep, "cmep");
    for (unsigned n = 0; n < cores_.size(); n++) {
        cores_[n] = std::make_unique<ArmCore>(n, arm_bus, cmep.diag);
        cores_[n]->map_ram(armmap::scratch, scratch->bytes().data(), scratch->bytes().size());
        cores_[n]->map_ram(armmap::scratch_alias, scratch->bytes().data(), scratch->bytes().size());
        cores_[n]->map_ram(armmap::dram, dram->bytes().data(), dram->bytes().size());
        cores_[n]->map_ram(armmap::dram2, dram2_->bytes().data(), dram2_->bytes().size());
        cores_[n]->map_ram(armmap::compat_ram, compat_ram_->bytes().data(), compat_ram_->bytes().size());
        cores_[n]->set_fresh(options.arm_fresh);
        cores_[n]->on_sev = [this] { sev_ = true; };
        cores_[n]->on_shared_maintenance = [this, n](const ArmMaintenance& what) {
            for (unsigned other = 0; other < cores_.size(); other++)
                if (other != n)
                    cores_[other]->apply(what);
        };
        cmep.diag.name_processor(kArm0 + n, "core " + std::to_string(n));
    }
    // Another core's line, raised by the one that is running: that one's slice ends, so
    // the other sees the line when it was raised.
    gic_->on_line = [this](unsigned core, ArmLine line, bool level) {
        cores_[core]->set_irq(line == ArmLine::Irq ? 0 : 1, level);
        if (level && running_ != kArm0 + core)
            wake_ends_slice();
    };
    cmep.annotate = [this](MachineEvent& event) { annotate(event); };
}

ArmCore& VitaMachine::core(unsigned n) { return *cores_.at(n); }

void VitaMachine::map_timers() {
    const auto add = [this](SocTimer::Kind kind, const char* name, unsigned n, Addr first, unsigned interrupt) {
        const auto timer = std::make_shared<SocTimer>(name + std::to_string(n), kind, cmep.diag, scheduler, [this] { return now(); });
        timer->on_interrupt = [this, line = interrupt + n](bool level) { gic_->set_line(line, level); };
        timer->on_alarm_set = [this] { wake_ends_slice(); };
        arm_bus.map_device(first + 0x1000 * n, 0x1000, timer);
    };
    for (unsigned n = 0; n < 6; n++)
        add(SocTimer::Kind::Long, "long timer ", n, armmap::long_timer0, kLongTimerInterrupt);
    for (unsigned n = 0; n < 8; n++)
        add(SocTimer::Kind::Word, "word timer ", n, armmap::word_timer0, kWordTimerInterrupt);
}

void VitaMachine::attach_ernie(ErnieConfig config) {
    if (ernie_)
        throw std::logic_error("VitaMachine: there is a syscon already");
    ernie_ = std::make_unique<ErnieBoard>(std::move(config), cmep.diag);
    cmep.diag.name_processor(kSyscon, "syscon");
    cmep.diag.set_apart(kSyscon);
    cmep.on_syscon_request = [this](bool level) { on_syscon_request(level); };
    ernie_->on_byte([this](std::uint8_t from_syscon) -> std::uint8_t {
        if (!cmep.spi().enabled()) {
            cmep.diag.stop("syscon", "it clocks a byte, and SPI 0 is off");
            return 0xFF;
        }
        return cmep.spi().swap(from_syscon);
    });
    ernie_->on_frame_done([this](bool done) {
        frame_open_ = frame_open_ && !done;
        cmep.gpio(0).set_input(4, !done);  // the board inverts the line (docs/STANDINS.md)
    });
    ernie_->on_link([this](bool open) {
        if (!open)
            cmep.diag.stop("power off", "it closed its link, which takes the power from the SoC");
    });
    cmep.gpio(0).set_input(4, true);
}

// The syscon alone, from power-on until it opens the link. The machine's clock stands.
void VitaMachine::power_on_syscon() {
    ernie_ready_ = true;
    cmep.diag.select_processor(kSyscon);
    while (!ernie_->link_open() && ernie_->step())
        if (ernie_->now() > kLinkPatience)
            cmep.diag.stop("syscon", "it did not power the console on: no link to the SoC after 5 s");
    cmep.diag.select_processor(kCmep);
    ernie_start_ = ernie_->now();
}

// Between slices, or from inside the slice of the processor that needs it.
void VitaMachine::run_syscon(Picoseconds until) {
    if (!ernie_ || cmep.diag.stopped())
        return;
    const unsigned processor = cmep.diag.selected_processor();
    const std::uint32_t pc = cmep.diag.pc();
    cmep.diag.select_processor(kSyscon);
    ernie_->run_until(ernie_start_ + until);
    cmep.diag.select_processor(processor);
    cmep.diag.set_pc(pc);
}

void VitaMachine::on_syscon_request(bool level) {
    run_syscon(now());
    frame_open_ = frame_open_ || level;
    ernie_->request(level);
}

// Everybody sleeps, and the end of a frame may wake one of them: the clock goes to it, or
// to what is due before.
void VitaMachine::finish_frame() {
    const Picoseconds start = scheduler.now(), next = scheduler.until_next_event();
    const Picoseconds limit = start + std::min(next, kSecond);
    while (frame_open_ && !cmep.diag.stopped() && ernie_->now() - ernie_start_ < limit)
        run_syscon(std::min(limit, ernie_->now() - ernie_start_ + 1'000'000));
    if (frame_open_ && next > kSecond)
        cmep.diag.stop("syscon", "a frame that does not end");
    scheduler.advance(std::clamp(ernie_->now() - ernie_start_, start, limit) - start);
}

std::uint64_t VitaMachine::instructions(unsigned processor) {
    return processor == kCmep ? cmep.cpu.instructions() : cores_[processor - kArm0]->instructions();
}

std::uint64_t VitaMachine::slice(unsigned processor) const {
    if (processor == kCmep)
        return options_.cmep_slice;
    for (unsigned p = kArm0; p < kProcessors; p++)
        if (p != processor && !asleep_[p])
            return 1;
    return awake(kCmep) || frame_open_ ? kSharedSlice : options_.arm_slice;
}

std::uint64_t VitaMachine::until_event(unsigned processor) const {
    const Picoseconds next = scheduler.until_next_event();
    if (next == UINT64_MAX)
        return UINT64_MAX;
    const Picoseconds at = scheduler.now() + next;
    if (at <= time_[processor])
        return 1;
    const Picoseconds each = processor == kCmep ? kSecond / std::max<std::uint64_t>(cmep.cpu.clock_hz(), 1) : options_.arm_ps_per_instruction;
    return (at - time_[processor] + each - 1) / each;
}

// After a sev, with nobody running. The core that ran it has set its own register.
void VitaMachine::deliver_event() {
    if (!std::exchange(sev_, false))
        return;
    const unsigned sender = running_;
    for (unsigned p = kArm0; p < kProcessors; p++)
        if (p != sender && cores_[p - kArm0]->signal_event() && asleep_[p]) {
            asleep_[p] = false;
            time_[p] = std::max(time_[p], time_[sender]);
        }
}

Picoseconds VitaMachine::now() {
    if (running_ == kNobody)
        return scheduler.now();
    std::uint64_t remainder = cmep_remainder_;
    return time_[running_] + elapsed(running_, instructions(running_) - slice_start_, remainder);
}

void VitaMachine::wake_ends_slice() {
    if (running_ != kNobody && running_ != kCmep)
        cores_[running_ - kArm0]->end_run();
}

void VitaMachine::on_cmep_reset(bool held) {
    if (held) {
        if (!verdict_)
            verdict_ = Verdict{cmep.mailbox().wrote_release(), cmep.mailbox().wrote_hold()};
        cmep_state_ = CmepState::Held;
        asleep_[kCmep] = false;
        cmep.cmep_reset();
        return;
    }
    cmep_state_ = CmepState::Waiting;
    cmep.boot_status().set(0x80000005);
    on_arm_post();  // an address may be there already
}

// The ARM has written one of its mailbox words, or let the Cmep go.
void VitaMachine::on_arm_post() {
    if (cmep_state_ == CmepState::Running) {
        if (asleep_[kCmep])
            wake_ends_slice();
        return;
    }
    if (cmep_state_ == CmepState::Held || !(cmep.mailbox().from_arm() & 1))
        return;
    if (!first_loader) {
        cmep.diag.stop("no first loader", "the ARM posted an image for the Cmep, and this machine was given "
                                          "nothing that does what the Cmep's boot ROM does with it");
        return;
    }
    // What the ROM says of an image it refuses is 2; then it does nothing until the next
    // reset (docs/boot/secure-kernel.md).
    const auto refused = [this](const std::exception& e) {
        cmep_state_ = CmepState::Held;
        cmep.mailbox().set_to_arm(2);
        cmep.event("first loader", std::string("refused the image: ") + e.what());
    };
    try {
        first_loader(cmep);
    } catch (const FormatError& e) {
        refused(e);
        return;
    } catch (const Stage0Error& e) {
        refused(e);
        return;
    }
    cmep.event("first loader", "loaded the image the ARM posted");
    cmep_state_ = CmepState::Running;
    asleep_[kCmep] = false;
    time_[kCmep] = std::max(time_[kCmep], now());
    wake_ends_slice();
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
        event.time = now();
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

// One write holds or releases all four cores (docs/STANDINS.md), their interrupt
// controller with them. The reset makes them anew: held, they show their reset state;
// released, what they execute is what is in memory now.
void VitaMachine::apply_reset_write(Picoseconds at) {
    const ResetWrite write = reset_write_;
    reset_write_ = ResetWrite::None;
    if (write == ResetWrite::None)
        return;
    released_ = write == ResetWrite::Release;
    gic_->reset();
    for (unsigned p = kArm0; p < kProcessors; p++) {
        asleep_[p] = false;
        cores_[p - kArm0]->reset();
        if (released_)
            time_[p] = std::max(time_[p], at);
    }
    cmep.diag.event(Channel::Arm, released_ ? "arm: the four cores leave reset, at pc 00000000"
                                            : "arm: the four cores are held in reset");
}

RunResult VitaMachine::run_slice(unsigned processor, std::uint64_t count) {
    running_ = processor;
    sev_ = false;
    slice_start_ = instructions(processor);
    cmep.diag.select_processor(processor);
    for (unsigned p = 0; p < kProcessors; p++)
        cmep.diag.set_processor_running(p, awake(p));
    RunResult result;
    try {
        result = processor == kCmep ? cmep.cpu.run(count) : cores_[processor - kArm0]->run(count);
    } catch (...) {
        running_ = kNobody;
        cmep.diag.select_processor(0);
        throw;
    }
    time_[processor] += elapsed(processor, result.cycles, cmep_remainder_);
    deliver_event();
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
    bool ticked = false;  // nothing has run since the clock went to an event
    if (ernie_ && !ernie_ready_)
        power_on_syscon();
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
        // one that is awake (or it would never be), and then the lowest number.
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
            // Between two frames nobody sees the syscon, unless it takes the power away.
            if (ernie_ && (frame_open_ || ernie_->now() - ernie_start_ + kIdleSyscon <= time_[p]))
                run_syscon(frame_open_ ? time_[p] : time_[p] - time_[p] % kIdleSyscon);
            if (cmep.diag.stopped())
                break;
            const RunResult result = run_slice(p, std::min({slice(p), until_event(p), max_instructions - done}));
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
            ticked = false;
            advance_clock();
            continue;
        }
        if (cmep.diag.stopped())
            return End::Stopped;
        if (frame_open_) {
            finish_frame();
            continue;
        }
        // Everything is asleep. Only something due on the clock can change that; the
        // last such thing has not, and costs an instruction.
        if (std::exchange(ticked, true) && ++done >= max_instructions)
            return End::Budget;
        const Picoseconds next = scheduler.until_next_event();
        if (next == UINT64_MAX)
            return End::Asleep;
        scheduler.advance(next);
    }
}

std::string VitaMachine::where() const {
    if (!released_)
        return "the ARM cores are in reset";
    std::string out;
    for (unsigned n = 0; n < cores_.size(); n++) {
        char at[16];
        std::snprintf(at, sizeof at, "%08x", static_cast<unsigned>(cores_[n]->pc()));
        out += (n ? ", core " : "core ") + std::to_string(n) + (cores_[n]->halted() ? " asleep at " : " at ") + at;
    }
    return out;
}

std::string VitaMachine::digest() const {
    std::string out;
    for (const Progress& p : progress_) {
        char code[16];
        std::snprintf(code, sizeof code, "0x%02x", p.code);
        out += p.source + " " + code + " " + std::to_string(p.instruction) + " " + std::to_string(p.time) + "\n";
    }
    if (ernie_)
        out += "syscon " + std::to_string(ernie_->instructions()) + "\n";
    return out;
}

}  // namespace vitaemu
