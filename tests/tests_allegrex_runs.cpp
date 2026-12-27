// The PSP's processor, translated: it has to do the same as the interpreter, which tests_allegrex.cpp
// and tests_vfpu.cpp check by itself. Registered from tests.cpp.
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "allegrex_asm.h"
#include "cpu/allegrex/allegrex.h"
#include "cpu/allegrex/allegrex_translator.h"
#include "test_util.h"

namespace vitaemu {

using namespace allegrexasm;

namespace {

constexpr std::uint32_t kRamAt = 0x08000000, kRamSize = 0x10000, kCode = 0x08001000, kVector = 0x88000800;
constexpr std::uint32_t kDevice = 0x1C100000, kSpin = 0x1000FFFF;  // beq zero, zero to itself

struct AtOnce {  // no place has to be reached twice
    unsigned before = std::exchange(AllegrexTranslator::patience_by_default, 0u);
    AtOnce() = default;
    AtOnce(const AtOnce&) = delete;
    AtOnce& operator=(const AtOnce&) = delete;
    AtOnce(AtOnce&&) = delete;
    AtOnce& operator=(AtOnce&&) = delete;
    ~AtOnce() { AllegrexTranslator::patience_by_default = before; }
};

struct Machine;

// Notes what is done to it, and when. A write can raise and drop lines, end the run, change the
// program with or without a word to the processor, and have the memory mapped another way.
struct Gadget : Device {
    explicit Gadget(Machine& machine) : m(machine) {}
    const char* name() const override { return "gadget"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void note(std::uint32_t what);
    std::vector<std::uint32_t> log;
    Machine& m;
};

struct Machine {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(kRamSize), second = std::make_shared<Ram>(kRamSize);
    std::shared_ptr<Gadget> dev = std::make_shared<Gadget>(*this);
    bool turned = false;
    Allegrex cpu{bus, diag};

    Machine() {
        map();
        cpu.stop_on_reserved_instruction = false;
    }
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;
    Machine(Machine&&) = delete;
    Machine& operator=(Machine&&) = delete;
    ~Machine() = default;
    void map() {  // the lower half is always the same: the programs are there
        bus = Bus{};
        bus.map_ram(kRamAt, ram, 0, kRamSize / 2, "main");
        bus.map_ram(kRamAt + kRamSize / 2, turned ? second : ram, kRamSize / 2, kRamSize / 2, "bank");
        bus.map_ram(0x00010000, second, 0, 0x4000, "scratchpad");
        bus.map_device(kDevice, 0x100, dev);
        bus.set_observer(&diag);
    }
    void poke(std::uint32_t addr, std::uint32_t v) const {
        std::memcpy(ram->bytes().data() + (addr & (kRamSize - 1)), &v, 4);
    }
};

void Gadget::note(std::uint32_t what) {
    if (log.size() < 4000) {
        log.push_back(what);
        log.push_back(static_cast<std::uint32_t>(m.cpu.cycles()));
        log.push_back(m.diag.pc());
        log.push_back(static_cast<std::uint32_t>(m.cpu.instructions()));
    }
}
std::uint32_t Gadget::read(Addr offset, unsigned size) {
    note(offset << 8 | size);
    return (offset + 1) * 0x9E3779B9u ^ static_cast<std::uint32_t>(m.cpu.cycles());
}
void Gadget::write(Addr offset, unsigned size, std::uint32_t value) {
    note(offset << 8 | size | 0x80);
    note(value);
    Allegrex& cpu = m.cpu;
    switch (offset >> 2 & 15) {
    case 0: cpu.set_irq(value % 6, true); break;
    case 1: cpu.set_irq(value % 6, false); break;
    case 2: cpu.end_run(); break;
    case 3: {  // the program: a word of it becomes a copy of another one
        const std::uint32_t to = value % 80 * 4;
        const std::uint32_t from = value / 80 % 80 * 4;
        std::memcpy(m.ram->bytes().data() + 0x1000 + to, m.ram->bytes().data() + 0x1000 + from, 4);
        if (value >> 31)
            cpu.invalidate_code((kCode & 0x1FFFFFFF) + to, 4);
        break;
    }
    case 4:
        m.turned = value & 1;
        m.map();
        break;
    default: break;
    }
}

struct Pair {
    Machine one, other;  // translated, and interpreted
    explicit Pair(bool exact = false) {
        for (Machine* m : both)
            m->cpu.exact_vectors(exact);
        one.cpu.translated(true);
        other.cpu.translated(false);
    }
    Machine* both[2] = {&one, &other};
    Machine** begin() { return both; }
    Machine** end() { return both + 2; }

    std::string unlike() const {
        const Allegrex& x = one.cpu;
        const Allegrex& y = other.cpu;
        const auto numbers = [](const char* what, const std::uint32_t* a, const std::uint32_t* b, unsigned n) {
            char text[80];
            for (unsigned i = 0; i < n; i++) {
                if (a[i] != b[i]) {
                    std::snprintf(text, sizeof text, "%s %u: %08x, not %08x", what, i, a[i], b[i]);
                    return std::string(text);
                }
            }
            return std::string();
        };
        if (one.diag.stopped() != other.diag.stopped())
            return "only one of them stopped: " + (one.diag.stopped() ? one : other).diag.report().detail;
        if (one.diag.stopped() &&
            (one.diag.report().kind != other.diag.report().kind || one.diag.report().pc != other.diag.report().pc ||
             one.diag.report().detail != other.diag.report().detail))
            return "they stopped at different things: " + one.diag.report().detail + "; " + other.diag.report().detail;
        const std::uint32_t a[] = {x.pc(), x.hi, x.lo, x.fcr31, x.sleeping()};
        const std::uint32_t b[] = {y.pc(), y.hi, y.lo, y.fcr31, y.sleeping()};
        for (const std::string& s :
             {numbers("pc, hi, lo, fcr31, asleep", a, b, 5), numbers("register", x.gpr, y.gpr, 32),
              numbers("cop0", x.cop0, y.cop0, 32), numbers("ctrl0", x.ctrl0, y.ctrl0, 32),
              numbers("fpr", x.fpr, y.fpr, 32), numbers("vector register", x.vfpu.v, y.vfpu.v, 128),
              numbers("vector control", x.vfpu.ctrl, y.vfpu.ctrl, vfpuctrl::count)}) {
            if (!s.empty())
                return s;
        }
        if (x.instructions() != y.instructions() || x.cycles() != y.cycles())
            return std::to_string(x.instructions()) + " instructions, not " + std::to_string(y.instructions());
        if (std::memcmp(one.ram->bytes().data(), other.ram->bytes().data(), kRamSize) != 0 ||
            std::memcmp(one.second->bytes().data(), other.second->bytes().data(), kRamSize) != 0)
            return "memory";
        if (one.dev->log != other.dev->log)
            return "accesses to the device";
        if (one.diag.pc() != other.diag.pc())
            return "what the bus thinks where the program is";
        return {};
    }
    std::string run(std::uint64_t cycles) {
        const RunResult x = one.cpu.run(cycles);
        const RunResult y = other.cpu.run(cycles);
        return x.cycles != y.cycles || x.reason != y.reason
                   ? std::to_string(x.cycles) + " cycles, not " + std::to_string(y.cycles)
                   : unlike();
    }
    std::uint64_t ran() const { return one.cpu.translator() ? one.cpu.translator()->ran() : 0; }
    std::uint64_t called() const { return one.cpu.translator() ? one.cpu.translator()->called() : 0; }
};

// A pair that goes on until it has stopped at something, which nothing takes back.
class Pairs {
public:
    explicit Pairs(bool exact = false) : exact_(exact) {}
    Pair& next() {
        if (pair_ && pair_->one.diag.stopped()) {
            add();
            pair_.reset();
        }
        if (!pair_)
            pair_ = std::make_unique<Pair>(exact_);
        return *pair_;
    }
    void add() {
        ran += pair_->ran();
        called += pair_->called();
        all += pair_->other.cpu.instructions();
        pair_.reset();
    }
    std::uint64_t all = 0, ran = 0, called = 0;
    void tell() {
        add();
        std::printf("%llu instructions, %llu translated, %llu of them by the interpreter's functions\n",
                    static_cast<unsigned long long>(all), static_cast<unsigned long long>(ran),
                    static_cast<unsigned long long>(called));
    }

private:
    bool exact_;
    std::unique_ptr<Pair> pair_;
};

class Programs {
public:
    explicit Programs(unsigned seed) : random_(seed) {}
    std::uint32_t any(std::uint32_t most) { return static_cast<std::uint32_t>(random_()) % most; }
    std::uint32_t bits() { return static_cast<std::uint32_t>(random_()); }

    std::uint32_t single() {  // as an FPU sees it
        static constexpr std::uint32_t kEdges[] = {
            0,          0x3F800000, 0x7F800000, 0x7FC00000, 0x7F800001, 1,          0x007FFFFF, 0x00800000, 0x7F7FFFFF,
            0x4F000000, 0x4EFFFFFF, 0x3F000000, 0x40000000, 0x7FFFFFFF, 0x33800000, 0x5F000000, 0x1F800000, 0x20000000};
        switch (any(8)) {
        case 0: return kEdges[any(static_cast<std::uint32_t>(std::size(kEdges)))] | any(2) << 31;
        case 1: return bits();
        case 2: return std::bit_cast<std::uint32_t>(static_cast<float>(static_cast<int>(any(9)) - 4));
        case 3: return std::bit_cast<std::uint32_t>((static_cast<float>(any(33)) - 16) * 0.5f);
        default: return (bits() & 0x807FFFFF) | (118 + any(18)) << 23;
        }
    }
    std::uint32_t value() {
        const std::uint32_t segment = any(3) ? 0 : 0x80000000;
        switch (any(10)) {
        case 0: return any(64);
        case 1: return 0u - any(4);
        case 2: return 0x80000000u - any(2);
        case 3: return bits();
        case 4: return segment | (kCode + 4 * any(80) + (any(6) == 0 ? any(4) : 0));
        case 5: return any(4) ? kDevice + 4 * any(16) : 0x00010000 + 4 * any(0x1000);
        case 6: return single();
        default: {  // in the upper part of the memory, now and then off a line's start
            const std::uint32_t offset = any(3) ? 0 : off_the_start();  // drawn before the line is
            return segment | (kRamAt + 0x4000 + 16 * any(0xB00) + offset);
        }
        }
    }
    std::uint32_t off_the_start() { return any(5) ? 4 * any(4) : any(16); }

    std::uint32_t instruction(const AllegrexInsn& row) {
        std::uint32_t op = row.match | (bits() & ~row.mask);
        const std::uint32_t major = op >> 26;
        const bool branch = (major >= 4 && major <= 7) || (major >= 0x14 && major <= 0x17) ||
                            (major == 1 && !(row.match >> 19 & 1)) || row.match >> 24 == 0x45 ||
                            row.match >> 24 == 0x49;
        if (branch && any(20)) {
            op = (op & 0xFFFF0000) | ((any(40) - 20) & 0xFFFF);
        } else if (major >= 0x20 && major != 0x2F && any(8) &&
                   (major < 0x34 || major == 0x35 || major == 0x36 || (major >= 0x38 && major < 0x3C) ||
                    major >= 0x3D) &&
                   major != 0x3C && major != 0x3F) {
            op = (op & 0xFFFF0003) | (any(4) ? 16 * any(8) : 4 * any(32));
        } else if (major == 2 || major == 3) {
            op = (op & 0xFC000000) | ((kCode + 4 * any(80)) >> 2 & 0x03FFFFFF);
        } else if (row.match == 0x40800000 || row.match == 0x40000000) {
            static constexpr unsigned kKnown[] = {8, 9, 11, 12, 12, 12, 13, 14, 15, 16, 21, 22, 24, 28, 29, 30};
            op = (op & ~(31u << 11)) | kKnown[any(static_cast<std::uint32_t>(std::size(kKnown)))] << 11;
        }
        return op;
    }
    const AllegrexInsn& row() {
        const auto table = allegrex_table();
        for (;;) {
            const AllegrexInsn& r = table[any(static_cast<std::uint32_t>(table.size()))];
            // What would end or bend most programs.
            const bool rare =
                r.match == 0x70000000 || r.match >> 24 == 0xDC || r.match >> 24 == 0xDD || r.match >> 24 == 0xDE ||
                r.match == 0x40800000 || r.match == 0x44C00000 || r.match == 0x0000000C || r.match == 0x0000000D ||
                r.match == 0x42000018 || !std::strcmp(r.name, "vsbn") || !std::strcmp(r.name, "vsbz") ||
                !std::strcmp(r.name, "vlgb") || !std::strcmp(r.name, "vwbn") || !std::strcmp(r.name, "vcst") ||
                (r.match >> 26 == 0 && (r.match & 63) >= 0x30) || r.match >> 19 == 0x04080000u >> 19;
            if (!rare || !any(8))
                return r;
        }
    }
    static std::string words(const Machine& m, unsigned count) {
        std::string text;
        for (unsigned n = 0; n < count; n++) {
            std::uint32_t op;
            std::memcpy(&op, m.ram->bytes().data() + 0x1000 + 4 * n, 4);
            const AllegrexInsn* insn = allegrex_decode(op);
            char line[64];
            std::snprintf(line, sizeof line, " %x:%08x(%s)", 4 * n, op, insn ? insn->name : "?");
            text += line;
        }
        return text;
    }

    void registers(Pair& p) {
        std::uint32_t g[32];
        std::uint32_t f[32];
        std::uint32_t v[128];
        std::uint32_t hi = value();
        std::uint32_t lo = value();
        for (std::uint32_t& x : g)
            x = value();
        for (std::uint32_t& x : f)
            x = any(8) ? single() : value();
        for (std::uint32_t& x : v)
            x = any(12) ? single() : value();
        const std::uint32_t cc = any(64);
        for (Machine* m : p) {
            std::copy(g + 1, g + 32, m->cpu.gpr + 1);
            std::copy(f, f + 32, m->cpu.fpr);
            std::copy(v, v + 128, m->cpu.vfpu.v);
            m->cpu.vfpu.ctrl[vfpuctrl::cc] = cc;
            m->cpu.hi = hi;
            m->cpu.lo = lo;
        }
    }
    // The same for both: a program among jumps to themselves, exceptions that go on behind what
    // caused them, registers; in user mode now and then, and now and then without the FPU or the vector unit.
    void start(Pair& p, const std::vector<std::uint32_t>& code) {
        Asm vector(kVector);
        vector.mfc0(k0, c0::epc);
        vector.addiu(k0, k0, 4);
        vector.mtc0(k0, c0::epc);
        vector.mfc0(k1, c0::cause);
        vector.li(k0, kDevice + 4);  // the line that is up, if there is one
        vector.srl(k1, k1, 10);
        vector.andi(k1, k1, 0x3F);
        const std::string on = "on";
        vector.beq(k1, zero, on);
        vector.clz(k1, k1);
        vector.xori(k1, k1, 31);
        vector.sw(k1, 0, k0);
        vector.label(on);
        vector.eret();
        const auto handler = vector.bytes();
        const bool user = any(6) == 0;
        const std::uint32_t status = (any(12) ? c0status::cu1 : 0) | (any(12) ? c0status::cu2 : 0) |
                                     (any(4) ? c0status::cu0 : 0) | (user ? c0status::user : 0) |
                                     (any(3) ? c0status::ie | 0xFC00 : 0);
        const std::uint32_t compare = any(3000);
        const std::uint32_t rounding = any(10) ? 0 : any(4) | any(2) << 24;
        const std::uint32_t at = !user && any(2) ? 0x80000000 : 0;
        std::vector<std::uint8_t> data(0x3000);
        for (std::uint8_t& b : data)
            b = static_cast<std::uint8_t>(bits());
        for (Machine* m : p) {
            std::uint8_t* const ram = m->ram->bytes().data();
            for (std::uint32_t n = 0; n < 0x3000; n += 4)
                m->poke(0x1000 + n, n & 4 ? 0 : kSpin);
            std::memcpy(ram + 0x1000, code.data(), 4 * code.size());
            std::memcpy(ram + (kVector & (kRamSize - 1)), handler.data(), handler.size());
            std::memcpy(ram + 0x4000 + 0x1000 * (compare % 8), data.data(), data.size());
            m->turned = false;
            m->map();
            m->cpu.reset();
            m->cpu.set_pc(kCode | at);
            m->cpu.write_cop0(c0::ebase, kVector);
            m->cpu.write_cop0(c0::count, 0);
            m->cpu.write_cop0(c0::compare, compare);
            m->cpu.write_cop0(c0::status, status);
            m->cpu.fcr31 = rounding;
            m->dev->log.clear();
        }
        registers(p);
    }

private:
    std::mt19937 random_;
};

// Every row of the table, with fields and operands at random: in the middle of a program, and in the
// delay slot of a jump. Programs are translated from what the interpreter has decoded, so each runs
// several times.
TEST(allegrex_translated_every_instruction) {
    if (!AllegrexTranslator::possible())
        throw TestSkip("translated code cannot run here");
    const AtOnce at_once;
    Programs make(1);
    Pairs pairs;
    for (const AllegrexInsn& row : allegrex_table()) {
        for (unsigned n = 0; n < 60; n++) {
            Pair& p = pairs.next();
            std::vector<std::uint32_t> code;
            const std::uint32_t op = make.instruction(row);
            if (n % 6 == 5) {
                code = {Asm::r(0, make.any(32), 0, make.any(32), 0, 0x09), op, make.instruction(make.row()), kSpin, 0};
            } else if (n % 6 == 4) {
                code = {make.instruction(row), op, make.instruction(row), 0, kSpin, 0};
            } else {
                code = {0x34080001, op, 0x25290003, 0, kSpin, 0};
            }
            make.start(p, code);
            const std::uint32_t from = p.one.cpu.pc();
            for (unsigned times = 0; times < 5 && !p.one.diag.stopped(); times++) {
                if (times) {
                    make.registers(p);
                    for (Machine* m : p)
                        m->cpu.set_pc(from);
                }
                const std::string wrong = p.run(100);
                if (!wrong.empty()) {
                    throw TestFailure(std::string(row.name) + ", time " + std::to_string(times) + ": " + wrong + ";" +
                                      Programs::words(p.one, static_cast<unsigned>(code.size())));
                }
            }
        }
    }
    pairs.tell();
    CHECK(pairs.ran > pairs.all / 2);
}

// Every row again, with nothing but the numbers at which something is special, each of the first operand
// with each of the second.
TEST(allegrex_translated_corners) {
    if (!AllegrexTranslator::possible())
        throw TestSkip("translated code cannot run here");
    static constexpr std::uint32_t kWhole[] = {0,          1,          2,          31,         32,
                                               0x7F,       0x80,       0x7FFF,     0x8000,     0x7FFFFFFF,
                                               0x80000000, 0x80000001, 0xFFFF8000, 0xFFFFFFFE, 0xFFFFFFFF};
    static constexpr std::uint32_t kSingle[] = {0,          1,          0x007FFFFF, 0x00800000, 0x1F800000,
                                                0x3EFFFFFF, 0x3F000000, 0x3F7FFFFF, 0x3F800000, 0x40000000,
                                                0x4B000000, 0x4EFFFFFF, 0x4F000000, 0x5F000000, 0x7F7FFFFF,
                                                0x7F800000, 0x7F800001, 0x7FC00000, 0x7FFFFFFF};
    constexpr auto kWholes = static_cast<unsigned>(std::size(kWhole));
    constexpr unsigned kSingles = 2 * static_cast<unsigned>(std::size(kSingle));
    const auto single = [](unsigned n) { return kSingle[n / 2 % std::size(kSingle)] | (n & 1) << 31; };
    const AtOnce at_once;
    Programs make(4);
    Pairs pairs;
    for (const AllegrexInsn& row : allegrex_table()) {
        const std::uint32_t major = row.match >> 26;
        const bool fpu = major == 0x11;
        const bool vector = major == 0x18 || major == 0x19 || major == 0x1B ||
                            (major >= 0x34 && major != 0x35 && major != 0x36 && major != 0x38 && major < 0x3D);
        const bool whole = major == 0 || (major >= 8 && major < 0x10) || major == 0x1C || major == 0x1F;
        if (!(fpu || vector || whole) || row.match >> 24 == 0x45)
            continue;
        for (unsigned fields = 0; fields < (vector ? 6u : 2u); fields++) {
            std::uint32_t op = make.instruction(row);
            const auto put = [&](unsigned bit, bool on) {
                if (!(row.mask >> bit & 1))
                    op = (op & ~(1u << bit)) | (on ? 1u << bit : 0);
            };
            if (whole) {
                put(21, true);
                put(16, false);
            }  // an odd register and an even one
            else if (fpu) {
                put(11, true);
                put(16, false);
            }
            std::vector<std::uint32_t> code = {op, 0, kSpin, 0};
            if (vector && fields % 2)  // with a prefix for the first, the second or the result
                code.insert(code.begin(), 0xDC000000 | make.any(3) << 24 | (make.bits() & 0x000FFFFF));
            const unsigned others = fpu ? kSingles * kSingles : 200;
            const unsigned rounds = whole ? kWholes * kWholes : others;
            std::uint32_t from = 0;
            for (unsigned n = 0; n < rounds; n++) {
                Pair& p = pairs.next();
                if (!n || !p.other.cpu.instructions()) {
                    make.start(p, code);
                    for (Machine* m : p)
                        m->cpu.write_cop0(c0::status, c0status::cu1 | c0status::cu2);
                    from = p.one.cpu.pc();
                }
                std::uint32_t v[128];
                for (std::uint32_t& x : v)
                    x = single(make.any(kSingles));
                const std::uint32_t cc = make.any(64);
                for (Machine* m : p) {
                    for (unsigned i = 1; i < 32; i++)
                        m->cpu.gpr[i] = kWhole[(i & 1 ? n : n / kWholes) % kWholes];
                    for (unsigned i = 0; i < 32; i++)
                        m->cpu.fpr[i] = single((i & 1 ? n : n / kSingles) % kSingles);
                    std::copy(v, v + 128, m->cpu.vfpu.v);
                    m->cpu.vfpu.ctrl[vfpuctrl::cc] = cc;
                    m->cpu.hi = kWhole[n % 7];
                    m->cpu.lo = kWhole[n % 11];
                    m->cpu.set_pc(from);
                }
                const std::string wrong = p.run(64);
                if (!wrong.empty()) {
                    throw TestFailure(std::string(row.name) + ", round " + std::to_string(n) + ": " + wrong + ";" +
                                      Programs::words(p.one, static_cast<unsigned>(code.size())));
                }
            }
        }
    }
    pairs.tell();
    CHECK(pairs.ran > pairs.all / 2);
}

// A program of a user's that gets to where only the kernel may be: over the end of its half, or from its
// beginning backwards.
TEST(allegrex_translated_over_the_edge) {
    if (!AllegrexTranslator::possible())
        throw TestSkip("translated code cannot run here");
    const AtOnce at_once;
    struct Way {
        const char* what;
        std::uint32_t pc;
        std::vector<std::uint32_t> code;
    };
    const Way ways[] = {
        {"on to the next", 0x7FFFFFF0, {0x24420001, 0x24420001, 0x24420001, 0x24420001}},
        {"by a branch", 0x7FFFFFF0, {0x10000003, 0x24420001, 0, 0}},
        {"by a branch that depends", 0x7FFFFFF0, {0x10220003, 0x24420001, 0, 0}},
        {"by a likely one", 0x7FFFFFF0, {0x50220003, 0x24420001, 0, 0}},
        {"backwards", 0, {0x1022FFF0, 0x24420001, kSpin, 0}},
    };
    for (const Way& way : ways) {
        Programs make(5);
        Pair p;
        make.start(p, {kSpin, 0});
        for (Machine* m : p) {
            m->bus.map_ram(0x1FFFF000, m->second, 0x4000, 0x1000, "end");
            m->bus.map_ram(0, m->second, 0x5000, 0x1000, "beginning");
            std::uint8_t* const at = m->second->bytes().data();
            const std::uint32_t kernel[] = {0x24630001, kSpin, 0, 0};  // what is there runs as the kernel
            std::memcpy(at + 0x5000, kernel, sizeof kernel);
            m->cpu.write_cop0(c0::status, 0);
            m->cpu.set_pc(0x80000000);
        }
        for (unsigned times = 0; times < 4; times++) {
            std::string wrong = p.run(100);
            for (Machine* m : p) {
                if (!times) {
                    std::memcpy(m->second->bytes().data() + (way.pc ? 0x4FF0 : 0x5000), way.code.data(), 16);
                    m->cpu.invalidate_code(0, 0x20000000);
                }
                m->cpu.gpr[1] = m->cpu.gpr[2] = 7;
                m->cpu.write_cop0(c0::status, c0status::user);
                m->cpu.set_pc(way.pc);
            }
            if (!wrong.empty())
                throw TestFailure(std::string(way.what) + ", time " + std::to_string(times) + ": " + wrong);
        }
        CHECK(p.ran() > 0);
    }
}

void run_programs(unsigned seed, unsigned count, bool exact) {
    if (!AllegrexTranslator::possible())
        throw TestSkip("translated code cannot run here");
    const AtOnce at_once;
    Programs make(seed);
    Pairs pairs(exact);
    for (unsigned n = 0; n < count; n++) {
        Pair& p = pairs.next();
        std::vector<std::uint32_t> code(8 + make.any(56));
        for (std::uint32_t& op : code)
            op = make.instruction(make.row());
        if (make.any(3))  // and again
        {
            code.push_back(0x10000000 | ((0u - static_cast<std::uint32_t>(code.size()) - 1) & 0xFFFF));
            code.push_back(0);
        }
        make.start(p, code);
        for (unsigned turn = 0; turn < 12 && !p.one.diag.stopped(); turn++) {
            if (turn && !make.any(3))
                make.registers(p);
            if (!make.any(10)) {  // from outside
                const unsigned line = make.any(6);
                const bool up = make.any(2);
                for (Machine* m : p)
                    m->cpu.set_irq(line, up);
            }
            if (!make.any(10)) {
                const std::uint32_t at = 4 * make.any(static_cast<std::uint32_t>(code.size()));
                const std::uint32_t op = make.instruction(make.row());
                const bool told = make.any(2);
                for (Machine* m : p) {
                    m->poke(kCode + at, op);
                    if (told)
                        m->cpu.invalidate_code(kCode + at, 4);
                }
            }
            const std::uint64_t cycles = make.any(4) ? 64 + make.any(1000) : 1 + make.any(100);
            const std::string wrong = p.run(cycles);
            if (!wrong.empty()) {
                throw TestFailure("program " + std::to_string(n) + ", turn " + std::to_string(turn) + ": " + wrong +
                                  ";" + Programs::words(p.one, static_cast<unsigned>(code.size())));
            }
        }
    }
    pairs.tell();
    CHECK(pairs.ran > pairs.all / 2);
}

TEST(allegrex_translated_programs) { run_programs(2, 6000, false); }
TEST(allegrex_translated_exact) { run_programs(3, 3000, true); }  // the vector unit as a PSP's

// Which instructions a block leaves to the interpreter's functions, on operands that are nothing special.
TEST(allegrex_translated_left_over) {
    if (!AllegrexTranslator::possible())
        throw TestSkip("translated code cannot run here");
    const AtOnce at_once;
    Programs make(3);
    std::set<std::string> left;
    auto m = std::make_unique<Machine>();
    for (const AllegrexInsn& row : allegrex_table()) {
        bool native = false;
        for (unsigned n = 0; n < 400 && !native; n++) {
            if (m->diag.stopped())
                m = std::make_unique<Machine>();
            Allegrex& cpu = m->cpu;
            cpu.translated(true);
            std::uint32_t code[] = {make.instruction(row), 0, 0, kSpin, 0};
            if (!std::strcmp(row.name, "tnei"))
                code[0] &= 0xFC1F0000;  // zero is zero: no trap
            std::memcpy(m->ram->bytes().data() + 0x1000, code, sizeof code);
            cpu.reset();
            cpu.write_cop0(c0::ebase, kVector);
            cpu.write_cop0(c0::status, c0status::cu1 | c0status::cu2);
            std::uint64_t before = 0;
            for (unsigned times = 0; times < 3 && !m->diag.stopped(); times++) {
                for (unsigned i = 1; i < 32; i++)
                    cpu.gpr[i] = kRamAt + 0x4000 + 16 * i;
                for (std::uint32_t& x : cpu.fpr)
                    x = 0x3F800000 + make.any(0x01000000);  // 1 to 4
                for (std::uint32_t& x : cpu.vfpu.v)
                    x = 0x3F800000 + make.any(0x01000000);
                before = cpu.translator() ? cpu.translator()->called() : 0;
                cpu.set_pc(kCode);
                cpu.run(64);
            }
            native = !m->diag.stopped() && !cpu.sleeping() && cpu.translator()->translated(kCode) &&
                     cpu.translator()->called() == before;
        }
        if (!native)
            left.insert(row.name);
    }
    std::string text;
    for (const std::string& name : left)
        text += " " + name;
    std::printf("left to the interpreter's functions:%s\n", text.c_str());
    const std::set<std::string> expected = {
        "break",  "ceil.w.s", "cfc0",    "ctc0",  "ctc1",   "eret",   "floor.w.s", "halt",  "bitrev", "mfc0",  "mtc0",
        "mtic",   "sc",       "syscall", "lvl.q", "lvr.q",  "svl.q",  "svr.q",     "vasin", "vc2i",   "vcos",  "vexp2",
        "vf2h",   "vf2id",    "vf2iu",   "vh2f",  "vi2c",   "vi2s",   "vi2uc",     "vi2us", "vlgb",   "vlog2", "vnsin",
        "vrexp2", "vrndf1",   "vrndf2",  "vrndi", "vrnds",  "vrot",   "vs2i",      "vsbn",  "vsbz",   "vsin",  "vsocp",
        "vsrt1",  "vsrt2",    "vsrt3",   "vsrt4", "vt4444", "vt5551", "vt5650",    "vuc2i", "vus2i",  "vwbn"};
    CHECK(left == expected);
}

}  // namespace

}  // namespace vitaemu
