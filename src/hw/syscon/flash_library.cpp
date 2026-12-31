#include "hw/syscon/flash_library.h"

#include <algorithm>
#include <iterator>

namespace vitaemu {
namespace {

constexpr std::uint32_t kPfcmd = 0xFFFC0, kFlpmc = 0xFFFC4;
constexpr std::uint32_t kAddress = 0xF0800, kAddressHigh = 0xF0802, kCount = 0xF0803, kPointer = 0xF0804;
constexpr std::uint8_t kNormal = 0x0C, kProgramming = 0x1D;
constexpr unsigned kBank3 = 0x28;  // the two bank bits of PSW
constexpr std::uint32_t kOsmc = 0xF00F3;

// "78K0R/Ix3, Lx3, Kx3 ... Flash Memory Self Programming", U19484EE2V0AN00: a function's shortest time
// (tables 7-17 and 7-18), and how long an interrupt may wait in it (7-1 and 7-2), as clocks and
// microseconds. The first of two is for FSEL = 0. Writing takes `word` more for each word.
struct Time {
    unsigned clocks, us;
};
constexpr struct {
    unsigned command;
    Time whole[2], piece[2];
} kTimes[] = {
    {3, {{39286, 8076}, {39758, 8068}}, {{1570, 86}, {19240, 80}}},
    {6, {{71597, 1248}, {71833, 1244}}, {{1043, 36}, {1397, 30}}},
    {8, {{33656, 21}, {33892, 17}}, {{918, 33}, {1272, 27}}},
    {0x17, {{6449, 35}, {6921, 26}}, {{1152, 63}, {1506, 57}}},
};
constexpr Time kWord{388, 29};
constexpr unsigned kAround = 700;  // of the clocks, the function's own instructions before and after the call

}  // namespace

FlashLibrary::FlashLibrary(std::span<std::uint8_t> flash, std::span<const std::uint8_t> ram, K0rRegisters& registers,
                           K0rCpu& cpu, Diagnostics& diagnostics)
    : flash_(flash), ram_(ram), registers_(registers), cpu_(cpu), diag_(diagnostics) {
    registers_.add(0xFFFBE, {.name = "BECTL"});
    registers_.add(kPfcmd, {.name = "PFCMD",
                            .write =
                                [this](std::uint16_t value, std::uint16_t) {
                                    unlocked_ = 1;
                                    if (value != 0xA5)
                                        registers_.unsupported(kPfcmd, "it takes only the value that unlocks FLPMC");
                                },
                            .readable = false});
    registers_.add(kFlpmc, {.name = "FLPMC", .reset = kNormal, .write = [this](std::uint16_t value, std::uint16_t old) {
                                mode(value, old);
                            }});
    registers_.add(kAddress, {.name = "FSLADDR", .size = 2});
    registers_.add(kAddressHigh, {.name = "FSLADDRH"});
    registers_.add(kCount, {.name = "FSLCNT"});
    registers_.add(kPointer, {.name = "FSLPTR", .size = 2});
    registers_.add(0xF0806, {.name = "FSLPTRH"});
    cpu_.set_rom_call(kEntry, [this] { call(); });
}

void FlashLibrary::mode(std::uint16_t value, std::uint16_t old) {
    registers_.set(kFlpmc, old);
    const unsigned step = unlocked_;
    unlocked_ = 0;
    if (step == 0) {
        registers_.unsupported(kFlpmc, "written without PFCMD before it");
        return;
    }
    if (step == 1) {
        asked_ = static_cast<std::uint8_t>(value);
    } else if (value != (step == 2 ? asked_ ^ 0xFF : asked_)) {
        registers_.unsupported(kFlpmc, "its three writes do not agree");
        return;
    }
    if (step == 3) {
        registers_.set(kFlpmc, asked_);
    } else {
        unlocked_ = step + 1;
    }
}

void FlashLibrary::refuse(const std::string& why) { diag_.stop("unsupported flash call", why); }

bool FlashLibrary::over(unsigned command) {
    const auto* t = std::ranges::find_if(kTimes, [&](const auto& row) { return row.command == command; });
    if (!clock_ || t == std::end(kTimes))
        return true;
    const unsigned fast = registers_.value(kOsmc) & 1;
    const unsigned words = command == 0x17 ? registers_.value(kCount) : 0;
    const auto clocks = [&](std::uint64_t n, std::uint64_t us) { return n + us * 1'000'000 / *clock_; };
    const Time& whole = t->whole[fast];
    const Time& piece = t->piece[fast];
    return cpu_.rom_takes(clocks(whole.clocks - kAround + words * kWord.clocks, whole.us + words * kWord.us),
                          clocks(piece.clocks, piece.us));
}

void FlashLibrary::call() {
    if (registers_.value(kFlpmc) != kProgramming) {
        refuse("the flash is not in its programming mode");
        return;
    }
    if ((cpu_.psw() & kBank3) != kBank3) {
        refuse("register bank 3 is not selected");
        return;
    }
    if (over(cpu_.reg(2)))
        cpu_.set_reg(3, run(cpu_.reg(2)));
}

std::uint8_t FlashLibrary::run(unsigned command) {
    if (command == 0 || command == 2)
        return 0;
    if (command == 0x17) {
        write();
        return 0;
    }
    if (command != 3 && command != 6 && command != 8) {
        refuse("command " + std::to_string(command));
        return 0;
    }
    const unsigned block = registers_.value(kCount) + (registers_.value(kPointer) & 0xFFu) * 0x100;
    if (block < kFirstBlock || block > kLastBlock) {
        refuse("command " + std::to_string(command) + " for block " + std::to_string(block));
        return 0;
    }
    const auto bytes = flash_.subspan(block * kBlockSize, kBlockSize);
    if (command == 8)
        return std::ranges::all_of(bytes, [](std::uint8_t b) { return b == 0xFF; }) ? 0 : 0x1B;
    if (command == 3) {
        std::ranges::fill(bytes, std::uint8_t{0xFF});
        diag_.event(Channel::Syscon, "flash: block " + std::to_string(block) + " erased");
    }
    return 0;
}

void FlashLibrary::write() {
    const std::uint32_t to = registers_.value(kAddress) | static_cast<std::uint32_t>(registers_.value(kAddressHigh))
                                                              << 16;
    const std::uint32_t from = 0xF0000u + registers_.value(kPointer);
    const std::uint32_t words = registers_.value(kCount);
    const std::uint32_t size = 4 * words;
    if (words < 1 || words > 64) {
        refuse("a write of " + std::to_string(words) + " words");
        return;
    }
    if (to % 4 || to < kFirstBlock * kBlockSize || to + size > (kLastBlock + 1) * kBlockSize) {
        refuse("a write to where nothing may be written, block " + std::to_string(to / kBlockSize));
        return;
    }
    if (from < K0rCpu::kRamBase || from + size > K0rCpu::kRamBase + ram_.size()) {
        refuse("a write whose data is not in RAM");
        return;
    }
    const auto target = flash_.subspan(to, size);
    if (std::ranges::any_of(target, [](std::uint8_t b) { return b != 0xFF; })) {
        refuse("a write to flash that is not erased, block " + std::to_string(to / kBlockSize));
        return;
    }
    const auto source = ram_.subspan(from - K0rCpu::kRamBase, size);
    std::ranges::copy(source, target.begin());
    diag_.event(Channel::Syscon,
                "flash: " + std::to_string(size) + " bytes written in block " + std::to_string(to / kBlockSize));
}

void FlashLibrary::state(State& s) {
    s.value(unlocked_);
    s.value(asked_);
}

}  // namespace vitaemu
