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
    const auto sm = fs / "os0/sm/compat_sm.elf", pcbc = fs / "os0/kd/pcbc.elf", pcff = fs / "vs0/app/NPXS10028/pcff.elf";
    for (const auto& p : {sm, pcbc, pcff})
        if (!std::filesystem::exists(p))
            throw TestSkip("no " + p.string());
    const Bytes module = segment(sm, 0);
    constexpr std::size_t kRom = 0x11F0, kChallenge = 0x21F0, kAnswer = 0x11B0;  // of 3.65
    const auto part = [&](std::size_t at, std::size_t size) { return Bytes(module.begin() + at, module.begin() + at + size); };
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

}  // namespace

void register_psp_kernel_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["psp_kernel_without_keys"] = psp_kernel_without_keys;
    tests["psp_kernel_starts"] = psp_kernel_starts;
    tests["psp_kernel_drivers"] = psp_kernel_drivers;
}
