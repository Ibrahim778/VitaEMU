#include "machine/run_command.h"

#include <cstdio>
#include <stdexcept>

#include "boot/install.h"
#include "machine/cmep_machine.h"

namespace vitaemu {

namespace {
std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "%08x", v);
    return text;
}
}  // namespace

std::vector<Channel> parse_trace_channels(const std::string& list) {
    static const std::pair<const char*, Channel> names[] = {
        {"mmio", Channel::Mmio},   {"uart", Channel::Uart},     {"mailbox", Channel::Mailbox},
        {"emmc", Channel::Emmc},   {"syscon", Channel::Syscon}, {"event", Channel::Event},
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
                                        "\": use mmio, uart, mailbox, emmc, syscon or event");
    }
    return out;
}

SysconInputs syscon_inputs_for(const Console& console, const MachineKeys& keys) {
    SysconInputs in;
    in.nvs = console.nvs();
    in.scratchpad = console.scratchpad();
    in.keyset_b = keys.syscon_b;
    in.keyset_f = keys.syscon_f;
    return in;
}

int run_second_loader(BlockDevice& storage, const Console& console, const MachineKeys& keys, const RunRequest& request) {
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
        if (!request.arm_script)
            return 0;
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
            say("  " + Diagnostics::format(record));
    }
    return 1;
}

}  // namespace vitaemu
