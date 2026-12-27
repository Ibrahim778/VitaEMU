// The 78K0R interpreter: every instruction of the manual, with flags and clocks.
// Registered from tests.cpp through register_k0r_tests.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <set>
#include <string>

#include "cpu/rl78/k0r_table.h"
#include "firmware/installer.h"
#include "firmware/keys.h"
#include "firmware/keys_page.h"
#include "firmware/syscon_update.h"
#include "k0r_case.h"

using namespace vitaemu;

namespace {

constexpr K0rMap kMaps[] = {K0rMap::First, K0rMap::After61, K0rMap::After71, K0rMap::After31};

void k0r_table_counts() {
    const int rows[] = {250, 227, 243, 191};
    const int with_es[] = {79, 36, 72, 24};
    std::set<std::string> texts;
    for (int m = 0; m < 4; ++m) {
        int n = 0, es = 0;
        for (int op = 0; op < 256; ++op) {
            const K0rInsn* insn = k0r_decode(kMaps[m], static_cast<std::uint8_t>(op));
            if (!insn)
                continue;
            ++n;
            es += insn->es;
            CHECK(insn->length >= (m ? 2 : 1) && insn->length <= 4);
            CHECK(insn->clocks >= 1);
            CHECK(insn->flash_clocks == 0 || insn->flash_clocks > insn->clocks);
            CHECK(texts.insert(insn->text).second);
        }
        std::printf("map %d: %d instructions, %d with ES:\n", m, n, es);
        CHECK(n == rows[m]);
        CHECK(es == with_es[m]);
    }
    for (int op : {0x11, 0x21, 0x31, 0x61, 0x71, 0xFF})
        CHECK(!k0r_decode(K0rMap::First, static_cast<std::uint8_t>(op)));
    for (int op : {0x19, 0x39, 0x83, 0x88, 0x98, 0xBA, 0xF1})
        CHECK(!k0r_decode(K0rMap::After61, static_cast<std::uint8_t>(op)));
    for (int op : {0x90, 0xA8, 0xF8})
        CHECK(!k0r_decode(K0rMap::After71, static_cast<std::uint8_t>(op)));
    for (int op : {0x06, 0x07, 0x0A, 0x0F, 0x87, 0xF8})
        CHECK(!k0r_decode(K0rMap::After31, static_cast<std::uint8_t>(op)));
}

void k0r_table_rows() {
    constexpr K0rMap m1 = K0rMap::First, m61 = K0rMap::After61, m71 = K0rMap::After71, m31 = K0rMap::After31;
    const struct {
        K0rMap map;
        int op;
        const char* text;
        int length, clocks, flash_clocks;
        bool es;
    } rows[] = {
        {m1, 0x00, "NOP", 1, 1, 0, false},
        {m1, 0x40, "CMP !addr16, #byte", 4, 1, 4, true},
        {m1, 0x6D, "OR A, [HL]", 1, 1, 4, true},
        {m1, 0x1A, "ADDC saddr, #byte", 3, 2, 0, false},
        {m1, 0x4A, "CMP saddr, #byte", 3, 1, 0, false},
        {m1, 0x79, "MOVW AX, word[BC]", 3, 1, 4, true},
        {m1, 0xB2, "DECW !addr16", 3, 2, 0, true},
        {m1, 0xCB, "MOVW sfrp, #word", 4, 1, 0, false},
        {m1, 0xD7, "RET", 1, 6, 0, false},
        {m1, 0xDF, "BNZ $addr20", 2, 2, 0, false},
        {m1, 0xEC, "BR !!addr20", 4, 3, 0, false},
        {m61, 0x90, "ADDC A, [HL + B]", 2, 1, 4, true},
        {m61, 0xAA, "XCH A, !addr16", 4, 2, 0, true},
        {m61, 0x94, "CALLT [0082H]", 2, 5, 0, false},
        {m61, 0xC3, "BH $addr20", 3, 2, 0, false},
        {m61, 0xDE, "CMPS X, [HL + byte]", 3, 1, 4, true},
        {m71, 0x38, "CLR1 !addr16.3", 4, 2, 0, true},
        {m71, 0xB4, "MOV1 CY, [HL].3", 2, 1, 4, true},
        {m71, 0xC0, "NOT1 CY", 2, 1, 0, false},
        {m31, 0x52, "BT saddr.5, $addr20", 4, 3, 0, false},
        {m31, 0xD5, "BF [HL].5, $addr20", 3, 3, 6, true},
        {m31, 0xFE, "SHRW AX, 15", 2, 1, 0, false},
    };
    for (const auto& row : rows) {
        const K0rInsn* insn = k0r_decode(row.map, static_cast<std::uint8_t>(row.op));
        if (!insn || std::string(insn->text) != row.text || insn->length != row.length || insn->clocks != row.clocks ||
            insn->flash_clocks != row.flash_clocks || insn->es != row.es)
            throw TestFailure(std::string("table row for ") + row.text + ": " + (insn ? insn->text : "none"));
    }
}

// Offsets are relative to `base`; what is written stays.
struct Registers : Device {
    K0rRig& rig;
    std::uint32_t base;
    Registers(K0rRig& r, std::uint32_t b) : rig(r), base(b) {}
    const char* name() const override { return "registers"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        rig.log.push_back({base + offset, size, false});
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= static_cast<std::uint32_t>(rig.regs[base + offset + i]) << 8 * i;
        return value;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        rig.log.push_back({base + offset, size, true});
        for (unsigned i = 0; i < size; ++i)
            rig.regs[base + offset + i] = static_cast<std::uint8_t>(value >> 8 * i);
    }
};

}  // namespace

K0rRig::K0rRig() {
    bus.map_device(0xF0000, 0x100, std::make_shared<Registers>(*this, 0xF0000));
    bus.map_device(0xFFF10, 0xF0, std::make_shared<Registers>(*this, 0xFFF10));
    cpu.reset();
}

std::uint8_t& K0rRig::at(std::uint32_t addr) {
    if (addr < K0rCpu::kFlashSize)
        return flash[addr];
    if (addr >= K0rCpu::kRamBase && addr < K0rCpu::kRamBase + K0rCpu::kRamSize)
        return ram[addr - K0rCpu::kRamBase];
    return regs[addr];
}

RunResult K0rRig::step(const char* bytes) {
    code(0x02000, hex(bytes));
    cpu.set_pc(0x02000);
    return cpu.run(1);
}

namespace {

enum class Variant { Plain, FlagsSet, Prefix };

void run_variant(const K0rCase& c, Variant variant, bool skipped) {
    const auto fail = [&](const std::string& what) {
        const char* names[] = {"", " (flags set)", " (ES:)"};
        throw TestFailure(c.text + names[static_cast<int>(variant)] + (skipped ? " (skipped)" : "") + ": " + what);
    };
    K0rRig rig;
    K0rState s;
    s.r = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    s.psw = variant == Variant::FlagsSet ? 0x57 : 0x06;
    s.es = 0x0F;
    s.sp = 0xFE00;
    c.before(s);
    std::uint32_t start = 0x02000;
    rig.code(start, c.code);
    if (variant == Variant::Prefix)
        rig.flash[--start] = 0x11;
    if (skipped) {  // SKC, with CY set
        rig.flash[--start] = 0xC8;
        rig.flash[--start] = 0x61;
        s.cy(true);
    }
    for (std::size_t i = 0; i < rig.ram.size(); ++i)
        rig.ram[i] = static_cast<std::uint8_t>(13 * i + 7);
    const auto store = [](K0rRig& to, const K0rState& from) {
        for (const auto& [addr, value] : from.mem)
            to.at(addr) = value;
        for (unsigned n = 0; n < 8; ++n)
            to.at(0xFFEF8 + n) = from.r[n];
    };
    store(rig, s);
    rig.cpu.set_psw(s.psw);
    rig.cpu.set_es(s.es);
    rig.cpu.set_cs(s.cs);
    rig.cpu.set_sp(s.sp);
    rig.cpu.set_pc(start);

    K0rState want = s;
    want.pc = 0x02000 + static_cast<std::uint32_t>(c.code.size());
    if (!skipped)
        c.after(want);
    K0rRig expected;
    expected.ram = rig.ram;
    expected.regs = rig.regs;
    store(expected, want);
    const std::uint64_t clocks = (skipped ? 2 : c.clocks) + (variant == Variant::Prefix ? 1 : 0);

    const RunResult result = rig.cpu.run(1);
    if (rig.diag.stopped())
        fail("stopped: " + rig.diag.report().kind + ", " + rig.diag.report().detail);
    if (result.reason != StopReason::Budget)
        fail("did not end by the budget");
    if (result.cycles != clocks)
        fail(std::to_string(result.cycles) + " clocks, not " + std::to_string(clocks));
    if (rig.cpu.pc() != want.pc)
        fail("pc " + std::to_string(rig.cpu.pc()) + ", not " + std::to_string(want.pc));
    if (rig.cpu.psw() != want.psw)
        fail("PSW " + std::to_string(rig.cpu.psw()) + ", not " + std::to_string(want.psw));
    if (rig.cpu.sp() != want.sp || rig.cpu.es() != want.es || rig.cpu.cs() != want.cs)
        fail("SP, ES or CS");
    for (std::size_t i = 0; i < rig.ram.size(); ++i)
        if (rig.ram[i] != expected.ram[i])
            fail("RAM at " + std::to_string(K0rCpu::kRamBase + i) + " is " + std::to_string(rig.ram[i]) + ", not " +
                 std::to_string(expected.ram[i]));
    for (const auto& [addr, value] : expected.regs)
        if (rig.regs[addr] != value)
            fail("device register");
    if (rig.cpu.instructions() != 1)
        fail("more than one instruction");
}

}  // namespace

void run_case(const K0rCase& c) {
    const std::uint8_t first = c.code.at(0);
    const K0rInsn* insn = first == 0x61   ? k0r_decode(K0rMap::After61, c.code.at(1))
                          : first == 0x71 ? k0r_decode(K0rMap::After71, c.code.at(1))
                          : first == 0x31 ? k0r_decode(K0rMap::After31, c.code.at(1))
                                          : k0r_decode(K0rMap::First, first);
    if (!insn || insn->text != c.text || insn->length != c.code.size())
        throw TestFailure("the table has " + std::string(insn ? insn->text : "nothing") + " for the case " + c.text);
    run_variant(c, Variant::Plain, false);
    if (c.keeps_flags)
        run_variant(c, Variant::FlagsSet, false);
    run_variant(c, Variant::Plain, true);
    if (insn->es) {
        run_variant(c, Variant::Prefix, false);
        run_variant(c, Variant::Prefix, true);
    }
}

namespace {

void run_cases(const std::vector<K0rCase>& cases) {
    for (const K0rCase& c : cases)
        run_case(c);
    std::printf("%zu cases\n", cases.size());
}

void k0r_transfers() { run_cases(transfer_cases()); }

void k0r_arithmetic() { run_cases(arithmetic_cases()); }

void k0r_bits() { run_cases(bit_cases()); }
void k0r_flow() { run_cases(flow_cases()); }

void k0r_skips() {
    const auto skip = [](K0rRig& rig, const char* bytes) {
        rig.cpu.set_psw(0x01);
        return rig.step(bytes);
    };
    K0rRig rig;  // MOV ES:!addr16, #byte: five bytes with the prefix
    CHECK(skip(rig, "61C811CF000000").cycles == 3 && rig.cpu.pc() == 0x02007 && rig.cpu.instructions() == 1);
    CHECK(rig.log.empty());
    CHECK(skip(rig, "61C861C8").cycles == 2 && rig.cpu.pc() == 0x02004);  // a skipped skip skips nothing
    // What cannot run cannot be skipped either, and the report names its address.
    for (const char* code : {"61C821", "61C86119", "61C81100"}) {
        K0rRig bad;
        CHECK(skip(bad, code).reason == StopReason::Fault);
        CHECK(bad.diag.report().kind == "unknown instruction" && bad.diag.report().pc == 0x02002);
    }
}

void k0r_every_opcode_has_a_case() {
    std::set<std::pair<K0rMap, std::uint8_t>> covered;
    for (const auto& cases : {transfer_cases(), arithmetic_cases(), bit_cases(), flow_cases()})
        for (const K0rCase& c : cases) {
            const std::uint8_t first = c.code.at(0);
            if (first == 0x61 || first == 0x71 || first == 0x31)
                covered.emplace(first == 0x61   ? K0rMap::After61
                                : first == 0x71 ? K0rMap::After71
                                                : K0rMap::After31,
                                c.code.at(1));
            else
                covered.emplace(K0rMap::First, first);
        }
    std::set<std::string> left;
    for (const K0rMap map : {K0rMap::First, K0rMap::After61, K0rMap::After71, K0rMap::After31})
        for (unsigned opcode = 0; opcode < 256; ++opcode) {
            const K0rInsn* insn = k0r_decode(map, static_cast<std::uint8_t>(opcode));
            if (!insn || covered.count({map, static_cast<std::uint8_t>(opcode)}))
                continue;
            std::printf("no case: %s\n", insn->text);
            left.insert(insn->text);
        }
    // These have tests of their own.
    CHECK(left == (std::set<std::string>{"BRK", "RETI", "RETB", "HALT", "STOP"}));
}

// A read, a change and a write are one access each, of the operand's size.
void k0r_register_devices() {
    const auto accesses = [](const char* code) {
        K0rRig rig;
        rig.rp(3, 0);
        CHECK(rig.step(code).reason == StopReason::Budget);
        return rig.log;
    };
    using Log = std::vector<K0rAccess>;
    CHECK(accesses("A01000") == (Log{{0xF0010, 1, false}, {0xF0010, 1, true}}));  // INC !addr16
    CHECK(accesses("0A1001") == (Log{{0xFFF10, 1, false}, {0xFFF10, 1, true}}));  // ADD saddr, #byte
    CHECK(accesses("A21000") == (Log{{0xF0010, 2, false}, {0xF0010, 2, true}}));  // INCW !addr16
    CHECK(accesses("4A1001") == (Log{{0xFFF10, 1, false}}));                      // CMP saddr, #byte
    CHECK(accesses("40100001") == (Log{{0xF0010, 1, false}}));                    // CMP !addr16, #byte
    CHECK(accesses("61DE10") == (Log{{0xF0010, 1, false}}));                      // CMPS X, [HL + byte]
}

void k0r_reset() {
    K0rRig rig;
    rig.flash[0] = 0x45;
    rig.flash[1] = 0x23;
    rig.cpu.set_psw(0xFF);
    rig.cpu.set_sp(0xFE00);
    rig.cpu.set_es(1);
    rig.cpu.set_cs(1);
    rig.cpu.reset();
    CHECK(rig.cpu.pc() == 0x2345 && rig.cpu.psw() == 0x06 && rig.cpu.sp() == 0);
    CHECK(rig.cpu.es() == 0x0F && rig.cpu.cs() == 0 && rig.cpu.pmc() == 0);
    CHECK(rig.cpu.cycles() == 0 && rig.cpu.instructions() == 0 && !rig.cpu.sleeping() && !rig.cpu.reset_requested());
    // The banks: 3 is lowest, and the selected one is what the program sees.
    for (unsigned bank = 0; bank < 4; ++bank)
        rig.at(0xFFEF8 - 8 * bank + 1) = static_cast<std::uint8_t>(0xA0 + bank);
    for (unsigned bank = 0; bank < 4; ++bank) {
        rig.cpu.set_psw(static_cast<std::uint8_t>((bank & 1) << 3 | (bank & 2) << 4));
        CHECK(rig.cpu.reg(1) == 0xA0 + bank);
    }
    Bytes ram(16);
    CHECK(throws<std::logic_error>([&] { K0rCpu bad(rig.flash, ram, rig.bus, rig.diag); }));
    CHECK(
        throws<std::logic_error>([&] { K0rCpu bad(ByteSpan(rig.flash).first(0x20000), rig.ram, rig.bus, rig.diag); }));
}

void k0r_addresses() {
    {
        K0rRig rig;  // MOV A, !1234H in the mirror
        rig.flash[0x01234] = 0x5A;
        rig.flash[0x11234] = 0xA5;
        CHECK(rig.step("8F3412").cycles == 4 && rig.cpu.reg(1) == 0x5A);
        rig.step("CEFE01");
        CHECK(rig.cpu.pmc() == 1);
        CHECK(rig.step("8F3412").cycles == 4 && rig.cpu.reg(1) == 0xA5);
    }
    {
        K0rRig rig;  // ES: reaches all of the flash, and carries into the next 64 KiB
        rig.flash[0x18000] = 0x5A;
        rig.flash[0x10000] = 0xA5;
        rig.cpu.set_es(1);
        rig.rp(3, 0x8000);
        CHECK(rig.step("118B").cycles == 5 && rig.cpu.reg(1) == 0x5A);
        rig.cpu.set_es(0);
        rig.rp(3, 0xFFFF);
        CHECK(rig.step("118C01").cycles == 5 && rig.cpu.reg(1) == 0xA5);
        CHECK(rig.step("8C01").reason == StopReason::Fault);
        CHECK(rig.diag.report().kind == "address out of range" && rig.diag.report().pc == 0x02000);
    }
    {
        K0rRig rig;
        rig.rp(3, 0xFFFF);
        CHECK(rig.step("118C01").reason == StopReason::Fault);
        CHECK(rig.diag.report().kind == "address out of range");
    }
    {
        K0rRig rig;  // a register through its own address
        rig.cpu.set_reg(1, 0x5A);
        rig.step("9DF9");
        CHECK(rig.cpu.reg(1) == 0x5A);
        rig.step("CDF977");
        CHECK(rig.cpu.reg(1) == 0x77);
    }
    {
        K0rRig rig;  // one access of the instruction's size
        rig.step("8E46");
        rig.step("AE46");
        rig.step("BE46");
        rig.step("BF1000");
        const std::vector<K0rAccess> want = {
            {0xFFF46, 1, false}, {0xFFF46, 2, false}, {0xFFF46, 2, true}, {0xF0010, 2, true}};
        CHECK(rig.log == want);
    }
}

void k0r_stops() {
    const auto stops = [](const char* code, const char* kind, const std::function<void(K0rRig&)>& before = nullptr) {
        K0rRig rig;
        rig.cpu.set_sp(0xFE00);
        rig.rp(3, 0x3000);
        if (before)
            before(rig);
        const RunResult result = rig.step(code);
        const StopReport& report = rig.diag.report();
        if (result.reason != StopReason::Fault || report.kind != kind || report.pc != 0x02000 ||
            rig.cpu.pc() != 0x02000)
            throw TestFailure(std::string(code) + ": " + report.kind + ", " + report.detail);
        CHECK(rig.cpu.run(100).reason == StopReason::Fault);
        for (std::size_t i = 0; code[i]; i += 2)  // the report does not say what the flash holds
            CHECK((report.kind + report.detail).find(std::string(code + i, 2) + " ") == std::string::npos);
        std::printf("%s: %s\n", report.kind.c_str(), report.detail.c_str());
    };
    stops("6119", "unknown instruction");
    stops("3107", "unknown instruction");
    stops("21", "unknown instruction");
    stops("1161C8", "unknown instruction");
    stops("1100", "unknown instruction");
    stops("8E00", "unmapped access");
    stops("AEFC", "unmapped access");
    stops("AF01FE", "unaligned access");
    stops("9F0020", "write to flash");
    stops("119B", "write to flash", [](K0rRig& rig) { rig.cpu.set_es(0); });
    stops("61AC", "write to flash");
    stops("C1", "stack outside RAM", [](K0rRig& rig) { rig.cpu.set_sp(0xCF00); });
    stops("C0", "stack outside RAM", [](K0rRig& rig) { rig.cpu.set_sp(0xFF00); });
    stops("8804", "unsupported instruction", [](K0rRig& rig) { rig.cpu.set_sp(0x3000); });
    stops("61FD", "unsupported instruction");
    // A failed read is not followed by a write.
    K0rRig rig;
    rig.step("61AB00");
    CHECK(rig.diag.stopped() && rig.log.empty());
    K0rRig past;
    past.cpu.set_pc(0x40000);
    CHECK(past.cpu.run(1).reason == StopReason::Fault);
    CHECK(past.diag.report().kind == "execution outside the flash" && past.diag.report().pc == 0x40000);
    K0rRig edge;  // its operand is behind the flash
    edge.flash[0x3FFFF] = 0x51;
    edge.cpu.set_pc(0x3FFFF);
    CHECK(edge.cpu.run(1).reason == StopReason::Fault && edge.diag.report().pc == 0x3FFFF);
}

struct Requests : K0rInterruptController {
    struct Request {
        std::uint16_t vector;
        unsigned level;
        bool masked = false;
    };
    std::vector<Request> waiting;
    std::vector<std::uint16_t> accepted;

    bool pending() const override {
        return std::any_of(waiting.begin(), waiting.end(), [](const Request& r) { return !r.masked; });
    }
    std::optional<K0rInterrupt> highest() const override {
        std::optional<K0rInterrupt> best;
        for (const Request& r : waiting)
            if (!r.masked && (!best || std::pair(r.level, r.vector) < std::pair(best->level, best->vector)))
                best = K0rInterrupt{r.vector, r.level};
        return best;
    }
    void accept(std::uint16_t vector) override {
        accepted.push_back(vector);
        std::erase_if(waiting, [&](const Request& r) { return r.vector == vector; });
    }
};

// The handler of vector 0x0008 is at 0x03000, that of 0x000A at 0x03100.
struct InterruptRig : K0rRig {
    Requests requests;
    InterruptRig() {
        code(0x00008, hex("00300031"));
        cpu.set_interrupts(&requests);
        cpu.set_sp(0xFE00);
        cpu.set_psw(0x86);
        cpu.set_pc(0x02000);
    }
    Bytes stack() const { return Bytes(ram.begin() + (0xFDFC - 0xCF00), ram.begin() + (0xFE00 - 0xCF00)); }
};

void k0r_interrupt_entry() {
    InterruptRig rig;
    rig.requests.waiting = {{0x0008, 2}};
    rig.code(0x12345, hex("00"));
    rig.code(0x03000, hex("61DF61FC"));  // SEL RB1, RETI
    rig.cpu.set_pc(0x12345);
    rig.cpu.set_psw(0xD6);
    CHECK(rig.cpu.run(1).cycles == 9);
    CHECK(rig.cpu.pc() == 0x03000 && rig.cpu.psw() == 0x52 && rig.cpu.sp() == 0xFDFC);
    CHECK(rig.stack() == hex("452301D6"));
    CHECK(rig.requests.accepted == std::vector<std::uint16_t>{0x0008} && rig.cpu.instructions() == 0);
    rig.cpu.run(1);
    CHECK(rig.cpu.psw() == 0x5A);
    CHECK(rig.cpu.run(1).cycles == 6);
    CHECK(rig.cpu.pc() == 0x12345 && rig.cpu.psw() == 0xD6 && rig.cpu.sp() == 0xFE00);
    rig.cpu.set_reg(1, 0x5A);  // bank 0 again
    CHECK(rig.at(0xFFEF9) == 0x5A);

    InterruptRig bad;  // no room for the four bytes
    bad.requests.waiting = {{0x0008, 0}};
    bad.cpu.set_sp(0xCF02);
    CHECK(bad.cpu.run(1).reason == StopReason::Fault && bad.requests.accepted.empty());
    CHECK(bad.diag.report().kind == "stack outside RAM" && bad.diag.report().pc == 0x02000);
}

void k0r_interrupt_levels() {
    for (unsigned level = 0; level < 4; ++level)
        for (unsigned isp = 0; isp < 4; ++isp)
            for (const bool enabled : {true, false}) {
                InterruptRig rig;
                rig.requests.waiting = {{0x0008, level}};
                rig.cpu.set_psw(static_cast<std::uint8_t>((enabled ? 0x80 : 0) | isp << 1));
                rig.cpu.run(1);
                const bool taken = !rig.requests.accepted.empty();
                CHECK(taken == (enabled && level <= isp));
                CHECK(rig.cpu.pc() == (taken ? 0x03000u : 0x02001u));
                const unsigned next[] = {0, 0, 1, 2};
                CHECK(!taken || rig.cpu.psw() == next[level] << 1);
            }
    InterruptRig rig;
    rig.requests.waiting = {{0x0008, 2}, {0x000A, 1}};
    rig.cpu.run(1);
    CHECK(rig.cpu.pc() == 0x03100);
    InterruptRig same;
    same.requests.waiting = {{0x000A, 1}, {0x0008, 1}};
    same.cpu.run(1);
    CHECK(same.cpu.pc() == 0x03000);
}

void k0r_interrupt_holds() {
    const auto instructions_before = [](const char* code, std::uint8_t psw, bool hold = false) {
        InterruptRig rig;
        rig.code(0x02000, hex(code));
        rig.cpu.set_psw(psw);
        rig.cpu.set_reg(1, 0x86);
        const Bytes frame = hex("00210086");  // for RETI and RETB; POP PSW takes its high byte
        std::copy(frame.begin(), frame.end(), &rig.at(0xFFE00));
        if (std::string(code) == "61CD")
            rig.at(0xFFE01) = 0x86;
        rig.cpu.run(1);
        rig.requests.waiting = {{0x0008, 0}};
        if (hold)
            rig.cpu.hold_interrupts();
        std::uint64_t before = rig.cpu.instructions();
        CHECK(before == 1);
        for (int i = 0; i < 4 && rig.requests.accepted.empty(); ++i) {
            before = rig.cpu.instructions();
            CHECK(rig.cpu.run(1).reason == StopReason::Budget);
        }
        CHECK(!rig.requests.accepted.empty());
        return before - 1;
    };
    CHECK(instructions_before("00", 0x86) == 0);
    CHECK(instructions_before("00", 0x86, true) == 1);
    CHECK(instructions_before("5012", 0x86) == 0);
    const struct {
        const char* code;
        std::uint8_t psw;
    } holds[] = {{"717AFA", 0x06}, {"CEFA86", 0x06},   {"9EFA", 0x06}, {"7179FA", 0x07}, {"717AFA", 0x86},
                 {"710BFA", 0x87}, {"3180FA10", 0x87}, {"61CD", 0x06}, {"61FC", 0x06},   {"61EC", 0x06},
                 {"61C8", 0x87},   {"61C8", 0x86},     {"61D8", 0x87}, {"61D8", 0x86},   {"61E8", 0xC6},
                 {"61E8", 0x86},   {"61F8", 0xC6},     {"61F8", 0x86}, {"61E3", 0x86},   {"61E3", 0x87},
                 {"61F3", 0x86},   {"61F3", 0x87}};
    for (const auto& h : holds)
        if (instructions_before(h.code, h.psw) != 1)
            throw TestFailure(std::string("no hold after ") + h.code);
    // A prefix and its instruction are one.
    InterruptRig rig;
    rig.code(0x02000, hex("118B"));
    rig.cpu.set_es(0);
    rig.rp(3, 0x3000);
    rig.cpu.run(1);
    CHECK(rig.cpu.pc() == 0x02002 && rig.cpu.instructions() == 1);
}

void k0r_halt() {
    InterruptRig rig;
    rig.code(0x02000, hex("61ED"));
    RunResult r = rig.cpu.run(1000);
    CHECK(r.reason == StopReason::Sleep && r.cycles == 3 && rig.cpu.sleeping() && rig.cpu.pc() == 0x02002);
    r = rig.cpu.run(1000);
    CHECK(r.reason == StopReason::Sleep && r.cycles == 0);
    rig.requests.waiting = {{0x0008, 0, true}};
    r = rig.cpu.run(1000);
    CHECK(r.reason == StopReason::Sleep && r.cycles == 0);
    rig.requests.waiting[0].masked = false;
    r = rig.cpu.run(1);
    CHECK(r.reason == StopReason::Budget && r.cycles == 9 && !rig.cpu.sleeping() && rig.cpu.pc() == 0x03000);
    CHECK(rig.stack() == hex("02200086"));

    InterruptRig off;  // IE 0: awake all the same
    off.code(0x02000, hex("61ED"));
    off.cpu.set_psw(0x06);
    CHECK(off.cpu.run(1).reason == StopReason::Sleep);
    off.requests.waiting = {{0x0008, 3}};
    CHECK(off.cpu.run(1).reason == StopReason::Budget && off.cpu.pc() == 0x02003 && off.requests.accepted.empty());
}

void k0r_brk_and_ff() {
    InterruptRig rig;
    rig.code(0x0007E, hex("0040"));
    rig.code(0x04000, hex("61EC"));
    rig.cpu.set_psw(0xCC);
    CHECK(rig.step("61CC").cycles == 5);
    CHECK(rig.cpu.pc() == 0x04000 && rig.cpu.psw() == 0x4C && rig.stack() == hex("022000CC"));
    CHECK(rig.cpu.run(1).cycles == 6);
    CHECK(rig.cpu.pc() == 0x02002 && rig.cpu.psw() == 0xCC && rig.cpu.sp() == 0xFE00);

    RunResult r = rig.step("FF");
    CHECK(r.reason == StopReason::Requested && r.cycles == 0 && rig.cpu.pc() == 0x02000 && rig.cpu.reset_requested());
    CHECK(!rig.diag.stopped() && rig.cpu.run(10).reason == StopReason::Requested);
    rig.cpu.reset();
    CHECK(!rig.cpu.reset_requested());

    // Passed over by a skip it did not run: no reset, but nothing to skip either.
    K0rRig skipped;
    skipped.cpu.set_psw(0x07);
    r = skipped.step("61C8FF");
    CHECK(r.reason == StopReason::Fault && !skipped.cpu.reset_requested());
    CHECK(skipped.diag.report().kind == "unknown instruction" && skipped.diag.report().pc == 0x02002);
}

void k0r_same_in_slices() {
    struct AtInstruction500 : Requests {
        const K0rCpu* cpu = nullptr;
        std::uint32_t pc = 0;
        bool due() const { return cpu->instructions() >= 500 && accepted.empty(); }
        bool pending() const override { return due(); }
        std::optional<K0rInterrupt> highest() const override {
            return due() ? std::optional(K0rInterrupt{0x0008, 1}) : std::nullopt;
        }
        void accept(std::uint16_t vector) override {
            accepted.push_back(vector);
            pc = cpu->pc();
        }
    };
    struct End {
        Bytes ram;
        std::uint8_t psw;
        std::uint16_t sp;
        std::uint32_t pc, interrupted;
        std::uint64_t instructions, cycles;
        bool operator==(const End&) const = default;
    };
    const auto run = [](std::uint64_t budget) {
        InterruptRig rig;
        AtInstruction500 at;
        at.cpu = &rig.cpu;
        rig.cpu.translated(false);  // a request in the middle of a run: only the interpreter would see it
        rig.cpu.set_interrupts(&at);
        rig.code(0x02000, hex("717AFA36000032C800"   // EI; HL = 0; BC = 200
                              "625007D6C1FD0032C4"   // 0x02009: A = C, X = 7, MULU, PUSH AX, CALL, POP DE
                              "61C8A792DFF161ED"));  // SKC, INCW HL, DEC C, BNZ 0x02009, HALT
        rig.code(0x03200, hex("170434121681D7"));    // HL += 0x1234, INC A
        rig.code(0x03000, hex("C1A040FEC061FC"));    // counts at 0xFFE40
        std::uint64_t cycles = 0;
        for (;;) {
            const RunResult r = rig.cpu.run(budget);
            cycles += r.cycles;
            if (r.reason != StopReason::Budget) {
                CHECK(r.reason == StopReason::Sleep);
                break;
            }
        }
        CHECK(cycles == rig.cpu.cycles() && rig.at(0xFFE40) == 1);
        return End{rig.ram, rig.cpu.psw(), rig.cpu.sp(), rig.cpu.pc(), at.pc, rig.cpu.instructions(), rig.cpu.cycles()};
    };
    const End whole = run(1'000'000);
    CHECK(whole.instructions > 200 * 14 && whole.interrupted >= 0x02009);
    for (const std::uint64_t budget : {1, 7, 64})
        CHECK(run(budget) == whole);
    std::printf("%llu instructions, %llu clocks\n", static_cast<unsigned long long>(whole.instructions),
                static_cast<unsigned long long>(whole.cycles));
}

// The first instructions of the real firmware, up to the first register it writes. What
// the stop says is an address, and nothing the flash holds.
// A register is written, and the next instruction finds an address with it.
void k0r_register_waits() {
    const struct {
        const char *first, *second;
        bool waits;
    } pairs[] = {
        {"3610FE", "8B", true},   // MOVW HL, #word; MOV A, [HL]
        {"3410FE", "8B", false},  // MOVW DE, #word
        {"3410FE", "89", true},   // MOV A, [DE]
        {"5712", "8C00", true},   // MOV H, #byte; MOV A, [HL + byte]
        {"A7", "9B", true},       // INCW HL; MOV [HL], A
        {"C6", "8B", true},       // POP HL
        {"C7", "8B", false},      // PUSH HL
        {"37", "8B", true},       // XCHW AX, HL
        {"86", "7184", true},     // INC L; MOV1 CY, [HL].0
        {"9B", "8B", false},      // MOV [HL], A
        {"8B", "8B", false},
        {"3610FE", "118B", true},    // MOV A, ES:[HL]
        {"4100", "118B", false},     // MOV ES, #byte
        {"5301", "61C9", true},      // MOV B, #byte; MOV A, [HL + B]
        {"5301", "61E9", false},     // MOV A, [HL + C]
        {"5201", "61E9", true},      // MOV C, #byte
        {"5201", "2910FE", true},    // MOV A, word[C]
        {"5201", "0910FE", false},   // MOV A, word[B]
        {"5201", "4910FE", true},    // MOV A, word[BC]
        {"618B", "0910FE", true},    // XCH A, B
        {"3118", "0910FE", true},    // SHL B, 1
        {"61CF", "8B", true},        // SEL RB0
        {"61CF", "9010", false},     // DEC X
        {"CBF800FE", "C1", true},    // MOVW SP, #word; PUSH AX
        {"BEF8", "C0", true},        // MOVW SP, AX; POP AX
        {"BE70", "C0", false},       // MOVW sfrp, AX
        {"1004", "8800", true},      // ADDW SP, #byte; MOV A, [SP + byte]
        {"2004", "D7", true},        // SUBW SP, #byte; RET
        {"1004", "FC000100", true},  // CALL !!addr20
        {"1004", "8B", false},
        {"CEFC00", "61CB", true},  // MOV CS, #byte; BR AX
        {"9EFC", "61CA", true},    // MOV CS, A; CALL AX
        {"9EFD", "61CA", false},   // MOV ES, A
        {"CEFC00", "FC000100", false},
        {"5101", "61CB", true},    // MOV A, #byte
        {"8B", "61CA", true},      // and A from memory
        {"718A", "61CB", true},    // SET1 A.0
        {"D6", "61CB", true},      // MULU X
        {"4C01", "61CB", false},   // CMP A, #byte
        {"3210FE", "61DA", true},  // MOVW BC, #word; CALL BC
        {"5101", "61DA", false},
        {"61C8", "8B", false},  // SKC
        {"DD02", "8B", false},  // BZ
    };
    K0rRig rig;
    for (const auto& p : pairs) {
        put(rig.flash, 0x2000, Bytes(16));
        const Bytes first = hex(p.first);
        rig.code(0x2000, first);
        rig.code(static_cast<std::uint32_t>(0x2000 + first.size()), hex(p.second));
        if (k0r_waits(rig.flash, 0x2000) != p.waits)
            throw TestFailure(std::string(p.first) + ", " + p.second);
    }
    CHECK(!k0r_waits(rig.flash, K0rCpu::kFlashSize - 1));
    wr16(rig.flash, K0rCpu::kFlashSize - 4, 0x0036);
    CHECK(!k0r_waits(rig.flash, K0rCpu::kFlashSize - 4));  // nothing is behind it

    // The clock counts with the instruction that writes; one that is skipped writes nothing.
    const auto clocks = [&](bool waits, bool carry) {
        rig.code(0x2000, hex("61C8"
                             "3610FE"
                             "8B8B"));  // SKC, MOVW HL, #0FE10H, MOV A, [HL] twice
        rig.cpu.wait_for_registers(waits);
        rig.cpu.set_psw(carry ? 1 : 0);
        rig.rp(3, 0xFE20);
        rig.cpu.set_pc(0x2000);
        std::vector<std::uint64_t> each;
        while (rig.cpu.pc() < 0x2007)
            each.push_back(rig.cpu.run(1).cycles);
        return each;
    };
    using Each = std::vector<std::uint64_t>;
    CHECK((clocks(false, false) == Each{1, 1, 1, 1} && clocks(true, false) == Each{1, 2, 1, 1}));
    CHECK((clocks(false, true) == Each{2, 1, 1} && clocks(true, true) == Each{2, 1, 1}));
}

void k0r_rom_call() {
    K0rRig rig;
    rig.cpu.set_sp(0xFE00);
    int calls = 0;
    rig.cpu.set_rom_call(0xEFFF8, [&] {
        ++calls;
        CHECK(rig.cpu.pc() == 0xEFFF8);
        rig.cpu.set_reg(1, 0x5A);
    });
    rig.code(0x02000, hex("FCF8FF0E"));  // CALL !!0EFFF8H
    rig.code(0x02004, hex("70"));        // MOV X, A
    rig.cpu.set_pc(0x02000);
    CHECK(rig.cpu.run(1).cycles == 3 && rig.cpu.pc() == 0xEFFF8 && calls == 0);
    const std::uint64_t clocks = rig.cpu.cycles();
    CHECK(rig.cpu.run(1).cycles == 1);  // the call, and the next instruction
    CHECK(calls == 1 && rig.cpu.reg(0) == 0x5A && rig.cpu.sp() == 0xFE00 && rig.cpu.pc() == 0x02005);
    CHECK(rig.cpu.instructions() == 2 && rig.cpu.cycles() == clocks + 1);

    rig.cpu.set_rom_call(0xEFFF8, [&] { rig.diag.stop("no", "why"); });
    rig.cpu.set_pc(0x02000);
    CHECK(rig.cpu.run(100).reason == StopReason::Fault);
    CHECK(rig.diag.report().kind == "no" && rig.diag.report().pc == 0xEFFF8);

    K0rRig plain;
    plain.cpu.set_sp(0xFE00);
    plain.code(0x02000, hex("FCF8FF0E"));
    plain.cpu.set_pc(0x02000);
    CHECK(plain.cpu.run(100).reason == StopReason::Fault && plain.diag.report().kind == "execution outside the flash");
}

// A call that takes 1000 clocks and looks for interrupts each 300.
void k0r_rom_call_takes_time() {
    for (const std::uint64_t slice : {1, 7, 299, 10'000}) {
        InterruptRig rig;
        rig.requests.waiting.clear();
        int calls = 0;
        rig.cpu.set_rom_call(0xEFFF8, [&] { calls += rig.cpu.rom_takes(1000, 300); });
        rig.code(0x02000, hex("FCF8FF0E"
                              "70"
                              "70"));    // CALL !!0EFFF8H, MOV X, A twice
        rig.code(0x03000, hex("61FC"));  // RETI
        rig.cpu.set_pc(0x02000);
        rig.cpu.set_psw(0x86);
        const auto until = [&](std::uint64_t clocks) {
            while (rig.cpu.cycles() < clocks)
                rig.cpu.run(std::min(slice, clocks - rig.cpu.cycles()));
            CHECK(rig.cpu.cycles() == clocks);
        };
        until(3 + 350);
        rig.requests.waiting = {{0x0008, 0}};
        until(3 + 600);
        CHECK(rig.requests.accepted.empty() && rig.cpu.pc() == 0xEFFF8);
        until(3 + 600 + 9);
        CHECK(rig.requests.accepted.size() == 1 && rig.cpu.pc() == 0x03000);
        until(3 + 1000 + 9 + 6);
        CHECK(calls == 0 && rig.cpu.instructions() == 2);
        until(3 + 1000 + 9 + 6 + 1);
        CHECK(calls == 1 && rig.cpu.pc() == 0x02005 && rig.cpu.sp() == 0xFE00 && !rig.diag.stopped());
    }
    InterruptRig rig;  // a handler with a call of its own
    rig.cpu.set_rom_call(0xEFFF8, [&] { (void)rig.cpu.rom_takes(1000, 300); });
    rig.code(0x02000, hex("FCF8FF0E"));
    rig.code(0x03000, hex("FCF8FF0E"));
    rig.requests.waiting.clear();
    rig.cpu.set_pc(0x02000);
    rig.cpu.set_psw(0x86);
    rig.cpu.run(100);
    rig.requests.waiting = {{0x0008, 0}};
    CHECK(rig.cpu.run(1000).reason == StopReason::Fault && rig.diag.report().kind == "unsupported call");
}

void k0r_real_start() {
    const std::filesystem::path firmware = env_or_skip("VITAEMU_FW_365"), keys = env_or_skip("VITAEMU_KEYS");
    const KeysPage page = KeysPage::load(keys / "keys_page.txt");
    const PupImages pup = unpack_pup_to_memory(firmware / "PSP2UPDAT.PUP", KeyStore::load_sceutils_dir(keys));
    for (const Bytes& package : pup.syscon_updates) {
        const std::uint32_t board = syscon_update_header(package).hardware_info;
        if (board != kSysconBoard)
            continue;
        const Bytes image = syscon_flash_image(decrypt_syscon_update(package, page.syscon_update_key(board)));
        Bytes ram(K0rCpu::kRamSize);
        Bus bus;
        Diagnostics diag;
        K0rCpu cpu(image, ram, bus, diag);
        CHECK(cpu.run(1000).reason == StopReason::Fault);
        const StopReport& report = diag.report();
        CHECK(report.kind == "unmapped access" && report.detail == "write of size 1 at 0xFFFA0");
        CHECK(report.pc == 0x1061F && cpu.pc() == 0x1061F && cpu.sp() == 0xFE1C && cpu.instructions() == 3);
        return;
    }
    CHECK(false);
}

}  // namespace

void register_k0r_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["k0r_table_counts"] = k0r_table_counts;
    tests["k0r_table_rows"] = k0r_table_rows;
    tests["k0r_reset"] = k0r_reset;
    tests["k0r_transfers"] = k0r_transfers;
    tests["k0r_arithmetic"] = k0r_arithmetic;
    tests["k0r_bits"] = k0r_bits;
    tests["k0r_flow"] = k0r_flow;
    tests["k0r_skips"] = k0r_skips;
    tests["k0r_every_opcode_has_a_case"] = k0r_every_opcode_has_a_case;
    tests["k0r_interrupt_entry"] = k0r_interrupt_entry;
    tests["k0r_interrupt_levels"] = k0r_interrupt_levels;
    tests["k0r_interrupt_holds"] = k0r_interrupt_holds;
    tests["k0r_halt"] = k0r_halt;
    tests["k0r_register_waits"] = k0r_register_waits;
    tests["k0r_brk_and_ff"] = k0r_brk_and_ff;
    tests["k0r_same_in_slices"] = k0r_same_in_slices;
    tests["k0r_real_start"] = k0r_real_start;
    tests["k0r_register_devices"] = k0r_register_devices;
    tests["k0r_addresses"] = k0r_addresses;
    tests["k0r_stops"] = k0r_stops;
    tests["k0r_rom_call"] = k0r_rom_call;
    tests["k0r_rom_call_takes_time"] = k0r_rom_call_takes_time;
}
