// The PSP's own boot ROM, boot loader and kernel from the user's firmware.
#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "common/io.h"
#include "firmware/keys.h"
#include "hw/psp/psp_boot.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kMillisecond = 1'000'000'000;

std::uint32_t le(const Bytes& d, std::size_t at, unsigned size = 4) {
    std::uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= std::uint32_t{d.at(at + i)} << (8 * i);
    return v;
}

// One loadable segment of a decrypted module.
Bytes segment(const std::filesystem::path& path, unsigned n) {
    const Bytes d = read_file(path);
    const std::size_t h = le(d, 28) + std::size_t{32} * n;
    const auto from = d.begin() + le(d, h + 4);
    return Bytes(from, from + le(d, h + 16));
}

PspBoot::Files files() {
    const auto fs = std::filesystem::path(env_or_skip("VITAEMU_FW_365")) / "fs_dec";
    const auto sm = fs / "os0/sm/compat_sm.elf", pcbc = fs / "os0/kd/pcbc.elf",
               pcff = fs / "vs0/app/NPXS10028/pcff.elf";
    for (const auto& p : {sm, pcbc, pcff})
        if (!std::filesystem::exists(p))
            throw TestSkip("no " + p.string());
    const Bytes module = segment(sm, 0);
    constexpr std::size_t kRom = 0x11F0, kChallenge = 0x21F0, kAnswer = 0x11B0;  // of 3.65
    const auto part = [&](std::size_t at, std::size_t size) {
        return Bytes(module.begin() + at, module.begin() + at + size);
    };
    PspBoot::Files f;
    f.boot_rom = part(kRom, 0x1000);
    f.challenge = part(kChallenge, 64);
    f.answer = part(kAnswer, 64);
    f.boot_loader = segment(pcbc, 1);
    f.flash = segment(pcff, 1);
    return f;
}

// Without the PSP's keys: the boot ROM's first decryption says which one it wants.
void psp_kernel_without_keys() {
    PspBoot boot(files(), KeyStore{}, Bytes(16, 0x5A));
    boot.run(10 * kMillisecond);
    CHECK(boot.diag().stopped() && boot.diag().report().kind == "missing key");
    CHECK(boot.diag().report().detail.find("KIRK1_KEY") != std::string::npos);
    CHECK(boot.step() == PspBoot::Step::Started);
}

KeyStore psp_keys() {
    KeyStore keys = KeyStore::load_sceutils_dir(env_or_skip("VITAEMU_KEYS"));
    if (!keys.named("KIRK1_KEY"))
        throw TestSkip("the key files have no PSP keys");
    return keys;
}

struct End {
    std::uint64_t cycles, instructions;
    std::uint32_t pc;
    std::vector<std::uint32_t> registers;
    bool operator==(const End&) const = default;
};

End end_of(PspBoot& boot) {
    const Allegrex& cpu = boot.kermit().cpu();
    return {cpu.cycles(), cpu.instructions(), cpu.pc(), {std::begin(cpu.gpr), std::end(cpu.gpr)}};
}

// Boot ROM, boot loader, the handshake, the kernel's modules, up to the first call to the ARM,
// which stays open: the kernel then sleeps.
void psp_kernel_starts() {
    const PspBoot::Files from = files();
    const KeyStore keys = psp_keys();
    std::vector<End> ends;
    for (int again = 0; again < 2; again++) {
        PspBoot boot(from, keys, Bytes(16, 0x5A));
        boot.run(kMillisecond);
        CHECK(!boot.diag().stopped() && boot.step() != PspBoot::Step::Started);
        boot.run(299 * kMillisecond);
        if (boot.diag().stopped())
            throw TestFailure(boot.diag().report().kind + ": " + boot.diag().report().detail);
        CHECK(boot.step() == PspBoot::Step::Through);
        CHECK(boot.calls().size() == 1);
        const PspBoot::Call& call = boot.calls().front();
        CHECK(call.pipe == 0 && call.mode == 9 && call.command == 0x41C);
        CHECK(call.when > 100 * kMillisecond && call.when < 200 * kMillisecond);
        CHECK(boot.kermit().cpu().cycles() < 70'000'000);  // of 100 million: asleep at the end
        // The interrupts the kernel lets in are ones this machine has, by the same numbers.
        const std::uint32_t enabled = boot.kermit().interrupts().read(8, 4);
        for (unsigned n : {pspirq::system_time, pspirq::dmacplus, pspirq::dmac0, pspirq::dmac1, pspirq::lines})
            CHECK(enabled & 1u << n);
        CHECK(!(enabled & 1u << pspirq::timer0));
        ends.push_back(end_of(boot));
    }
    CHECK(ends[0] == ends[1]);
}

// Every call answered with 0, as if there were nothing behind any of them. That is no service
// of an ARM's, but it takes the kernel's drivers on to more of the hardware: the display and
// its line timer, the clocks, the memory controller. At 271 ms the disc driver wants the
// console's id, whose certificate KIRK 18 has to pass. There is none, and KIRK refuses what it
// gets. The driver does without; the kernel goes on to its end, which without a title is a loop.
void psp_kernel_drivers() {
    PspBoot boot(files(), psp_keys(), Bytes(16, 0x5A));
    boot.on_call = [](const PspBoot::Call&) { return std::optional<std::uint64_t>(0); };
    boot.run(600 * kMillisecond);
    if (boot.diag().stopped())
        throw TestFailure(boot.diag().report().kind + ": " + boot.diag().report().detail);
    std::map<std::uint32_t, unsigned> modes;
    for (const PspBoot::Call& call : boot.calls())
        modes[call.mode]++;
    CHECK(boot.calls().size() == 35);
    CHECK(modes == (std::map<std::uint32_t, unsigned>{{3, 2}, {4, 9}, {5, 2}, {6, 1}, {9, 18}, {10, 2}, {11, 1}}));
    CHECK(boot.calls()[18].command == 0x41D && boot.calls()[18].when < 272 * kMillisecond);  // the certificate
    CHECK(boot.calls().back().when < 420 * kMillisecond);
}

// Where a kernel module exports a function: the export tables, which the kernel keeps in
// memory, have a header of four words or more, the fourth of which points at all numbers and
// then at all addresses.
std::uint32_t exported(PspBoot& boot, std::uint32_t number) {
    constexpr std::uint32_t kKernel = 0x88000000, kSize = 0x400000;
    const auto word = [&](std::uint32_t at) { return boot.word(at & 0x1FFFFFFF); };
    for (std::uint32_t at = kKernel; at < kKernel + kSize; at += 4) {
        if (word(at) != number)
            continue;
        for (std::uint32_t head = kKernel; head < kKernel + kSize; head += 4) {
            const std::uint32_t table = word(head + 12), counts = word(head + 8);
            const std::uint32_t variables = counts >> 8 & 0xFF, functions = counts >> 16;
            if ((counts & 0xFF) < 4 || (counts & 0xFF) > 6 || functions > 1000 || table > at ||
                at >= table + 4 * functions || (table & 3))
                continue;
            const std::uint32_t address = word(at + 4 * (functions + variables));
            if (address > kKernel && address < kKernel + kSize)
                return address;
        }
    }
    throw TestFailure("no such export");
}

// What a game does first: it asks the kernel for a clock. The thread that ends in a loop makes
// the calls here. The power driver looks for the PLL's setting that fits, tells all drivers,
// and has the memory controller set up for it by code in the SRAM.
void psp_kernel_clocks() {
    PspBoot boot(files(), psp_keys(), Bytes(16, 0x5A));
    boot.on_call = [](const PspBoot::Call&) { return std::optional<std::uint64_t>(0); };
    boot.run(600 * kMillisecond);
    Allegrex& cpu = boot.kermit().cpu();
    CHECK(!boot.diag().stopped() && cpu.clock_hz() == 333'000'000);
    constexpr std::uint32_t kBack = 0x08B00000;  // free memory of the user's: a loop
    boot.set_word(kBack, 0x1000FFFF);
    boot.set_word(kBack + 4, 0);
    const auto call = [&](std::uint32_t at, std::vector<std::uint32_t> arguments) {
        for (std::size_t n = 0; n < arguments.size(); n++)
            cpu.gpr[4 + n] = arguments[n];
        cpu.gpr[27] = 0;  // k1: the kernel calls, not a program
        cpu.gpr[31] = 0x80000000 | kBack;
        cpu.set_pc(at);
        for (int ms = 0; ms < 500 && (cpu.pc() & ~4u) != (0x80000000 | kBack); ms++) {
            boot.run(kMillisecond);
            if (boot.diag().stopped())
                throw TestFailure(boot.diag().report().kind + ": " + boot.diag().report().detail);
        }
        CHECK((cpu.pc() & ~4u) == (0x80000000 | kBack));
        return cpu.gpr[2];
    };
    // scePowerSetClockFrequency, and the core's and the bus's clock as the kernel has them.
    const std::uint32_t set = exported(boot, 0x737486F2), core = exported(boot, 0xFDB5BFE9),
                        bus = exported(boot, 0xBD681969);
    CHECK(call(core, {}) == 333 && call(bus, {}) == 166);
    const struct {
        std::uint32_t pll, core, bus, setting;
    } wanted[] = {{222, 222, 111, 3}, {333, 333, 166, 5}, {266, 266, 133, 4},
                  {333, 222, 111, 5}, {190, 190, 95, 2},  {333, 333, 166, 5}};
    for (const auto& w : wanted) {
        CHECK(call(set, {w.pll, w.core, w.bus}) == 0);
        std::uint32_t pll = 0;
        CHECK(boot.kermit().bus().bus().read(pspmap::sysreg + 0x68, 4, pll) && pll == w.setting);
        // The dividers do not always hit the mark, and the kernel cuts off what is behind the
        // point. The machine's clock is the one the kernel believes in.
        const std::uint32_t now = call(core, {}), now_bus = call(bus, {});
        CHECK(now == cpu.clock_hz() / 1'000'000);
        CHECK((now == w.core || now == w.core - 1) && (now_bus == w.bus || now_bus == w.bus - 1));
    }
}

}  // namespace

void register_psp_kernel_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["psp_kernel_without_keys"] = psp_kernel_without_keys;
    tests["psp_kernel_starts"] = psp_kernel_starts;
    tests["psp_kernel_drivers"] = psp_kernel_drivers;
    tests["psp_kernel_clocks"] = psp_kernel_clocks;
}
