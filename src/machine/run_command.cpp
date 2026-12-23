#include "machine/run_command.h"

#include <cstdio>
#include <stdexcept>

#include "boot/install.h"
#include "machine/cmep_machine.h"
#include "machine/vita_machine.h"

namespace vitaemu {

namespace {
std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "%08x", v);
    return text;
}
std::string hex2(unsigned v) {
    char text[8];
    std::snprintf(text, sizeof text, "0x%02x", v);
    return text;
}
}  // namespace

std::vector<Channel> parse_trace_channels(const std::string& list) {
    static const std::pair<const char*, Channel> names[] = {
        {"mmio", Channel::Mmio},   {"uart", Channel::Uart},     {"mailbox", Channel::Mailbox},
        {"emmc", Channel::Emmc},   {"syscon", Channel::Syscon}, {"event", Channel::Event},
        {"arm", Channel::Arm},     {"irq", Channel::Irq},
    };
    std::vector<Channel> out;
    std::size_t start = 0;
    while (start <= list.size()) {
        const std::size_t comma = std::min(list.find(',', start), list.size());
        const std::string name = list.substr(start, comma - start);
        start = comma + 1;
        if (name.empty())
            continue;
        bool found = false;
        for (const auto& [text, channel] : names)
            if (name == text) {
                out.push_back(channel);
                found = true;
            }
        if (!found)
            throw std::invalid_argument("unknown trace channel \"" + name +
                                        "\": use mmio, uart, mailbox, emmc, syscon, event, arm or irq");
    }
    return out;
}

unsigned parse_progress_code(const std::string& text) {
    const bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    const std::string digits = hex ? text.substr(2) : text;
    bool ok = !digits.empty() && digits.size() <= 3;
    unsigned value = 0;
    for (char c : digits) {
        int digit = -1;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (hex && c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (hex && c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        ok = ok && digit >= 0;
        value = value * (hex ? 16 : 10) + static_cast<unsigned>(digit < 0 ? 0 : digit);
    }
    if (!ok || value > 0xFF)
        throw std::invalid_argument("\"" + text + "\" is not a progress code: one byte, written as 0x83 or 131");
    return value;
}

SysconInputs syscon_inputs_for(const Console& console, const MachineKeys& keys) {
    SysconInputs in;
    in.nvs = console.nvs();
    in.scratchpad = console.scratchpad();
    in.keyset_b = keys.syscon_b;
    in.keyset_f = keys.syscon_f;
    return in;
}

namespace {

// second_loader and then the ARM stand-in, on the Cmep's machine alone: the run as it
// was before there was an ARM core. Removed in stage 3.
int run_with_standin(BlockDevice& storage, const Console& console, const MachineKeys& keys, const RunRequest& request) {
    const auto say = [&](const std::string& line) {
        if (request.out)
            request.out(line);
    };
    const LoadedLoader loader = run_stage0(storage, console, keys.loader);
    CmepMachine machine(request.machine);
    machine_stage0(machine, Stage0Inputs{console, keys, loader, request.swap_smi_modulus});
    machine.attach_emmc(storage);
    machine.attach_syscon(syscon_inputs_for(console, keys));
    say("stage 0: second_loader passed the first loader's checks; " + std::to_string(loader.body.size()) +
        " bytes at 00040000");

    machine.diag.set_sink([&](const std::string& line) { say("  " + line); });
    for (Channel channel : request.trace)
        machine.diag.enable(channel, true);
    // Events are always shown; with their trace channel on they arrive through the sink.
    const auto traced = [&](Channel c) {
        for (Channel t : request.trace)
            if (t == c)
                return true;
        return false;
    };
    machine.on_event = [&](const MachineEvent& e) {
        if (!traced(e.kind == "uart" ? Channel::Uart : Channel::Event))
            say(e.kind + ": " + e.text);
    };

    const CmepMachine::End end = machine.run(request.max_instructions);
    const std::string count = std::to_string(machine.cpu.instructions()) + " instructions";
    switch (end) {
    case CmepMachine::End::Budget:
        say("still running after " + count + " (pc " + hex32(machine.cpu.pc()) + "); raise --max-instructions to go on");
        return 1;
    case CmepMachine::End::Waiting:
    case CmepMachine::End::Idle: {
        const std::uint32_t word = machine.mailbox().to_arm();
        say("idle after " + count + ": the processor sleeps " +
            (end == CmepMachine::End::Waiting ? "with an interrupt enabled" : "and nothing can wake it") + " (pc " +
            hex32(machine.cpu.pc()) + ", mailbox word " + hex32(word) + ")");
        // second_loader's last act (docs/boot/second-loader.md): it ORs 0x604 into the
        // word to release the ARM, or 0x608 to hold it. Failure anywhere wins.
        const bool released = machine.mailbox().wrote_release(), held = machine.mailbox().wrote_hold();
        if (held) {
            say("the loader reported failure");
            return 1;
        }
        if (!released) {
            say("the loader went to sleep without reporting success or failure");
            return 1;
        }
        say("second_loader reported success: the ARM is released to run the kernel boot loader");
        // What the ARM does next, by a stand-in: the kernel boot loader itself does not run yet.
        ArmStandIn arm(machine, keys, request.script);
        arm.on_step = [&](const std::string& line) { say("arm stand-in: " + line); };
        const std::uint64_t used = machine.cpu.instructions();
        const ArmStandIn::Result result =
            arm.run(request.max_instructions > used ? request.max_instructions - used : 0);
        if (!result.failure.empty()) {
            say("the ARM stand-in's script did not finish: " + result.failure +
                (result.out_of_instructions ? "; raise --max-instructions to go on" : ""));
            if (result.end == CmepMachine::End::Stopped)
                break;
            return 1;
        }
        if (result.reply != 1) {
            say("secure_kernel refused the request");
            return 1;
        }
        say("secure_kernel started, answered a request and sleeps waiting for the next (" +
            std::to_string(machine.cpu.instructions()) + " instructions in all)");
        return result.ok() ? 0 : 1;
    }
    case CmepMachine::End::Stopped:
        break;
    }
    const StopReport& report = machine.diag.report();
    say("stopped after " + std::to_string(machine.cpu.instructions()) + " instructions: " + report.kind + " at pc " + hex32(report.pc) + ": " + report.detail);
    if (!report.recent.empty()) {
        say("last device accesses:");
        for (const MmioRecord& record : report.recent)
            say("  " + machine.diag.describe(record));
    }
    return 1;
}

// The whole machine: second_loader on the Cmep and, once it lets them go, the ARM.
int run_machine(BlockDevice& storage, const Console& console, const MachineKeys& keys, const RunRequest& request) {
    const auto say = [&](const std::string& line) {
        if (request.out)
            request.out(line);
    };
    const LoadedLoader loader = run_stage0(storage, console, keys.loader);
    MachineOptions options = request.machine;
    if (request.arm_slice)
        options.arm_slice = *request.arm_slice;
    options.arm_fresh = options.arm_fresh || request.arm_fresh;
    VitaMachine vm(options);
    CmepMachine& machine = vm.cmep;
    machine_stage0(machine, Stage0Inputs{console, keys, loader, request.swap_smi_modulus});
    vm.first_loader = [&keys](CmepMachine& m) { machine_stage0_reload(m, keys); };
    machine.attach_emmc(storage);
    machine.attach_syscon(syscon_inputs_for(console, keys));
    say("stage 0: second_loader passed the first loader's checks; " + std::to_string(loader.body.size()) +
        " bytes at 00040000");

    machine.diag.set_sink([&](const std::string& line) { say("  " + line); });
    for (Channel channel : request.trace)
        machine.diag.enable(channel, true);
    const auto traced = [&](Channel c) {
        for (Channel t : request.trace)
            if (t == c)
                return true;
        return false;
    };
    // Events are always shown, each with the processor that caused it; with their trace
    // channel on they arrive through the sink, tagged the same way (CmepMachine::event).
    machine.on_event = [&](const MachineEvent& e) {
        if (!traced(e.kind == "uart" ? Channel::Uart : Channel::Event))
            say(e.source + ": " + e.kind + ": " + e.text);
    };
    // What a core says of itself begins "core N: "; here it is tagged as its events are.
    for (unsigned n = 0; n < 4; n++)
        vm.core(n).on_trace = [&machine, n](const std::string& what) {
            const std::string own = "core " + std::to_string(n) + ": ";
            machine.diag.event(Channel::Arm, "arm" + std::to_string(n) + ": " +
                                                 (what.rfind(own, 0) == 0 ? what.substr(own.size()) : what));
        };

    const VitaMachine::End end = vm.run(request.max_instructions, request.until);

    const std::uint64_t on_cmep = machine.cpu.instructions();
    std::uint64_t on_arm = 0;
    for (unsigned n = 0; n < 4; n++)
        on_arm += vm.core(n).instructions();
    std::string count = std::to_string(on_cmep + on_arm) + " instructions";
    std::string where = "cmep pc " + hex32(machine.cpu.pc());
    if (vm.arm_released() || on_arm != 0) {
        count += " (" + std::to_string(on_cmep) + " on the Cmep, " + std::to_string(on_arm) + " on the ARM cores)";
    }
    // The progress codes shown, by whichever processor.
    bool reached_last_known = false, reached_until = false;
    std::string last_code = "no progress code was shown";
    for (const MachineEvent& e : machine.events()) {
        if (e.kind != "progress")
            continue;
        const unsigned code = static_cast<unsigned>(std::stoul(e.text, nullptr, 16));
        reached_last_known = reached_last_known || (code == kLastKnownProgress && e.source == "arm0");
        reached_until = reached_until || (request.until && code == *request.until);
        last_code = "the last progress code shown was " + e.text + ", by " + e.source;
    }
    // second_loader's last act (docs/boot/second-loader.md): it ORs 0x604 into the
    // mailbox word to release the ARM, or 0x608 to hold it. Failure anywhere wins.
    const bool released = vm.second_loader_released(), held = vm.second_loader_held();
    // A stop after the last code this build is known to reach is where the model ends,
    // not a failure of the run.
    const bool beyond = !request.until && !held && reached_last_known;

    std::string how;  // the ending, for the last line
    switch (end) {
    case VitaMachine::End::Reached:
        how = "the run ended there";
        break;
    case VitaMachine::End::Budget:
        say("still running after " + count + " (" + where + (on_arm ? ", " + vm.where() : "") + "); raise --max-instructions to go on");
        how = "still running at the instruction limit";
        break;
    case VitaMachine::End::Asleep:
        say("every processor is asleep after " + count + " (" + where + ", mailbox word " +
            hex32(machine.mailbox().to_arm()) + "); " + vm.where());
        how = "every processor is asleep";
        break;
    case VitaMachine::End::Stopped: {
        const StopReport& report = machine.diag.report();
        const std::string what = report.kind + " at pc " + hex32(report.pc) + ": " + report.detail;
        say(beyond ? "stopped beyond what this build models: " + what + ", after " + count
                   : "stopped after " + count + ": " + what);
        if (!report.recent.empty()) {
            say("last device accesses:");
            for (const MmioRecord& record : report.recent)
                say("  " + machine.diag.describe(record));
        }
        how = beyond ? "then it stopped, beyond what this build models" : "the run stopped";
        break;
    }
    }
    if (released && !held)
        say("second_loader reported success: the ARM is released to run the kernel boot loader");
    else if (!held && end == VitaMachine::End::Asleep)
        say("the loader went to sleep without reporting success or failure");

    if (request.until) {
        const std::string code = hex2(*request.until);
        if (reached_until) {
            say(code + " appeared: " + how);
            return 0;
        }
        say(code + " never appeared: " + how + "; " + last_code);
        return 1;
    }
    if (held) {
        say("the loader reported failure");
        return 1;
    }
    const std::string target = hex2(kLastKnownProgress) + ", the last progress code this build is known to reach";
    if (reached_last_known) {
        say("reached " + target + ": " + how);
        return 0;
    }
    say("did not reach " + target + ": " + how + "; " + last_code);
    return 1;
}

}  // namespace

int run_second_loader(BlockDevice& storage, const Console& console, const MachineKeys& keys, const RunRequest& request) {
    if (request.arm_script) {
        // The stand-in is not an ARM core: it shows no progress codes and runs in no slices.
        if (request.until)
            throw std::invalid_argument("--until cannot be used with --arm-script: the stand-in shows no progress codes");
        if (request.arm_slice)
            throw std::invalid_argument("--arm-slice cannot be used with --arm-script: the stand-in is not an ARM core");
        if (request.arm_fresh)
            throw std::invalid_argument("--arm-fresh cannot be used with --arm-script: the stand-in is not an ARM core");
        return run_with_standin(storage, console, keys, request);
    }
    if (request.arm_slice && *request.arm_slice == 0)
        throw std::invalid_argument("--arm-slice takes a number of instructions, at least 1");
    return run_machine(storage, console, keys, request);
}

}  // namespace vitaemu
