// The syscon's chip around its processor: storage, registers, timers, I2C, the flash
// library and the board, first by themselves and then under the real firmware.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/syscon/k0r_interrupt_unit.h"
#include "hw/syscon/k0r_registers.h"
#include "hw/syscon/nvs_journal.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

Bytes ramp(std::size_t n, unsigned first = 0) {
    Bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i + i / 251);
    return b;
}
bool erased(ByteSpan data) {
    return std::all_of(data.begin(), data.end(), [](std::uint8_t b) { return b == 0xFF; });
}

// --- storage -------------------------------------------------------------------------

void nvs_journal_layout() {
    const Bytes nvs = ramp(0xB60, 7), j = make_nvs_journal(nvs);
    CHECK(j.size() == 0x4000);
    CHECK(rd32(j, 0) == 0x55555500 && rd32(j, 0x400) == 0x55555555 && rd32(j, 0x800) == 0x55555555 && rd32(j, 0xC00) == 0x55555555);
    for (std::size_t block = 0; block < 16; ++block) {
        CHECK(rd32(j, block * 0x400 + 4) == 0xFFFFFFFF);
        if (block < 4) {
            CHECK(j[block * 0x400 + 0x3E8] == 2 && erased(sub(j, block * 0x400 + 0x3E9, 0x17)));
        } else {
            CHECK(rd32(j, block * 0x400) == (block < 8 ? 0xFFFFFFFF : 0xAAAAAAAA));
            CHECK(erased(sub(j, block * 0x400 + 8, 0x3F8)));
        }
    }
    CHECK(j[8] == nvs[0] && j[0x3E7] == nvs[0x3DF] && j[0x408] == nvs[0x3E0]);
    CHECK(j[0x800 + 8 + 0xB5F - 2 * 0x3E0] == nvs[0xB5F]);
    CHECK(erased(sub(j, 0x800 + 8 + 0xB60 - 2 * 0x3E0, 0x3E0 - (0xB60 - 2 * 0x3E0))) && erased(sub(j, 0xC08, 0x3E0)));
    CHECK(throws<FormatError>([] { (void)make_nvs_journal(Bytes(0xB5F)); }));
    CHECK(throws<FormatError>([] { (void)make_nvs_journal(Bytes(0xB61)); }));
}

void nvs_journal_reads_back() {
    const Bytes nvs = ramp(0xB60, 7);
    Bytes want = nvs;
    want.resize(kNvsStoreSize, 0xFF);
    Bytes j = make_nvs_journal(nvs);
    CHECK(read_nvs_journal(j) == want);
    const auto entry = [&](std::size_t block, std::size_t n, unsigned record, std::uint8_t fill, bool written) {
        const std::size_t at = block * 0x400 + 8 + n * 40;
        wr16(j, at, static_cast<std::uint16_t>(record));
        std::fill_n(j.begin() + at + 4, 32, fill);
        if (written)
            wr32(j, at + 36, 0xFF00FFFF);
    };
    entry(8, 0, 5, 0x11, true);
    entry(8, 1, 122, 0x22, true);
    entry(9, 0, 5, 0x33, true);
    entry(9, 1, 5, 0x44, false);
    std::fill_n(want.begin() + 5 * 32, 32, std::uint8_t{0x33});
    std::fill_n(want.begin() + 122 * 32, 32, std::uint8_t{0x22});
    CHECK(read_nvs_journal(j) == want);

    Bytes broken = j;
    std::fill_n(broken.begin() + 0x800, 0x400, std::uint8_t{0xFF});
    CHECK(throws<FormatError>([&] { (void)read_nvs_journal(broken); }));
    broken = j;
    wr32(broken, 9 * 0x400, 0x55555555);
    CHECK(throws<FormatError>([&] { (void)read_nvs_journal(broken); }));
    CHECK(throws<FormatError>([] { (void)read_nvs_journal(Bytes(0x3FFF)); }));
}

void kept_ram_layout() {
    const Bytes pad = ramp(0x100, 3), kept = make_kept_ram(pad);
    CHECK(kept.size() == 0x10E && rd16(kept, 0) == 0xA55A);
    CHECK(std::equal(pad.begin(), pad.end(), kept.begin() + 0x0E));
    CHECK(std::all_of(kept.begin() + 4, kept.begin() + 0x0E, [](std::uint8_t b) { return b == 0; }));
    CHECK(rd16(kept, 2) == ((0xFFFF - std::accumulate(kept.begin() + 4, kept.begin() + 0x100, 0u)) & 0xFFFF));
    CHECK(throws<FormatError>([] { (void)make_kept_ram(Bytes(0xFF)); }));
}

// --- registers and interrupts ----------------------------------------------------------

// The table on a bus, with the interrupt unit and a clock, and no processor.
struct ChipRig {
    Diagnostics diag;
    std::vector<std::string> trace;
    K0rRegisters registers{diag};
    int holds = 0;
    K0rInterruptUnit unit{registers, [this] { ++holds; }};
    Scheduler scheduler;
    Bus bus;

    ChipRig() {
        diag.enable(Channel::Syscon, true);
        diag.set_sink([this](const std::string& line) { trace.push_back(line); });
        registers.map(bus);
    }
    ChipRig(const ChipRig&) = delete;
    std::uint32_t r(std::uint32_t addr, unsigned size = 1) {
        std::uint32_t v = 0;
        CHECK(bus.read(addr, size, v));
        return v;
    }
    void w(std::uint32_t addr, std::uint32_t v, unsigned size = 1) { CHECK(bus.write(addr, size, v)); }
    bool readable(std::uint32_t addr, unsigned size = 1) {
        std::uint32_t v = 0;
        return bus.read(addr, size, v);
    }
    bool requested(std::uint16_t vector) {
        const unsigned bit = (vector - 4u) / 2;
        const std::uint32_t words[] = {0xFFFE0, 0xFFFE2, 0xFFFD0};
        return registers.value(words[bit / 16]) >> bit % 16 & 1;
    }
};

void k0r_register_table() {
    ChipRig rig;
    std::vector<std::pair<unsigned, unsigned>> seen;
    rig.registers.add(0xF0190, {.name = "WORD", .size = 2, .reset = 0x1234, .write = [&](std::uint16_t v, std::uint16_t old) { seen.emplace_back(v, old); }});
    rig.registers.add(0xF0192, {.name = "LOW"});
    rig.registers.add(0xF0193, {.name = "HIGH"});
    rig.registers.add(0xF0194, {.name = "HIDDEN", .readable = false});
    rig.registers.add(0xF0196, {.name = "WHOLE", .size = 2, .whole = true});
    rig.registers.add(0xF0198, {.name = "LIVE", .read = [] { return std::uint16_t{0x77}; }});
    CHECK(rig.r(0xF0190, 2) == 0x1234 && rig.r(0xF0190) == 0x34 && rig.r(0xF0191) == 0x12);
    rig.w(0xF0190, 0xABCD, 2);
    rig.w(0xF0191, 0x55);
    rig.w(0xF0190, 0x66);
    CHECK((seen == std::vector<std::pair<unsigned, unsigned>>{{0xABCD, 0x1234}, {0x55CD, 0xABCD}, {0x5566, 0x55CD}}));
    CHECK(rig.registers.value(0xF0190) == 0x5566);
    CHECK(!rig.readable(0xF0192, 2) && !rig.bus.write(0xF0192, 2, 0) && !rig.readable(0xF0191, 2));
    CHECK(!rig.readable(0xF0194) && rig.bus.write(0xF0194, 1, 5));
    CHECK(!rig.readable(0xF0196) && !rig.bus.write(0xF0197, 1, 0) && rig.readable(0xF0196, 2));
    rig.w(0xF0198, 5);
    CHECK(rig.r(0xF0198) == 0x77 && rig.registers.value(0xF0198) == 5);
    CHECK(!rig.readable(0xF0500) && !rig.bus.write(0xFFF0A, 1, 0));
    CHECK(throws<std::logic_error>([&] { rig.registers.add(0xF0191, {.name = "AGAIN"}); }));
    CHECK(throws<std::logic_error>([&] { rig.registers.add(0xF0501, {.name = "ODD", .size = 2}); }));
    CHECK(throws<std::logic_error>([&] { rig.registers.add(0xF1000, {.name = "OUTSIDE"}); }));
    rig.registers.unsupported(0xF0196, "why");
    CHECK(rig.diag.report().kind == "unsupported register use" && rig.diag.report().detail == "WHOLE: why");
}

void k0r_interrupt_registers() {
    ChipRig rig;
    rig.unit.request(0x56);
    CHECK(rig.r(0xFFFD1) == 2 && !rig.unit.pending() && !rig.unit.highest());
    CHECK(rig.holds == 0);
    rig.w(0xFFFD5, 0xFD);
    CHECK(rig.holds == 1);
    CHECK(rig.unit.pending() && rig.unit.highest()->vector == 0x56 && rig.unit.highest()->level == 3);
    rig.w(0xFFFD8, 0xFDFF, 2);
    CHECK(rig.unit.highest()->level == 2);
    rig.w(0xFFFE4, 0, 2);
    rig.w(0xFFFE6, 0, 2);
    rig.unit.request(0x2A);
    CHECK(rig.unit.highest()->vector == 0x56);  // 0x2A is at level 3
    const unsigned bit = (0x2A - 4) / 2 - 16;
    rig.w(0xFFFEA, 0xFFFF & ~(1u << bit), 2);
    CHECK(rig.unit.highest()->vector == 0x2A && rig.unit.highest()->level == 2);
    rig.w(0xFFFEE, 0xFFFF & ~(1u << bit), 2);
    CHECK(rig.unit.highest()->level == 0);
    rig.unit.accept(0x2A);
    CHECK(rig.unit.highest()->vector == 0x56 && !rig.requested(0x2A));
    const int before = rig.holds;
    rig.w(0xFFFD1, 0);
    CHECK(!rig.unit.pending() && rig.holds == before + 1);
    rig.w(0xFFFE0, 4);  // a request made by writing
    CHECK(rig.unit.highest()->vector == 0x08);
    CHECK(rig.r(0xFFFE0, 2) == 4 && rig.holds == before + 2);
    CHECK(throws<std::logic_error>([&] { rig.unit.request(0x64); }));
    CHECK(throws<std::logic_error>([&] { rig.unit.request(0x09); }));
}

void k0r_pin_edges() {
    ChipRig rig;
    rig.unit.pin_edge(1, true);
    rig.unit.pin_edge(1, false);
    CHECK(!rig.requested(0x0A));
    rig.w(0xFFF39, 2);
    rig.unit.pin_edge(1, true);
    CHECK(!rig.requested(0x0A));
    rig.unit.pin_edge(1, false);
    CHECK(rig.requested(0x0A));
    rig.w(0xFFFE0, 0, 2);
    rig.w(0xFFF39, 0);
    rig.w(0xFFF38, 0x22);
    rig.unit.pin_edge(1, false);
    CHECK(!rig.requested(0x0A));
    rig.unit.pin_edge(1, true);
    rig.unit.pin_edge(5, true);
    CHECK(rig.requested(0x0A) && rig.requested(0x12));
}

}  // namespace

void register_ernie_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["nvs_journal_layout"] = nvs_journal_layout;
    tests["nvs_journal_reads_back"] = nvs_journal_reads_back;
    tests["kept_ram_layout"] = kept_ram_layout;
    tests["k0r_register_table"] = k0r_register_table;
    tests["k0r_interrupt_registers"] = k0r_interrupt_registers;
    tests["k0r_pin_edges"] = k0r_pin_edges;
}
