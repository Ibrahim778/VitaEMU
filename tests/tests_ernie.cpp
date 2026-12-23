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
#include "hw/syscon/k0r_i2c.h"
#include "hw/syscon/k0r_registers.h"
#include "hw/syscon/k0r_timers.h"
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

// --- timers and I2C --------------------------------------------------------------------

struct DeviceRig : ChipRig {
    K0rTimers timers{registers, unit, scheduler, diag};
    K0rRtc rtc{registers, unit, scheduler, diag};
    K0rI2c i2c{registers, unit, scheduler, diag};

    // Moves on by this many clocks and says how often the vector was requested.
    int count(std::uint16_t vector, std::uint64_t clocks) {
        int n = 0;
        const Picoseconds end = scheduler.now() + clocks * kK0rClock;
        while (scheduler.now() < end) {
            const Picoseconds next = scheduler.until_next_event();
            scheduler.advance(std::min(next, end - scheduler.now()));
            n += requested(vector);
            unit.accept(vector);
        }
        return n;
    }
    bool stopped_at(const char* name) { return diag.stopped() && diag.report().detail.rfind(std::string(name) + ": ", 0) == 0; }
};

void k0r_timer_repeats() {
    DeviceRig rig;
    rig.w(0xF01DE, 0xF0, 2);
    rig.w(0xF01C8, 0, 2);
    rig.w(0xFFF70, 0x7D00, 2);
    rig.w(0xF01DA, 1, 2);
    CHECK(rig.r(0xF01DA, 2) == 0 && rig.r(0xF01C0, 2) == 0x7D00);
    CHECK(rig.count(0x56, 100) == 0 && rig.r(0xF01C0, 2) == 0x7C9C);
    CHECK(rig.count(0x56, 31'900) == 0);
    CHECK(rig.count(0x56, 1) == 1);
    CHECK(rig.count(0x56, 32'000) == 0 && rig.count(0x56, 1) == 1);
    CHECK(rig.count(0x56, 32'001 * 10) == 10 && !rig.diag.stopped());
}

void k0r_timer_counts_once() {
    DeviceRig rig;
    rig.w(0xF01B6, 0x80, 2);
    rig.w(0xF0196, 0x8008, 2);
    rig.w(0xFFF66, 0, 2);
    rig.w(0xF01B2, 8, 2);
    CHECK(rig.count(0x32, 255) == 0 && rig.count(0x32, 1) == 1 && rig.count(0x32, 1'000'000) == 0);
    rig.w(0xFFF66, 9, 2);
    rig.w(0xF01B2, 8, 2);
    CHECK(rig.count(0x32, 2'559) == 0 && rig.count(0x32, 1) == 1 && rig.count(0x32, 1'000'000) == 0);
}

void k0r_timer_stop_and_restart() {
    DeviceRig rig;
    rig.w(0xF0196, 8, 2);
    rig.w(0xFFF66, 99, 2);
    rig.w(0xF01B2, 8, 2);
    CHECK(rig.count(0x32, 50) == 0);
    rig.w(0xF01B4, 8, 2);
    CHECK(rig.count(0x32, 10'000) == 0);
    rig.w(0xF01B2, 8, 2);
    CHECK(rig.count(0x32, 50) == 0);
    rig.w(0xF01B2, 8, 2);
    CHECK(rig.count(0x32, 99) == 0 && rig.count(0x32, 1) == 1 && rig.count(0x32, 10'000) == 0);

    rig.w(0xFFF64, 99, 2);  // TM02 repeats
    rig.w(0xF01B2, 4, 2);
    CHECK(rig.count(0x30, 50) == 0);
    rig.w(0xFFF64, 9, 2);
    CHECK(rig.count(0x30, 49) == 0 && rig.count(0x30, 1) == 1 && rig.count(0x30, 100) == 10);
}

void k0r_timer_refusals() {
    {
        DeviceRig rig;
        rig.w(0xF01B2, 1, 2);
        CHECK(rig.stopped_at("TS0"));
    }
    {
        DeviceRig rig;
        rig.w(0xF0196, 4, 2);
        rig.w(0xF01B2, 8, 2);
        CHECK(rig.stopped_at("TMR03"));
    }
    {
        DeviceRig rig;
        rig.w(0xF0194, 0x8001, 2);
        CHECK(!rig.diag.stopped());
        rig.w(0xF01B2, 4, 2);
        CHECK(rig.stopped_at("TMR02"));
    }
}

void k0r_rtc() {
    DeviceRig rig;
    rig.w(0xFFF9D, 0x09);
    CHECK(rig.count(0x36, 8'000'000) == 0);
    rig.w(0xFFF9D, 0x89);
    CHECK(rig.count(0x36, 3'999'999) == 0 && rig.count(0x36, 1) == 1);
    rig.w(0xFFF9D, 0x89);  // again: it goes on as it was
    CHECK(rig.count(0x36, 12'000'000) == 3);
    rig.w(0xFFF9D, 0x09);
    CHECK(rig.count(0x36, 8'000'000) == 0);
    rig.w(0xFFF92, 0);
    CHECK(!rig.readable(0xFFF92) && !rig.diag.stopped());
    rig.w(0xFFF9E, 1);
    CHECK(rig.r(0xFFF9E) == 3);
    rig.w(0xFFF9D, 0x8A);
    CHECK(rig.stopped_at("RTCC0"));
}

void k0r_i2c_nobody() {
    DeviceRig rig;
    const auto start = [&](unsigned address) {
        rig.w(0xF0230, 0x8C);
        rig.w(0xF0230, 0x8E);
        rig.w(0xFFF50, address);
    };
    rig.w(0xF0232, 0x0B);
    rig.w(0xF0233, 0x08);
    rig.w(0xF0230, 0x9C);
    rig.w(0xF0230, 0x9D);
    CHECK(rig.count(0x2A, 18) == 0 && rig.count(0x2A, 1) == 1);
    start(0xD0);
    CHECK(rig.count(0x2A, 170) == 0 && rig.count(0x2A, 1) == 1 && rig.r(0xFFF51) == 0x88);
    CHECK(!rig.trace.empty() && rig.trace.back().find("I2C: no device at 0xD0") != std::string::npos);
    rig.w(0xF0230, 0x8D);
    CHECK(rig.count(0x2A, 10'000) == 0 && rig.r(0xF0230) == 0x8C && rig.r(0xFFF51) == 0);
    start(0xD1);
    CHECK(rig.count(0x2A, 171) == 1 && rig.r(0xFFF51) == 0x80 && !rig.diag.stopped());
    CHECK(!rig.readable(0xFFF50));
    rig.w(0xFFF50, 0x5A);
    CHECK(rig.stopped_at("IICA") && rig.diag.report().detail.find("5A") == std::string::npos);
    DeviceRig other;
    other.w(0xF0230, 0xAC);
    CHECK(other.stopped_at("IICCTL0"));
}

}  // namespace

void register_ernie_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["nvs_journal_layout"] = nvs_journal_layout;
    tests["nvs_journal_reads_back"] = nvs_journal_reads_back;
    tests["kept_ram_layout"] = kept_ram_layout;
    tests["k0r_register_table"] = k0r_register_table;
    tests["k0r_interrupt_registers"] = k0r_interrupt_registers;
    tests["k0r_pin_edges"] = k0r_pin_edges;
    tests["k0r_timer_repeats"] = k0r_timer_repeats;
    tests["k0r_timer_counts_once"] = k0r_timer_counts_once;
    tests["k0r_timer_stop_and_restart"] = k0r_timer_stop_and_restart;
    tests["k0r_timer_refusals"] = k0r_timer_refusals;
    tests["k0r_rtc"] = k0r_rtc;
    tests["k0r_i2c_nobody"] = k0r_i2c_nobody;
}
