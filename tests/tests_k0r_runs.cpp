// The syscon's processor, translated: it has to do the same as the interpreter, which tests_k0r.cpp
// compares with the manual.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>
#include <string>
#include <utility>

#include "cpu/rl78/k0r_table.h"
#include "cpu/rl78/k0r_translator.h"
#include "k0r_case.h"

namespace vitaemu {

namespace {

struct AtOnce {  // no place has to be reached twice
    unsigned before = std::exchange(K0rTranslator::patience_by_default, 0u);
    AtOnce() = default;
    AtOnce(const AtOnce&) = delete;
    AtOnce& operator=(const AtOnce&) = delete;
    AtOnce(AtOnce&&) = delete;
    AtOnce& operator=(AtOnce&&) = delete;
    ~AtOnce() { K0rTranslator::patience_by_default = before; }
};

struct OneRequest : K0rInterruptController {
    std::optional<K0rInterrupt> request;
    unsigned accepted = 0;
    bool pending() const override { return request.has_value(); }
    std::optional<K0rInterrupt> highest() const override { return request; }
    void accept(std::uint16_t /*vector*/) override {
        request.reset();
        accepted++;
    }
};

struct Runner {
    K0rRig rig;
    OneRequest requests;
    std::uint64_t told = 0;  // clocks, before accesses to registers
    explicit Runner(bool translated, bool waits = false) {
        rig.cpu.translated(translated);
        rig.cpu.wait_for_registers(waits);
        rig.cpu.set_interrupts(&requests);
    }
};

std::string unlike(Runner& a, Runner& b) {
    const K0rCpu& x = a.rig.cpu;
    const K0rCpu& y = b.rig.cpu;
    if (a.rig.diag.stopped() != b.rig.diag.stopped())
        return "only one of them stopped";
    if (a.rig.diag.stopped() &&
        (a.rig.diag.report().kind != b.rig.diag.report().kind || a.rig.diag.report().pc != b.rig.diag.report().pc ||
         a.rig.diag.report().detail != b.rig.diag.report().detail))
        return "they stopped at different things";
    if (x.pc() != y.pc())
        return "pc " + std::to_string(x.pc()) + ", not " + std::to_string(y.pc());
    if (x.psw() != y.psw())
        return "PSW " + std::to_string(x.psw()) + ", not " + std::to_string(y.psw());
    if (x.sp() != y.sp() || x.es() != y.es() || x.cs() != y.cs() || x.pmc() != y.pmc())
        return "SP, ES, CS or PMC";
    if (x.instructions() != y.instructions() || x.cycles() != y.cycles()) {
        return std::to_string(x.instructions()) + " instructions in " + std::to_string(x.cycles()) + " clocks, not " +
               std::to_string(y.instructions()) + " in " + std::to_string(y.cycles());
    }
    if (x.sleeping() != y.sleeping() || x.holding() != y.holding() || a.requests.accepted != b.requests.accepted)
        return "sleep, or interrupts";
    if (a.rig.ram != b.rig.ram) {
        return "RAM at " + std::to_string(std::mismatch(a.rig.ram.begin(), a.rig.ram.end(), b.rig.ram.begin()).first -
                                          a.rig.ram.begin());
    }
    if (a.rig.log != b.rig.log || a.rig.regs != b.rig.regs || a.told != b.told)
        return "accesses to registers";
    return {};
}

struct Row {
    K0rMap map;
    std::uint8_t op;
    const K0rInsn* insn;
};
std::vector<Row> all_rows() {
    std::vector<Row> rows;
    for (K0rMap map : {K0rMap::First, K0rMap::After61, K0rMap::After71, K0rMap::After31}) {
        for (unsigned op = 0; op < 256; op++) {
            if (const K0rInsn* insn = k0r_decode(map, static_cast<std::uint8_t>(op)))
                rows.push_back({map, static_cast<std::uint8_t>(op), insn});
        }
    }
    return rows;
}

class Programs {
public:
    explicit Programs(unsigned seed) : random_(seed) {}
    std::uint32_t any(std::uint32_t most) { return static_cast<std::uint32_t>(random_()) % most; }

    // An instruction with operands that are in memory more often than not.
    Bytes insn(const Row& row) {
        Bytes b;
        if (row.insn->es && any(5) == 0)
            b.push_back(0x11);
        if (row.map != K0rMap::First)
            b.push_back(prefix_of(row.map));
        b.push_back(row.op);
        const unsigned opcode = row.map == K0rMap::First ? 1 : 2;
        const std::string text = row.insn->text;
        const bool sfr = text.find("sfr") != std::string::npos;
        const bool saddr = text.find("saddr") != std::string::npos;
        const bool address =
            text.find("!addr16") != std::string::npos && !text.starts_with("CALL") && !text.starts_with("BR");
        for (unsigned n = opcode; n < row.insn->length; n++)
            b.push_back(static_cast<std::uint8_t>(any(256)));
        std::uint8_t* const o = b.data() + (b.size() - row.insn->length + opcode);
        if (sfr) {
            static constexpr std::uint8_t own[] = {0xF8, 0xF8, 0xF9, 0xFA, 0xFA, 0xFA, 0xFC, 0xFD, 0xFE, 0x20, 0x40};
            o[0] = own[any(11)];
        } else if (saddr) {
            o[0] = static_cast<std::uint8_t>(any(8) ? 0x20 + 2 * any(0x70) + (any(8) == 0) : any(0x20));
        } else if (address) {
            const std::uint32_t where = any_address();
            o[0] = static_cast<std::uint8_t>(where);
            o[1] = static_cast<std::uint8_t>(where >> 8);
        } else if (text.find("word[") != std::string::npos) {
            const std::uint32_t where = any(4) ? 0xD000 + any(0x2000) : any(0x10000);
            o[0] = static_cast<std::uint8_t>(where);
            o[1] = static_cast<std::uint8_t>(where >> 8);
        }
        if (text.find("$addr20") != std::string::npos)
            b.back() = static_cast<std::uint8_t>(any(24));
        return b;
    }

    // The same start for both: registers that point into RAM or, now and then, elsewhere.
    void start(Runner& a, Runner& b, std::uint32_t pc) {
        Bytes ram(K0rCpu::kRamSize);
        for (std::uint8_t& v : ram)
            v = any_byte();
        for (unsigned bank = 0; bank < 4; bank++) {
            for (unsigned pair = 2; pair < 4; pair++) {
                const std::uint32_t where = any_pointer();
                ram[K0rCpu::kRamSize - 8 - 8 * bank + 2 * pair] = static_cast<std::uint8_t>(where);
                ram[K0rCpu::kRamSize - 7 - 8 * bank + 2 * pair] = static_cast<std::uint8_t>(where >> 8);
            }
        }
        const auto psw = static_cast<std::uint8_t>(any(256));
        const auto es = static_cast<std::uint8_t>(any(2) ? 0x0F : any(5));
        const auto cs = static_cast<std::uint8_t>(any(2));
        const auto sp = static_cast<std::uint16_t>(any(16) ? 0xD000 + 2 * any(0x1700) : any(0x10000));
        std::optional<K0rInterrupt> request;
        if (any(3) == 0)
            request = K0rInterrupt{static_cast<std::uint16_t>(8 + 2 * any(4)), any(4)};
        for (Runner* r : {&a, &b}) {
            r->rig.ram = ram;
            r->rig.cpu.reset();
            r->rig.cpu.set_psw(psw);
            r->rig.cpu.set_es(es);
            r->rig.cpu.set_cs(cs);
            r->rig.cpu.set_sp(sp);
            r->rig.cpu.set_pc(pc);
            r->rig.log.clear();
            r->requests.request = request;
        }
    }

private:
    static std::uint8_t prefix_of(K0rMap map) {  // of a map but the first
        switch (map) {
        case K0rMap::After61: return 0x61;
        case K0rMap::After71: return 0x71;
        default: return 0x31;
        }
    }
    // Where a !addr16 goes: RAM mostly, else flash or a register.
    std::uint32_t any_address() {
        if (any(8))
            return 0xCF00 + 2 * any(0x1800);
        if (any(4))
            return 0x1000 + any(0xBF00);
        return any(2) ? 0x40 : 0xFFFA;
    }
    // A byte of RAM at the start: at random mostly, else all clear or all set.
    std::uint8_t any_byte() {
        if (any(4))
            return static_cast<std::uint8_t>(random_());
        return any(2) ? 0 : 0xFF;
    }
    // What a pair of registers points at, at the start.
    std::uint32_t any_pointer() {
        if (any(8))
            return 0xCF00 + 2 * any(0x1700) + (any(16) == 0);
        if (any(2))
            return 0x1000 + 2 * any(0x5F00);
        return any(0x10000);
    }

    std::mt19937 random_;
};

std::string text_of(const Bytes& code) {
    std::string out;
    char t[4];
    for (std::uint8_t b : code) {
        std::snprintf(t, sizeof t, "%02X", b);
        out += t;
    }
    return out;
}

// Programs at random, in turns of random length, compared after every turn. `ends`: a turn ends
// behind an access to a register, as on the board. `dense`: only instructions on registers, so that
// nearly every one leaves flags for another. `waits`: with the clocks that a register just written costs.
void programs(bool ends, bool dense = false, bool waits = false) {
    const AtOnce at_once;
    const auto seed = [&]() -> unsigned {
        if (waits)
            return 4;
        if (dense)
            return 3;
        return ends ? 2 : 1;
    };
    Programs make(seed());
    std::vector<Row> rows = all_rows();
    if (dense) {
        std::erase_if(rows, [](const Row& r) {
            const std::string text = r.insn->text;
            return text.find_first_of("[!$") != std::string::npos || text.find("addr") != std::string::npos ||
                   text.find("sfr") != std::string::npos || text.find("SP") != std::string::npos ||
                   text.starts_with("SEL") || text.starts_with("CALL") || text.starts_with("BR") ||
                   text.starts_with("RET") || text.starts_with("PUSH") || text.starts_with("POP") ||
                   text.starts_with("MOV") || text == "HALT";
        });
    }
    std::erase_if(rows, [](const Row& r) { return r.map == K0rMap::After61 && r.op == 0xFD; });  // STOP
    std::unique_ptr<Runner> one;
    std::unique_ptr<Runner> other;
    std::uint64_t instructions = 0;
    std::uint64_t translated = 0;
    std::uint64_t whole = 0;
    std::uint64_t taken = 0;
    for (unsigned round = 0; round < 12000; round++) {
        if (!one || one->rig.diag.stopped()) {
            one = std::make_unique<Runner>(true, waits);
            other = std::make_unique<Runner>(false, waits);
            if (ends) {
                for (Runner* r : {one.get(), other.get()})
                    r->rig.cpu.set_clock([r](std::uint64_t clocks) { r->told = r->told * 31 + clocks + 1; });
            }
        }
        // Everywhere else in the flash there is a jump to itself, and the interrupts return.
        const std::uint32_t at = 0x2000 + 0x100 * make.any(64);
        Bytes flash(K0rCpu::kFlashSize);
        for (std::size_t n = 0; n < flash.size(); n++)
            flash[n] = n & 1 ? 0xFE : 0xEF;
        for (unsigned n = 0; n < 4; n++) {
            flash[8 + 2 * n] = 0x00;
            flash[9 + 2 * n] = 0x30;
        }
        put(flash, 0x3000, hex("8161FC"));  // INC A, RETI
        Bytes code;
        const unsigned count = 3 + make.any(14);
        for (unsigned n = 0; n < count; n++) {
            for (std::uint8_t b : make.insn(rows[make.any(static_cast<std::uint32_t>(rows.size()))]))
                code.push_back(b);
        }
        if (make.any(2))  // a loop
        {
            code.push_back(0xEF);
            code.push_back(static_cast<std::uint8_t>(-static_cast<int>(std::min<std::size_t>(code.size() + 1, 120))));
        }
        put(flash, at, code);
        one->rig.flash = flash;
        other->rig.flash = flash;
        make.start(*one, *other, at);
        const std::uint64_t before = one->rig.cpu.translator() ? one->rig.cpu.translator()->ran() : 0;
        for (unsigned turn = 0; turn < 12 && !one->rig.diag.stopped() && !one->rig.cpu.reset_requested(); turn++) {
            const std::uint64_t clocks = make.any(4) ? 1 + make.any(300) : make.any(12);
            const RunResult x = one->rig.cpu.run(clocks);
            const RunResult y = other->rig.cpu.run(clocks);
            const std::string difference =
                x.cycles != y.cycles || x.reason != y.reason ? "the turn's end" : unlike(*one, *other);
            if (!difference.empty()) {
                throw TestFailure("round " + std::to_string(round) + ", turn " + std::to_string(turn) + ", " +
                                  text_of(code) + ": " + difference);
            }
        }
        instructions += one->rig.cpu.instructions();
        translated += (one->rig.cpu.translator() ? one->rig.cpu.translator()->ran() : 0) - before;
        whole += !one->rig.diag.stopped();
        taken += one->requests.accepted;
    }
    std::printf("%llu instructions, %llu of them translated; %llu programs did not stop\n",
                static_cast<unsigned long long>(instructions), static_cast<unsigned long long>(translated),
                static_cast<unsigned long long>(whole));
    CHECK(whole > 2000 && (dense || taken > 100));
    CHECK(!K0rTranslator::possible() || translated > instructions / 2);
}

TEST(k0r_translated_programs) { programs(false); }
TEST(k0r_translated_flags) { programs(false, true); }
TEST(k0r_translated_programs_on_a_board) { programs(true); }
TEST(k0r_translated_programs_that_wait) { programs(false, false, true); }

// Every instruction, some hundred times with different operands. All of them have to run in
// translated code at least once but BRK, HALT and STOP.
TEST(k0r_translated_every_instruction) {
#ifdef NDEBUG
    constexpr unsigned kRounds = 100;
#else
    constexpr unsigned kRounds = 30;  // else it takes minutes
#endif
    const AtOnce at_once;
    Programs make(3);
    std::set<std::string> left;
    Bytes around(K0rCpu::kFlashSize);
    for (std::size_t n = 0; n < around.size(); n++)
        around[n] = n & 1 ? 0xFE : 0xEF;
    for (unsigned n = 0x80; n < 0xC0; n++)
        around[n] = n & 1 ? 0x28 : 0x00;  // CALLT goes to 0x2800
    std::unique_ptr<Runner> one;
    std::unique_ptr<Runner> other;
    for (const Row& row : all_rows()) {
        unsigned natively = 0;
        for (unsigned round = 0; round < kRounds; round++) {
            if (!one || one->rig.diag.stopped()) {
                one = std::make_unique<Runner>(true);
                other = std::make_unique<Runner>(false);
                one->rig.flash = other->rig.flash = around;
            }
            Bytes code = make.insn(row);
            const Bytes behind = hex("00EFFE");
            code.insert(code.end(), behind.begin(), behind.end());
            Bytes place(around.begin() + 0x2000, around.begin() + 0x2010);  // and what is left of the last one goes
            put(place, 0, code);
            put(one->rig.flash, 0x2000, place);
            put(other->rig.flash, 0x2000, place);
            make.start(*one, *other, 0x2000);
            one->requests.request.reset();
            other->requests.request.reset();
            const std::uint64_t before = one->rig.cpu.translator() ? one->rig.cpu.translator()->ran() : 0;
            const std::uint8_t psw = one->rig.cpu.psw();
            if (std::string(row.insn->text).starts_with("RET")) {  // to a place in the flash
                for (Runner* r : {one.get(), other.get()}) {
                    if (const std::uint32_t sp = r->rig.cpu.sp(); sp >= 0xCF00 && sp < 0xFEFC) {
                        r->rig.at(0xF0000 + sp) &= 0xFE;
                        r->rig.at(0xF0001 + sp) = 0x28;
                        r->rig.at(0xF0002 + sp) = 0;
                    }
                }
            }
            const std::uint64_t clocks = 60;
            const RunResult x = one->rig.cpu.run(clocks);
            const RunResult y = other->rig.cpu.run(clocks);
            const std::string difference =
                x.cycles != y.cycles || x.reason != y.reason ? "the turn's end" : unlike(*one, *other);
            if (!difference.empty())
                throw TestFailure(std::string(row.insn->text) + ", " + text_of(code) + ": " + difference);
            // The interpreter does the last few of a turn: all that it may have done is the jumps at the end.
            const K0rTranslator* const t = one->rig.cpu.translator();
            if (t && !one->rig.diag.stopped() && t->translated(0x2000, psw) &&
                one->rig.cpu.instructions() - (t->ran() - before) <= 5)
                natively++;
        }
        if (!natively)
            left.insert(row.insn->text);
    }
    if (std::getenv("VITAEMU_TEST_LIST")) {
        for (const std::string& text : left)
            std::printf("%s\n", text.c_str());
    }
    // Of the bits in sfr the test only reaches those of the processor's own registers. PSW's bits for
    // the bank and the priority are the interpreter's, and so is whatever reads and writes such a register.
    std::set<std::string> theirs{"BRK", "HALT", "STOP", "XCH A, sfr"};
    for (unsigned bit = 0; bit < 8; bit++) {
        const std::string sfr = "sfr." + std::to_string(bit);
        theirs.insert("BTCLR " + sfr + ", $addr20");
        if (bit != 0 && bit != 4 && bit != 6 && bit != 7)
            theirs.insert({"SET1 " + sfr, "CLR1 " + sfr, "MOV1 " + sfr + ", CY"});
    }
    CHECK(!K0rTranslator::possible() || left == theirs);
}

// The flash changes under translated code, as when the firmware writes to it.
TEST(k0r_translated_flash_changes) {
    const AtOnce at_once;
    Runner one(true);
    Runner other(false);
    unsigned calls[2] = {};
    for (Runner* r : {&one, &other}) {
        K0rRig& rig = r->rig;
        unsigned& count = calls[r == &other];
        rig.cpu.set_sp(0xFE00);
        rig.cpu.set_rom_call(0xEEFD0, [&rig, &count] {
            if (++count % 5 == 0)
                rig.flash[0x2000] ^= 0x10;  // DEC A, and INC A again
        });
        rig.code(0x2000, hex("81"
                             "00000000"
                             "FCD0EF0E"
                             "EFF5"));  // INC A, NOPs, CALL !!0EEFD0, BR to the start
        rig.cpu.set_pc(0x2000);
    }
    for (unsigned turn = 0; turn < 40; turn++) {
        one.rig.cpu.run(31);
        other.rig.cpu.run(31);
        CHECK(unlike(one, other).empty() && calls[0] == calls[1]);
    }
    CHECK(calls[0] > 50 && !one.rig.diag.stopped());
    CHECK(!K0rTranslator::possible() ||
          (one.rig.cpu.translator()->ran() > 100 && one.rig.cpu.translator()->flushes() > 5));
}

}  // namespace

}  // namespace vitaemu
