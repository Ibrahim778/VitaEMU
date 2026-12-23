// Sony's secure kernel boot loader (SKBL) of 3.65 on ARM core 0, from the reset vector
// to progress code 0x83: docs/boot/kernel-boot-loader.md.
//
// The loader's serial text is firmware output: these tests pin it by length and
// SHA-256 and never print it.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "crypto/crypto.h"
#include "firmware/keys.h"
#include "firmware/sce.h"
#include "firmware/slb2.h"
#include "machine/run_command.h"
#include "machine/stage0.h"
#include "machine/vita_machine.h"
#include "test_firmware.h"
#include "test_util.h"

using namespace vitaemu;
using fs_path = std::filesystem::path;
using testfw::RealFirmware;

namespace {

constexpr std::uint64_t kLimit = 200'000'000;  // about eight times what a run to 0x83 takes

std::string hex_of(ByteSpan s) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (std::uint8_t b : s) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 15]);
    }
    return out;
}

// A VitaMachine set up as `vitaemu run` sets it up, which notes what every UART had
// sent when second_loader released the ARM.
struct Skbl {
    VitaMachine vm;
    std::array<std::size_t, cmepmap::uart_ports> sent_at_release{};
    std::size_t events_at_release = 0;
    bool release_seen = false;

    Skbl(RealFirmware& real, const MachineOptions& options = {}) : vm(options) {
        const LoadedLoader sl = run_stage0(real.dev, real.console, real.keys.loader);
        machine_stage0(vm.cmep, Stage0Inputs{real.console, real.keys, sl, true});
        vm.cmep.attach_emmc(real.dev);
        vm.cmep.attach_syscon(syscon_inputs_for(real.console, real.keys));
        vm.cmep.on_event = [this](const MachineEvent& e) {
            if (e.kind != "arm reset" || e.text != "0x00000000" || release_seen)
                return;
            release_seen = true;
            events_at_release = vm.cmep.events().size();
            for (unsigned port = 0; port < cmepmap::uart_ports; port++)
                sent_at_release[port] = vm.cmep.uart(port).text().size();
        };
    }
    // What a port has sent since the release, byte for byte.
    std::string sent_since_release(unsigned port) { return vm.cmep.uart(port).text().substr(sent_at_release[port]); }
    // The progress codes shown since the release, each with who showed it.
    std::vector<std::pair<std::string, unsigned>> codes_since_release() {
        std::vector<std::pair<std::string, unsigned>> out;
        const std::vector<MachineEvent>& events = vm.cmep.events();
        for (std::size_t i = events_at_release; i < events.size(); i++)
            if (events[i].kind == "progress")
                out.emplace_back(events[i].source, static_cast<unsigned>(std::stoul(events[i].text, nullptr, 16)));
        return out;
    }
    // Core 0's event for `code`: it carries the core's instruction count and its time.
    const MachineEvent& arm_event(unsigned code) {
        for (const MachineEvent& e : vm.cmep.events())
            if (e.kind == "progress" && e.source == "arm0" && std::stoul(e.text, nullptr, 16) == code)
                return e;
        throw TestFailure("core 0 never showed progress code " + std::to_string(code));
    }
    // Nothing but core 0 has caused an event since the release.
    bool only_arm0_since_release() {
        const std::vector<MachineEvent>& events = vm.cmep.events();
        for (std::size_t i = events_at_release; i < events.size(); i++)
            if (events[i].source != "arm0")
                return false;
        return true;
    }
    // The run ended at the one place this build is known to end after 0x83: core 0
    // reads pervasive +0x300, the first register of the next phase that is not modelled.
    bool stopped_beyond_83() {
        if (!vm.cmep.diag.stopped())
            return false;
        const StopReport& r = vm.cmep.diag.report();
        return r.kind == "bus fault" && r.detail.find("core 0: read of 4 bytes at e3100300") == 0 &&
               vm.core(0).instructions() > arm_event(0x83).instruction;
    }
};

const std::vector<std::pair<std::string, unsigned>> kSkblCodes = {{"arm0", 0x81}, {"arm0", 0x82}, {"arm0", 0x83}};

Bytes ram(Bus& bus, Addr at, std::size_t size) {
    Bytes out(size);
    CHECK(bus.read_block(at, out));
    return out;
}

// From the reset vector to 0x83 on the console as generated: no communication
// processor, so SKBL turns its default switches on and its banner is on UART 1.
void skbl_reaches_83() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    RealFirmware real(fw, key_dir);
    Skbl s(real);
    VitaMachine& vm = s.vm;

    // second_loader to its last code, then to the write that lets the ARM go. A
    // release acts when the Cmep's slice ends, so core 0 has not run when it shows.
    CHECK(vm.run(kLimit, 0x40) == VitaMachine::End::Reached);
    for (int i = 0; i < 1000 && !vm.arm_released(); i++)
        vm.run(1000);
    CHECK(vm.arm_released() && s.release_seen && !vm.cmep.diag.stopped());
    ArmCore& core = vm.core(0);
    CHECK(core.instructions() == 0 && core.pc() == 0);              // the reset vector
    CHECK(core.secure() && (core.cpsr() & 0x1F) == 0x13);           // secure Supervisor
    CHECK((core.cpsr() & 0x20) == 0);                               // ARM state

    // What is at address 0: the kernel boot loader's fourth load, the one whose address
    // is below 0x8000, which second_loader put at 0x1F000000 (the same memory).
    const Bytes self = slb2_read(real.pup.images.at("boot_slb2"), "kernel_boot_loader.self");
    const std::vector<SceSegment> segments = sce_decrypt(self, KeyStore::load_sceutils_dir(key_dir));
    const std::size_t elf_at = static_cast<std::size_t>(rd64(self, 0x40)), phdr_at = static_cast<std::size_t>(rd64(self, 0x48));
    const std::uint32_t entry = rd32(self, elf_at + 0x18);
    const unsigned phnum = rd16(self, elf_at + 0x2C);
    unsigned loads = 0, low_loads = 0;
    for (unsigned i = 0; i < phnum; i++) {
        const std::size_t ph = phdr_at + 32 * i;
        const std::uint32_t type = rd32(self, ph), paddr = rd32(self, ph + 12), filesz = rd32(self, ph + 16);
        if (type != 1)
            continue;
        const SceSegment* seg = nullptr;
        for (const SceSegment& candidate : segments)
            if (candidate.data.size() == filesz)
                seg = &candidate;
        CHECK(seg != nullptr);
        loads++;
        CHECK(ram(vm.arm_bus, paddr, filesz) == seg->data);  // where the ARM will find it
        if (paddr < 0x8000) {
            low_loads++;
            CHECK(paddr == 0 && ram(vm.cmep.bus, 0x1F000000, filesz) == seg->data);
        }
    }
    CHECK(loads == 4 && low_loads == 1);

    // The first instruction is the one at address 0, and it goes to the image's entry.
    for (int i = 0; i < 100000 && core.instructions() == 0; i++) {
        CHECK(core.pc() == 0);
        vm.run(1);
    }
    CHECK(core.instructions() == 1 && core.pc() == entry && !vm.cmep.diag.stopped());

    // On to 0x83. The code and the first access that is not modelled are 25 instructions
    // apart, so at the default slice both happen in one turn of core 0, and a run that
    // has stopped says so before it says what it reached (skbl_repeatable runs it at a
    // slice of 1, where 0x83 ends the run). When that register is modelled this is
    // End::Reached.
    CHECK(vm.run(kLimit, 0x83) == VitaMachine::End::Stopped && s.stopped_beyond_83());
    CHECK(s.codes_since_release() == kSkblCodes && s.only_arm0_since_release());
    // Still in the secure world, in System mode. Why is psp2's account: its reset code
    // ends in System mode and calls the C code from there. Cores 1-3 run as well,
    // and have shown nothing yet.
    CHECK(core.secure() && (core.cpsr() & 0x1F) == 0x1F);
    for (unsigned n = 1; n < 4; n++)
        CHECK(vm.core(n).instructions() > 0 && vm.core(n).secure());

    // The banner: on UART 1 and nowhere else, six lines, each ended by CR LF and
    // otherwise printable ASCII. The lengths are the format's; the first line is the
    // same on every console, the last holds the boot's session ID.
    for (unsigned port = 0; port < cmepmap::uart_ports; port++)
        CHECK(s.sent_since_release(port).empty() == (port != 1));
    const std::string text = s.sent_since_release(1);
    std::vector<std::string> lines;
    std::size_t start = 0;
    for (std::size_t at; (at = text.find("\r\n", start)) != std::string::npos; start = at + 2)
        lines.push_back(text.substr(start, at - start));
    CHECK(start == text.size());  // nothing after the last line end
    std::vector<std::size_t> lengths;
    for (const std::string& line : lines) {
        lengths.push_back(line.size());
        CHECK(std::all_of(line.begin(), line.end(), [](char c) { return c >= 0x20 && c < 0x7F; }));
    }
    std::printf("  banner: %zu bytes in %zu lines on UART 1\n", text.size(), lines.size());
    CHECK(lengths == (std::vector<std::size_t>{51, 50, 19, 37, 18, 45}));
    CHECK(hex_of(sha256(ByteSpan(reinterpret_cast<const std::uint8_t*>(lines[0].data()), lines[0].size()))) == "9ac0f932b9bf37a9adc502ed8d63e4156a2c0e3bd86d01662e4e7c1228ced28e");

    for (unsigned code : {0x81u, 0x82u, 0x83u}) {
        const MachineEvent& e = s.arm_event(code);
        std::printf("  0x%02x: core 0 instruction %llu, at %llu ps\n", code, static_cast<unsigned long long>(e.instruction),
                    static_cast<unsigned long long>(e.time));
    }
    std::printf("  the Cmep ran %llu instructions, core 0 %llu\n", static_cast<unsigned long long>(vm.cmep.cpu.instructions()),
                static_cast<unsigned long long>(core.instructions()));
}

// A console whose DIP word 1 is not zero (switch 32: a communication processor has
// written its version) keeps the switches it has, and none of them is a debug port:
// SKBL still programs UART 1 and shows 0x82, and sends nothing.
void skbl_silent_console() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    RealFirmware real(fw, key_dir, {32});
    CHECK(real.console.dip_switch(32));
    Skbl s(real);
    CHECK(s.vm.run(kLimit, 0x83) == VitaMachine::End::Stopped && s.stopped_beyond_83());  // see skbl_reaches_83
    CHECK(s.release_seen && s.codes_since_release() == kSkblCodes && s.only_arm0_since_release());
    for (unsigned port = 0; port < cmepmap::uart_ports; port++)
        CHECK(s.sent_since_release(port).empty());
    std::printf("  core 0 ran %llu instructions, 0x83 at %llu\n", static_cast<unsigned long long>(s.vm.core(0).instructions()),
                static_cast<unsigned long long>(s.arm_event(0x83).instruction));
}

// The same console and settings give the same run, and what core 0 does up to 0x83
// does not depend on how often the machine looks up from it.
void skbl_repeatable() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    RealFirmware real(fw, key_dir);
    std::string digests[2];
    std::uint64_t counts[3] = {};
    for (std::string& digest : digests) {
        Skbl s(real);
        CHECK(s.vm.run(kLimit, 0x83) == VitaMachine::End::Stopped && s.stopped_beyond_83());  // see skbl_reaches_83
        digest = s.vm.digest();
        for (unsigned i = 0; i < 3; i++)
            counts[i] = s.arm_event(0x81 + i).instruction;
    }
    CHECK(!digests[0].empty() && digests[0] == digests[1]);
    std::printf("%s", digests[0].c_str());  // codes, instruction counts and times: nothing of the firmware's
    CHECK(digests[0].find("\narm0 0x83 " + std::to_string(counts[2]) + " ") != std::string::npos);

    // One instruction at a time: 0x83 ends the run before the next phase's first access.
    MachineOptions options;
    options.arm_slice = 1;
    Skbl s(real, options);
    CHECK(s.vm.run(kLimit, 0x83) == VitaMachine::End::Reached && !s.vm.cmep.diag.stopped());
    CHECK(s.codes_since_release() == kSkblCodes);
    for (unsigned i = 0; i < 3; i++)
        CHECK(s.arm_event(0x81 + i).instruction == counts[i]);
    // --until acts when the slice of one instruction ends: the one that showed the code.
    CHECK(s.vm.core(0).instructions() == counts[2] + 1);
    std::printf("  the digest at a slice of 1 is %s\n", s.vm.digest() == digests[0] ? "the same" : "different");
}

// The command a person runs, on the real firmware: to 0x83 with --until, and without
// it to where this build ends.
void run_command_real_to_83() {
    const fs_path fw = env_or_skip("VITAEMU_FW_365");
    const fs_path key_dir = env_or_skip("VITAEMU_KEYS");
    RealFirmware real(fw, key_dir);
    const auto run = [&](std::optional<unsigned> until, std::vector<std::string>& lines) {
        RunRequest request;
        request.max_instructions = kLimit;
        request.until = until;
        request.out = [&](const std::string& line) { lines.push_back(line); };
        return run_second_loader(real.dev, real.console, real.keys, request);
    };
    const auto index_of = [](const std::vector<std::string>& lines, const std::string& line) {
        return std::find(lines.begin(), lines.end(), line) - lines.begin();
    };
    const auto starting = [](const std::vector<std::string>& lines, const std::string& prefix) {
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(prefix) == 0; });
    };

    std::vector<std::string> to83;
    CHECK(run(0x83, to83) == 0 && !to83.empty());
    const auto end = static_cast<std::ptrdiff_t>(to83.size());
    const auto c40 = index_of(to83, "cmep: progress: 0x40"), a81 = index_of(to83, "arm0: progress: 0x81"),
               a82 = index_of(to83, "arm0: progress: 0x82"), a83 = index_of(to83, "arm0: progress: 0x83");
    CHECK(c40 < a81 && a81 < a82 && a82 < a83 && a83 < end);
    CHECK(starting(to83, "arm0: progress: ") == 3 && starting(to83, "arm0: uart: ") == 6);
    CHECK(to83.back().find("0x83 appeared: ") == 0);

    std::vector<std::string> whole;
    CHECK(run(std::nullopt, whole) == 0 && !whole.empty());
    CHECK(index_of(whole, "arm0: progress: 0x83") < static_cast<std::ptrdiff_t>(whole.size()));
    CHECK(starting(whole, "stopped beyond what this build models: bus fault at pc ") == 1);
    CHECK(index_of(whole, "second_loader reported success: the ARM is released to run the kernel boot loader") <
          static_cast<std::ptrdiff_t>(whole.size()));
    CHECK(whole.back() == "reached 0x83, the last progress code this build is known to reach: then it stopped, beyond what this build models");
    std::printf("  report lines: %zu with --until 0x83, %zu without\n", to83.size(), whole.size());
}

}  // namespace

void register_skbl_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["skbl_reaches_83"] = skbl_reaches_83;
    tests["skbl_silent_console"] = skbl_silent_console;
    tests["skbl_repeatable"] = skbl_repeatable;
    tests["run_command_real_to_83"] = run_command_real_to_83;
}
