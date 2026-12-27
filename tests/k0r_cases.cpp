// The cases of every instruction. Opcodes are written out here a second time, from the
// manual's maps, and not taken from the table under test.
#include "k0r_case.h"

#include <cstdio>

namespace vitaemu {

namespace {

using Change = std::function<void(K0rState&)>;

constexpr const char* kR[] = {"X", "A", "C", "B", "E", "D", "L", "H"};
constexpr const char* kRp[] = {"AX", "BC", "DE", "HL"};

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
Bytes lo_hi(unsigned v) { return {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)}; }

// How an instruction reaches 0xF0000 + t: its operand bytes, and the registers it needs.
struct Mode {
    std::string text;
    Bytes operands;
    Change setup;
};

Mode mode(const std::string& text, unsigned t) {
    const Change nothing = [](K0rState&) {};
    const auto pair = [](unsigned n, unsigned v) { return Change([=](K0rState& s) { s.rp(n, v); }); };
    if (text == "saddr" || text == "saddrp" || text == "sfr" || text == "sfrp")
        return {text, {static_cast<std::uint8_t>(t)}, nothing};
    if (text == "!addr16")
        return {text, lo_hi(t), nothing};
    if (text == "[DE]")
        return {text, {}, pair(2, t)};
    if (text == "[DE + byte]")
        return {text, {0x86}, pair(2, t - 0x86)};
    if (text == "[HL]")
        return {text, {}, pair(3, t)};
    if (text == "[HL + byte]")
        return {text, {0x86}, pair(3, t - 0x86)};
    if (text == "[HL + B]") {
        return {text, {}, [=](K0rState& s) {
                    s.rp(3, t - 0x94);
                    s.b = 0x94;
                }};
    }
    if (text == "[HL + C]") {
        return {text, {}, [=](K0rState& s) {
                    s.rp(3, t - 0xA6);
                    s.c = 0xA6;
                }};
    }
    if (text == "word[B]")
        return {text, lo_hi(t - 0x94), [](K0rState& s) { s.b = 0x94; }};
    if (text == "word[C]")
        return {text, lo_hi(t - 0xA6), [](K0rState& s) { s.c = 0xA6; }};
    if (text == "word[BC]")
        return {text, lo_hi(t - 0x0234), pair(1, 0x0234)};
    if (text == "[SP + byte]")
        return {text, {0x86}, [=](K0rState& s) { s.sp = static_cast<std::uint16_t>(t - 0x86); }};
    throw TestFailure("no addressing mode " + text);
}

constexpr unsigned kRamAt = 0xFE46, kFlashAt = 0x3456;
unsigned place(const std::string& text) { return text.starts_with("sfr") ? 0xFF46 : kRamAt; }
bool from_flash(const std::string& text) { return !text.starts_with("s") && text != "[SP + byte]"; }

struct Form {
    const char* code;
    const char* mode;
};

struct List {
    std::vector<K0rCase> cases;
    void add(std::string text, Bytes code, Change before, Change after, unsigned clocks = 1) {
        cases.push_back({std::move(text), std::move(code), std::move(before), std::move(after), clocks, false});
    }
    void keep(std::string text, Bytes code, Change before, Change after, unsigned clocks = 1) {
        cases.push_back({std::move(text), std::move(code), std::move(before), std::move(after), clocks, true});
    }
};

const Change none = [](K0rState&) {};

}  // namespace

std::vector<K0rCase> transfer_cases() {
    List l;
    // ---- 8 bits
    const Form loads[] = {{"8D", "saddr"},       {"8E", "sfr"},     {"8F", "!addr16"},     {"89", "[DE]"},
                          {"8A", "[DE + byte]"}, {"8B", "[HL]"},    {"8C", "[HL + byte]"}, {"61C9", "[HL + B]"},
                          {"61E9", "[HL + C]"},  {"09", "word[B]"}, {"29", "word[C]"},     {"49", "word[BC]"},
                          {"88", "[SP + byte]"}};
    for (const Form& f : loads) {
        const unsigned t = place(f.mode);
        Mode m = mode(f.mode, t);
        l.keep(
            "MOV A, " + m.text, hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.mem[0xF0000 + t] = 0x5A;
            },
            [](K0rState& s) { s.a = 0x5A; });
        if (!from_flash(f.mode))
            continue;
        m = mode(f.mode, kFlashAt);
        l.keep(
            "MOV A, " + m.text, hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.mem[kFlashAt] = 0xA5;
            },
            [](K0rState& s) { s.a = 0xA5; }, 4);
    }
    const Form stores[] = {{"9D", "saddr"},       {"9E", "sfr"},     {"9F", "!addr16"},     {"99", "[DE]"},
                           {"9A", "[DE + byte]"}, {"9B", "[HL]"},    {"9C", "[HL + byte]"}, {"61D9", "[HL + B]"},
                           {"61F9", "[HL + C]"},  {"18", "word[B]"}, {"28", "word[C]"},     {"48", "word[BC]"},
                           {"98", "[SP + byte]"}};
    for (const Form& f : stores) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep(
            "MOV " + m.text + ", A", hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.a = 0x5A;
            },
            [=](K0rState& s) { s.mem[0xF0000 + t] = 0x5A; });
    }
    const Form store_byte[] = {{"CD", "saddr"},       {"CE", "sfr"},         {"CF", "!addr16"},
                               {"CA", "[DE + byte]"}, {"CC", "[HL + byte]"}, {"19", "word[B]"},
                               {"38", "word[C]"},     {"39", "word[BC]"},    {"C8", "[SP + byte]"}};
    for (const Form& f : store_byte) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep("MOV " + m.text + ", #byte", hex(f.code) + m.operands + Bytes{0xA5}, m.setup,
               [=](K0rState& s) { s.mem[0xF0000 + t] = 0xA5; });
    }
    for (unsigned n = 0; n < 8; ++n) {
        const std::string r = kR[n];
        l.keep("MOV " + r + ", #byte", {static_cast<std::uint8_t>(0x50 + n), 0x5A}, none,
               [=](K0rState& s) { s.r[n] = 0x5A; });
        if (n == 1)
            continue;
        l.keep(
            "MOV A, " + r, {static_cast<std::uint8_t>(0x60 + n)}, [=](K0rState& s) { s.r[n] = 0x5A; },
            [](K0rState& s) { s.a = 0x5A; });
        l.keep(
            "MOV " + r + ", A", {static_cast<std::uint8_t>(0x70 + n)}, [](K0rState& s) { s.a = 0xA5; },
            [=](K0rState& s) { s.r[n] = 0xA5; });
        l.keep(
            "XCH A, " + r, n ? Bytes{0x61, static_cast<std::uint8_t>(0x88 + n)} : Bytes{0x08},
            [=](K0rState& s) {
                s.a = 0xA5;
                s.r[n] = 0x5A;
            },
            [=](K0rState& s) {
                s.a = 0x5A;
                s.r[n] = 0xA5;
            });
    }
    const struct {
        std::uint8_t row;
        unsigned n;
    } xbc[] = {{0xD0, 0}, {0xE0, 3}, {0xF0, 2}};
    for (const auto& [row, n] : xbc) {
        const std::string r = kR[n];
        l.keep(
            "MOV " + r + ", saddr", {static_cast<std::uint8_t>(row + 8), 0x46},
            [](K0rState& s) { s.mem[0xFFE46] = 0x5A; }, [=](K0rState& s) { s.r[n] = 0x5A; });
        l.keep(
            "MOV " + r + ", !addr16", {static_cast<std::uint8_t>(row + 9), 0x46, 0xFE},
            [](K0rState& s) { s.mem[0xFFE46] = 0x5A; }, [=](K0rState& s) { s.r[n] = 0x5A; });
        l.keep(
            "MOV " + r + ", !addr16", {static_cast<std::uint8_t>(row + 9), 0x56, 0x34},
            [](K0rState& s) { s.mem[0x03456] = 0xA5; }, [=](K0rState& s) { s.r[n] = 0xA5; }, 4);
    }
    const Form exchanges[] = {{"61A8", "saddr"},       {"61AB", "sfr"},         {"61AA", "!addr16"},
                              {"61AE", "[DE]"},        {"61AF", "[DE + byte]"}, {"61AC", "[HL]"},
                              {"61AD", "[HL + byte]"}, {"61B9", "[HL + B]"},    {"61A9", "[HL + C]"}};
    for (const Form& f : exchanges) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep(
            "XCH A, " + m.text, hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.a = 0x5A;
                s.mem[0xF0000 + t] = 0xA5;
            },
            [=](K0rState& s) {
                s.a = 0xA5;
                s.mem[0xF0000 + t] = 0x5A;
            },
            2);
    }
    for (unsigned one = 0; one < 2; ++one) {
        const std::string name = one ? "ONEB " : "CLRB ";
        const std::string wide = one ? "ONEW " : "CLRW ";
        const std::uint8_t row = one ? 0xE0 : 0xF0;
        const auto v = static_cast<std::uint8_t>(one);
        for (unsigned n = 0; n < 4; ++n)
            l.keep(name + kR[n], {static_cast<std::uint8_t>(row + n)}, none, [=](K0rState& s) { s.r[n] = v; });
        l.keep(name + "saddr", {static_cast<std::uint8_t>(row + 4), 0x46}, none,
               [=](K0rState& s) { s.mem[0xFFE46] = v; });
        l.keep(name + "!addr16", {static_cast<std::uint8_t>(row + 5), 0x46, 0xFE}, none,
               [=](K0rState& s) { s.mem[0xFFE46] = v; });
        l.keep(wide + "AX", {static_cast<std::uint8_t>(row + 6)}, none, [=](K0rState& s) { s.rp(0, v); });
        l.keep(wide + "BC", {static_cast<std::uint8_t>(row + 7)}, none, [=](K0rState& s) { s.rp(1, v); });
    }
    // ---- 16 bits
    const Form word_loads[] = {{"AD", "saddrp"},      {"AE", "sfrp"},     {"AF", "!addr16"},     {"A9", "[DE]"},
                               {"AA", "[DE + byte]"}, {"AB", "[HL]"},     {"AC", "[HL + byte]"}, {"59", "word[B]"},
                               {"69", "word[C]"},     {"79", "word[BC]"}, {"A8", "[SP + byte]"}};
    for (const Form& f : word_loads) {
        const unsigned t = place(f.mode);
        Mode m = mode(f.mode, t);
        l.keep(
            "MOVW AX, " + m.text, hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.word(0xF0000 + t, 0xA55B);
            },
            [](K0rState& s) { s.rp(0, 0xA55B); });
        if (!from_flash(f.mode))
            continue;
        m = mode(f.mode, kFlashAt);
        l.keep(
            "MOVW AX, " + m.text, hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.word(kFlashAt, 0xB55A);
            },
            [](K0rState& s) { s.rp(0, 0xB55A); }, 4);
    }
    const Form word_stores[] = {{"BD", "saddrp"},      {"BE", "sfrp"},     {"BF", "!addr16"},     {"B9", "[DE]"},
                                {"BA", "[DE + byte]"}, {"BB", "[HL]"},     {"BC", "[HL + byte]"}, {"58", "word[B]"},
                                {"68", "word[C]"},     {"78", "word[BC]"}, {"B8", "[SP + byte]"}};
    for (const Form& f : word_stores) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep(
            "MOVW " + m.text + ", AX", hex(f.code) + m.operands,
            [=](K0rState& s) {
                m.setup(s);
                s.rp(0, 0xA55B);
            },
            [=](K0rState& s) { s.word(0xF0000 + t, 0xA55B); });
    }
    l.keep("MOVW saddrp, #word", hex("C9465BA5"), none, [](K0rState& s) { s.word(0xFFE46, 0xA55B); });
    l.keep("MOVW sfrp, #word", hex("CB465BA5"), none, [](K0rState& s) { s.word(0xFFF46, 0xA55B); });
    for (unsigned n = 0; n < 4; ++n) {
        const std::string rp = kRp[n];
        const auto op = [=](unsigned base) { return static_cast<std::uint8_t>(base + 2 * n); };
        l.keep("MOVW " + rp + ", #word", {op(0x30), 0x5B, 0xA5}, none, [=](K0rState& s) { s.rp(n, 0xA55B); });
        l.keep(
            "PUSH " + rp, {op(0xC1)}, [=](K0rState& s) { s.rp(n, 0xA55B); },
            [](K0rState& s) {
                s.sp = 0xFDFE;
                s.word(0xFFDFE, 0xA55B);
            });
        l.keep(
            "POP " + rp, {op(0xC0)}, [](K0rState& s) { s.word(0xFFE00, 0xA55B); },
            [=](K0rState& s) {
                s.sp = 0xFE02;
                s.rp(n, 0xA55B);
            });
        if (!n)
            continue;
        l.keep(
            "MOVW AX, " + rp, {op(0x11)}, [=](K0rState& s) { s.rp(n, 0xA55B); }, [](K0rState& s) { s.rp(0, 0xA55B); });
        l.keep(
            "MOVW " + rp + ", AX", {op(0x10)}, [](K0rState& s) { s.rp(0, 0xA55B); },
            [=](K0rState& s) { s.rp(n, 0xA55B); });
        l.keep(
            "XCHW AX, " + rp, {op(0x31)},
            [=](K0rState& s) {
                s.rp(0, 0xA55B);
                s.rp(n, 0x1234);
            },
            [=](K0rState& s) {
                s.rp(0, 0x1234);
                s.rp(n, 0xA55B);
            });
        const auto row = [=](unsigned low) { return static_cast<std::uint8_t>(0xC0 + 16 * n + low); };
        l.keep(
            "MOVW " + rp + ", saddrp", {row(10), 0x46}, [](K0rState& s) { s.word(0xFFE46, 0xA55B); },
            [=](K0rState& s) { s.rp(n, 0xA55B); });
        l.keep(
            "MOVW " + rp + ", !addr16", {row(11), 0x46, 0xFE}, [](K0rState& s) { s.word(0xFFE46, 0xA55B); },
            [=](K0rState& s) { s.rp(n, 0xA55B); });
        l.keep(
            "MOVW " + rp + ", !addr16", {row(11), 0x56, 0x34}, [](K0rState& s) { s.word(0x03456, 0xB55A); },
            [=](K0rState& s) { s.rp(n, 0xB55A); }, 4);
    }
    // ---- one by one
    l.add("MOV sfr, #byte", hex("CEFA81"), none, [](K0rState& s) { s.psw = 0x81; }, 3);
    l.add("MOV sfr, A", hex("9EFA"), [](K0rState& s) { s.a = 0x40; }, [](K0rState& s) { s.psw = 0x40; }, 3);
    l.add("MOV A, sfr", hex("8EFA"), [](K0rState& s) { s.psw = 0xC7; }, [](K0rState& s) { s.a = 0xC7; });
    // PSW changes the bank, and what it was goes into A of the old one.
    l.add(
        "XCH A, sfr", hex("61ABFA"), [](K0rState& s) { s.a = 0x2E; },
        [](K0rState& s) {
            s.a = 0x06;
            s.psw = 0x2E;
        },
        4);
    l.keep("MOVW sfrp, #word", hex("CBF801FE"), [](K0rState& s) { s.sp = 0xFD00; }, [](K0rState& s) { s.sp = 0xFE00; });
    l.keep("MOVW sfrp, AX", hex("BEF8"), [](K0rState& s) { s.rp(0, 0xFD47); }, [](K0rState& s) { s.sp = 0xFD46; });
    l.keep("MOVW AX, sfrp", hex("AEF8"), [](K0rState& s) { s.sp = 0xFD46; }, [](K0rState& s) { s.rp(0, 0xFD46); });
    l.keep("MOVW HL, !addr16", hex("FBF8FF"), [](K0rState& s) { s.sp = 0xFD46; }, [](K0rState& s) { s.rp(3, 0xFD46); });
    l.keep("MOV sfr, A", hex("9EF8"), [](K0rState& s) { s.a = 0x33; }, [](K0rState& s) { s.sp = 0xFE32; });
    l.keep("MOV sfr, A", hex("9EF9"), [](K0rState& s) { s.a = 0xFD; }, [](K0rState& s) { s.sp = 0xFD00; });
    l.keep("MOV sfr, A", hex("9EFD"), [](K0rState& s) { s.a = 0xF3; }, [](K0rState& s) { s.es = 0x03; });
    l.keep("MOV A, sfr", hex("8EFD"), none, [](K0rState& s) { s.a = 0x0F; });
    l.keep("MOV sfr, A", hex("9EFC"), [](K0rState& s) { s.a = 0xF2; }, [](K0rState& s) { s.cs = 0x02; });
    l.keep("MOV A, sfr", hex("8EFC"), [](K0rState& s) { s.cs = 0x02; }, [](K0rState& s) { s.a = 0x02; });
    l.keep("MOV ES, #byte", hex("41F5"), none, [](K0rState& s) { s.es = 0x05; });
    l.keep(
        "MOV ES, saddr", hex("61B820"), [](K0rState& s) { s.mem[0xFFE20] = 0x4C; }, [](K0rState& s) { s.es = 0x0C; });
    l.add(
        "MOVS [HL + byte], X", hex("61CE02"),
        [](K0rState& s) {
            s.rp(3, 0xFE40);
            s.x = 0;
            s.a = 5;
        },
        [](K0rState& s) {
            s.mem[0xFFE42] = 0;
            s.psw = 0x47;
        });
    l.add(
        "MOVS [HL + byte], X", hex("61CE02"),
        [](K0rState& s) {
            s.rp(3, 0xFE40);
            s.x = 0x55;
            s.a = 0;
        },
        [](K0rState& s) {
            s.mem[0xFFE42] = 0x55;
            s.psw = 0x07;
        });
    l.add(
        "MOVS [HL + byte], X", hex("61CE02"),
        [](K0rState& s) {
            s.rp(3, 0xFE40);
            s.x = 0x55;
            s.a = 1;
            s.psw = 0x57;
        },
        [](K0rState& s) {
            s.mem[0xFFE42] = 0x55;
            s.psw = 0x16;
        });  // AC stays
    l.add(
        "PUSH PSW", hex("61DD"), [](K0rState& s) { s.psw = 0xC7; },
        [](K0rState& s) {
            s.sp = 0xFDFE;
            s.word(0xFFDFE, 0xC700);
        });
    l.add(
        "POP PSW", hex("61CD"), [](K0rState& s) { s.word(0xFFE00, 0x28FF); },
        [](K0rState& s) {
            s.sp = 0xFE02;
            s.psw = 0x28;
        },
        3);
    l.keep("ADDW SP, #byte", hex("1084"), none, [](K0rState& s) { s.sp = 0xFE84; });
    l.keep("ADDW SP, #byte", hex("1005"), none, [](K0rState& s) { s.sp = 0xFE04; });
    l.keep("SUBW SP, #byte", hex("2084"), none, [](K0rState& s) { s.sp = 0xFD7C; });
    l.keep("SEL RB0", hex("61CF"), none, none);
    l.keep("SEL RB1", hex("61DF"), none, [](K0rState& s) { s.psw |= 0x08; });
    l.keep("SEL RB2", hex("61EF"), none, [](K0rState& s) { s.psw |= 0x20; });
    l.keep("SEL RB3", hex("61FF"), none, [](K0rState& s) { s.psw |= 0x28; });
    l.keep("NOP", hex("00"), none, none);
    return l.cases;
}

namespace {

struct Byte {  // a first operand, a second, CY before; the result, and Z, AC, CY
    unsigned a, b;
    bool cy;
    unsigned result;
    bool z, ac, cy_after;
};

struct AluOp {
    const char* name;
    std::vector<Byte> values;
    Byte same;  // for the form with A twice
    bool stores = true;
    bool logic = false;  // AC and CY stay
};

// In the order of bits 4 to 6 of the opcode.
const AluOp kAluOps[] = {
    {"ADD",
     {{0x0F, 0x01, true, 0x10, false, true, false},
      {0xFF, 0x01, false, 0x00, true, true, true},
      {0x80, 0x80, false, 0x00, true, false, true}},
     {0x81, 0x81, false, 0x02, false, false, true}},
    {"ADDC",
     {{0xFF, 0x00, true, 0x00, true, true, true},
      {0x0F, 0xF0, false, 0xFF, false, false, false},
      {0x0F, 0xF0, true, 0x00, true, true, true},
      {0x7F, 0x20, true, 0xA0, false, true, false}},
     {0x80, 0x80, true, 0x01, false, false, true}},
    {"SUB",
     {{0x10, 0x01, true, 0x0F, false, true, false},
      {0x00, 0x01, false, 0xFF, false, true, true},
      {0x40, 0x50, false, 0xF0, false, false, true}},
     {0x5A, 0x5A, true, 0x00, true, false, false}},
    {"SUBC",
     {{0x00, 0xFF, true, 0x00, true, true, true},
      {0x05, 0x05, true, 0xFF, false, true, true},
      {0x05, 0x04, false, 0x01, false, false, false}},
     {0x5A, 0x5A, true, 0xFF, false, true, true}},
    {"CMP",
     {{0x42, 0x42, true, 0x42, true, false, false},
      {0x10, 0x01, true, 0x10, false, true, false},
      {0x40, 0x50, false, 0x40, false, false, true}},
     {0x5A, 0x5A, true, 0x5A, true, false, false},
     false},
    {"AND",
     {{0xF0, 0x0F, false, 0x00, true, false, false},
      {0xF0, 0xF0, false, 0xF0, false, false, false},
      {0x3C, 0x5A, false, 0x18, false, false, false}},
     {0x5A, 0x5A, false, 0x5A, false, false, false},
     true,
     true},
    {"OR",
     {{0xF0, 0x0F, false, 0xFF, false, false, false},
      {0x00, 0x00, false, 0x00, true, false, false},
      {0x3C, 0x5A, false, 0x7E, false, false, false}},
     {0x5A, 0x5A, false, 0x5A, false, false, false},
     true,
     true},
    {"XOR",
     {{0xF0, 0x0F, false, 0xFF, false, false, false},
      {0xF0, 0xF0, false, 0x00, true, false, false},
      {0x3C, 0x5A, false, 0x66, false, false, false}},
     {0x5A, 0x5A, false, 0x00, true, false, false},
     true,
     true},
};

void z(K0rState& s, bool on) { s.psw = static_cast<std::uint8_t>((s.psw & ~0x40) | (on ? 0x40 : 0)); }

// One form of an ALU operation, over all its values. `first` and `second` put the
// operands in place, and `first` is also where the result goes.
void alu(List& l, const AluOp& op, const std::string& text, const Bytes& code,
         const std::function<void(K0rState&, unsigned)>& first, const std::function<void(K0rState&, unsigned)>& second,
         unsigned clocks = 1, bool immediate = false) {
    for (const Byte& v : op.values) {
        const Bytes all = immediate ? code + Bytes{static_cast<std::uint8_t>(v.b)} : code;
        const Change before = [=](K0rState& s) {
            first(s, v.a);
            if (!immediate)
                second(s, v.b);
            if (!op.logic) {
                s.flags(!v.z, !v.ac, v.cy);  // each flag has to change, CY as given
            } else {
                z(s, !v.z);
            }
        };
        const Change after = [=](K0rState& s) {
            if (op.stores)
                first(s, v.result);
            op.logic ? z(s, v.z) : s.flags(v.z, v.ac, v.cy_after);
        };
        l.cases.push_back({op.name + text, all, before, after, clocks, op.logic});
    }
}

}  // namespace

std::vector<K0rCase> arithmetic_cases() {
    List l;
    const auto reg = [](unsigned n) { return [n](K0rState& s, unsigned v) { s.r[n] = static_cast<std::uint8_t>(v); }; };
    const auto memory = [](unsigned at) {
        return [at](K0rState& s, unsigned v) { s.mem[at] = static_cast<std::uint8_t>(v); };
    };
    // ---- 8 bits
    for (unsigned n = 0; n < 8; ++n) {
        const AluOp& op = kAluOps[n];
        const auto one = [=](unsigned base) { return Bytes{static_cast<std::uint8_t>(base + 16 * n)}; };
        const auto two = [=](unsigned base) { return Bytes{0x61, static_cast<std::uint8_t>(base + 16 * n)}; };
        alu(l, op, " A, #byte", one(0x0C), reg(1), {}, 1, true);
        alu(l, op, " saddr, #byte", one(0x0A) + Bytes{0x46}, memory(0xFFE46), {}, op.stores ? 2 : 1, true);
        const struct {
            Bytes code;
            const char* mode;
        } forms[] = {{one(0x0B), "saddr"},   {one(0x0D), "[HL]"},     {one(0x0E), "[HL + byte]"},
                     {one(0x0F), "!addr16"}, {two(0x80), "[HL + B]"}, {two(0x82), "[HL + C]"}};
        for (const auto& f : forms) {
            for (const bool flash : {false, true}) {
                if (flash && !from_flash(f.mode))
                    continue;
                const Mode m = mode(f.mode, flash ? kFlashAt : kRamAt);
                alu(
                    l, op, " A, " + m.text, f.code + m.operands, reg(1),
                    [=](K0rState& s, unsigned v) {
                        m.setup(s);
                        s.mem[flash ? kFlashAt : 0xF0000 + kRamAt] = static_cast<std::uint8_t>(v);
                    },
                    flash ? 4 : 1);
            }
        }
        for (unsigned r = 0; r < 8; ++r) {
            const auto low = static_cast<std::uint8_t>(16 * n + r);
            if (r == 1) {
                AluOp twice = op;
                twice.values = {op.same};
                alu(l, twice, " A, A", {0x61, low}, reg(1), reg(1));
                continue;
            }
            alu(l, op, std::string(" ") + kR[r] + ", A", {0x61, low}, reg(r), reg(1));
            alu(l, op, std::string(" A, ") + kR[r], {0x61, static_cast<std::uint8_t>(low + 8)}, reg(1), reg(r));
        }
    }
    alu(l, kAluOps[4], " !addr16, #byte", hex("4046FE"), memory(0xFFE46), {}, 1, true);
    alu(l, kAluOps[4], " !addr16, #byte", hex("405634"), memory(0x03456), {}, 4, true);
    for (const unsigned v : {0x00u, 0x80u}) {
        const auto put = [=](unsigned at) {
            return [=](K0rState& s) {
                s.mem[at] = static_cast<std::uint8_t>(v);
                s.flags(v != 0, true, true);
            };
        };
        const Change after = [=](K0rState& s) { s.flags(v == 0, false, false); };
        for (unsigned n = 0; n < 4; ++n) {
            l.add(
                std::string("CMP0 ") + kR[n], {static_cast<std::uint8_t>(0xD0 + n)},
                [=](K0rState& s) {
                    s.r[n] = static_cast<std::uint8_t>(v);
                    s.flags(v != 0, true, true);
                },
                after);
        }
        l.add("CMP0 saddr", hex("D446"), put(0xFFE46), after);
        l.add("CMP0 !addr16", hex("D546FE"), put(0xFFE46), after);
        l.add("CMP0 !addr16", hex("D55634"), put(0x03456), after, 4);
    }
    const struct {
        unsigned x, memory, a;
        bool z, ac, cy;
    } strings[] = {{0x42, 0x42, 1, true, false, false}, {0x42, 0x42, 0, true, false, true},
                   {0x00, 0x00, 1, true, false, true},  {0x42, 0x41, 1, false, false, true},
                   {0x41, 0x42, 1, false, true, true},  {0x42, 0x00, 1, false, false, true}};
    for (const auto& v : strings) {
        for (const bool flash : {false, true}) {
            l.add(
                "CMPS X, [HL + byte]", hex("61DE86"),
                [=](K0rState& s) {
                    s.rp(3, (flash ? kFlashAt : kRamAt) - 0x86);
                    s.x = static_cast<std::uint8_t>(v.x);
                    s.a = static_cast<std::uint8_t>(v.a);
                    s.mem[flash ? kFlashAt : 0xF0000 + kRamAt] = static_cast<std::uint8_t>(v.memory);
                    s.flags(!v.z, !v.ac, !v.cy);
                },
                [=](K0rState& s) { s.flags(v.z, v.ac, v.cy); }, flash ? 4 : 1);
        }
    }
    // ---- 16 bits
    struct Word {
        unsigned a, b, result;
        bool z, cy;
    };
    const struct {
        const char* name;
        Word values[3];
        Word same;
    } wide[] = {{"ADDW",
                 {{0xFFFF, 0x0001, 0x0000, true, true},
                  {0x12F4, 0x1111, 0x2405, false, false},
                  {0x8001, 0x8001, 0x0002, false, true}},
                 {0x8000, 0x8000, 0x0000, true, true}},
                {"SUBW",
                 {{0x0100, 0x0001, 0x00FF, false, false},
                  {0x0000, 0x0001, 0xFFFF, false, true},
                  {0x5AA5, 0x5AA5, 0x0000, true, false}},
                 {}},
                {"CMPW",
                 {{0x0000, 0x0001, 0x0000, false, true},
                  {0x4242, 0x4242, 0x4242, true, false},
                  {0x0100, 0x0001, 0x0100, false, false}},
                 {}}};
    for (unsigned n = 0; n < 3; ++n) {
        const auto& op = wide[n];
        const auto one = [=](unsigned base) { return Bytes{static_cast<std::uint8_t>(base + 32 * n)}; };
        const auto add = [&](const std::string& operand, const Bytes& code, const Word& v, const Change& second,
                             unsigned clocks = 1) {
            l.add(
                op.name + std::string(" AX, ") + operand, code,
                [=](K0rState& s) {
                    second(s);
                    s.rp(0, v.a);
                    s.flags(!v.z, true, !v.cy);
                },  // AC ends clear
                [=](K0rState& s) {
                    s.rp(0, v.result);
                    s.flags(v.z, false, v.cy);
                },
                clocks);
        };
        if (n == 0)
            add("AX", hex("01"), op.same, none);
        for (const Word& v : op.values) {
            add("#word", one(0x04) + lo_hi(v.b), v, none);
            for (unsigned p = 1; p < 4; ++p)
                add(kRp[p], one(0x01 + 2 * p), v, [=](K0rState& s) { s.rp(p, v.b); });
            const struct {
                Bytes code;
                const char* mode;
            } forms[] = {{one(0x06), "saddrp"}, {one(0x02), "!addr16"}, {Bytes{0x61} + one(0x09), "[HL + byte]"}};
            for (const auto& f : forms) {
                for (const bool flash : {false, true}) {
                    if (flash && !from_flash(f.mode))
                        continue;
                    const Mode m = mode(f.mode, flash ? kFlashAt : kRamAt);
                    add(
                        m.text, f.code + m.operands, v,
                        [=](K0rState& s) {
                            m.setup(s);
                            s.word(flash ? kFlashAt : 0xF0000 + kRamAt, v.b);
                        },
                        flash ? 4 : 1);
                }
            }
        }
    }
    l.keep(
        "MULU X", hex("D6"),
        [](K0rState& s) {
            s.a = 0xFF;
            s.x = 0xFF;
        },
        [](K0rState& s) { s.rp(0, 0xFE01); });
    l.keep(
        "MULU X", hex("D6"),
        [](K0rState& s) {
            s.a = 0x12;
            s.x = 0x34;
        },
        [](K0rState& s) { s.rp(0, 0x03A8); });
    // ---- by one
    struct ByOne {
        unsigned from, to;
        bool z, ac;
    };
    constexpr ByOne up[] = {{0xFF, 0x00, true, true}, {0x0F, 0x10, false, true}, {0x41, 0x42, false, false}};
    constexpr ByOne down[] = {{0x00, 0xFF, false, true}, {0x10, 0x0F, false, true}, {0x01, 0x00, true, false}};
    const unsigned word_up[][2] = {{0xFFFF, 0x0000}, {0x12FF, 0x1300}};
    const unsigned word_down[][2] = {{0x0000, 0xFFFF}, {0x1300, 0x12FF}};
    for (const bool dec : {false, true}) {
        const std::string name = dec ? "DEC" : "INC";
        const std::uint8_t row = dec ? 0x10 : 0;
        for (const auto& v : dec ? down : up) {
            const auto add = [&](const std::string& operand, const Bytes& code,
                                 const std::function<void(K0rState&, unsigned)>& put, unsigned clocks) {
                l.keep((name + " ").append(operand), code, [=](K0rState& s) { put(s, v.from); },  // CY stays
                       [=](K0rState& s) {
                           put(s, v.to);
                           s.flags(v.z, v.ac, s.psw & 1);
                       },
                       clocks);
            };
            for (unsigned r = 0; r < 8; ++r)
                add(kR[r], {static_cast<std::uint8_t>(0x80 + row + r)}, reg(r), 1);
            add("saddr", {static_cast<std::uint8_t>(0xA4 + row), 0x46}, memory(0xFFE46), 2);
            add("!addr16", {static_cast<std::uint8_t>(0xA0 + row), 0x46, 0xFE}, memory(0xFFE46), 2);
            add(
                "[HL + byte]", {0x61, static_cast<std::uint8_t>(0x59 + row), 0x86},
                [=](K0rState& s, unsigned value) {
                    s.rp(3, kRamAt - 0x86);
                    s.mem[0xFFE46] = static_cast<std::uint8_t>(value);
                },
                2);
        }
        for (const auto& v : dec ? word_down : word_up) {
            const unsigned from = v[0];
            const unsigned to = v[1];
            for (unsigned p = 0; p < 4; ++p) {
                l.keep(
                    name + "W " + kRp[p], {static_cast<std::uint8_t>(0xA1 + row + 2 * p)},
                    [=](K0rState& s) { s.rp(p, from); }, [=](K0rState& s) { s.rp(p, to); });
            }
            l.keep(
                name + "W saddrp", {static_cast<std::uint8_t>(0xA6 + row), 0x46},
                [=](K0rState& s) { s.word(0xFFE46, from); }, [=](K0rState& s) { s.word(0xFFE46, to); }, 2);
            l.keep(
                name + "W !addr16", {static_cast<std::uint8_t>(0xA2 + row), 0x46, 0xFE},
                [=](K0rState& s) { s.word(0xFFE46, from); }, [=](K0rState& s) { s.word(0xFFE46, to); }, 2);
            l.keep(
                name + "W [HL + byte]", {0x61, static_cast<std::uint8_t>(0x79 + row), 0x86},
                [=](K0rState& s) {
                    s.rp(3, kRamAt - 0x86);
                    s.word(0xFFE46, from);
                },
                [=](K0rState& s) { s.word(0xFFE46, to); }, 2);
        }
    }
    // ---- shifts and rotates: only CY of the flags
    const auto shift = [&](const std::string& text, unsigned low, unsigned count, bool word, unsigned n, unsigned from,
                           unsigned to, bool cy) {
        l.keep(
            text + ", " + std::to_string(count), {0x31, static_cast<std::uint8_t>(16 * count + low)},
            [=](K0rState& s) { word ? s.rp(n, from) : void(s.r[n] = static_cast<std::uint8_t>(from)); },
            [=](K0rState& s) {
                word ? s.rp(n, to) : void(s.r[n] = static_cast<std::uint8_t>(to));
                s.cy(cy);
            });
    };
    shift("SHR A", 0xA, 3, false, 1, 0xF5, 0x1E, true);
    shift("SAR A", 0xB, 4, false, 1, 0x8C, 0xF8, true);
    shift("SHL A", 0x9, 7, false, 1, 0x03, 0x80, true);
    shift("SHRW AX", 0xE, 15, true, 0, 0xC000, 0x0001, true);
    shift("SARW AX", 0xF, 4, true, 0, 0xA28C, 0xFA28, true);
    shift("SHLW BC", 0xC, 15, true, 1, 0x0003, 0x8000, true);
    // Every count, by division and multiplication.
    for (unsigned count = 1, two = 2; count < 16; ++count, two *= 2) {
        if (count < 8) {
            shift("SHR A", 0xA, count, false, 1, 0xB2, 0xB2 / two, 0xB2 / (two / 2) % 2 == 1);
            shift("SAR A", 0xB, count, false, 1, 0xB2, 0xFF - 0x4D / two, 0xB2 / (two / 2) % 2 == 1);
            shift("SAR A", 0xB, count, false, 1, 0x4D, 0x4D / two, 0x4D / (two / 2) % 2 == 1);
            shift("SHL A", 0x9, count, false, 1, 0x4D, 0x4D * two % 0x100, 0x4D * two / 0x100 % 2 == 1);
            shift("SHL B", 0x8, count, false, 3, 0xB2, 0xB2 * two % 0x100, 0xB2 * two / 0x100 % 2 == 1);
            shift("SHL C", 0x7, count, false, 2, 0x4D, 0x4D * two % 0x100, 0x4D * two / 0x100 % 2 == 1);
        }
        shift("SHRW AX", 0xE, count, true, 0, 0xB24D, 0xB24D / two, 0xB24D / (two / 2) % 2 == 1);
        shift("SARW AX", 0xF, count, true, 0, 0xB24D, 0xFFFF - 0x4DB2 / two, 0xB24D / (two / 2) % 2 == 1);
        shift("SARW AX", 0xF, count, true, 0, 0x4DB2, 0x4DB2 / two, 0x4DB2 / (two / 2) % 2 == 1);
        shift("SHLW AX", 0xD, count, true, 0, 0xB24D, 0xB24D * two % 0x10000, 0xB24D * two / 0x10000 % 2 == 1);
        shift("SHLW BC", 0xC, count, true, 1, 0x4DB2, 0x4DB2 * two % 0x10000, 0x4DB2 * two / 0x10000 % 2 == 1);
    }
    const struct {
        const char* text;
        const char* code;
        unsigned from;
        bool cy;
        unsigned to;
        bool cy_after;
    } turns[] = {{"ROR A, 1", "61DB", 0x01, false, 0x80, true},  {"ROR A, 1", "61DB", 0x82, true, 0x41, false},
                 {"ROL A, 1", "61EB", 0x80, false, 0x01, true},  {"ROL A, 1", "61EB", 0x41, true, 0x82, false},
                 {"RORC A, 1", "61FB", 0x01, true, 0x80, true},  {"RORC A, 1", "61FB", 0x82, false, 0x41, false},
                 {"ROLC A, 1", "61DC", 0x80, false, 0x00, true}, {"ROLC A, 1", "61DC", 0x41, true, 0x83, false}};
    for (const auto& t : turns) {
        l.add(
            t.text, hex(t.code),
            [=](K0rState& s) {
                s.a = static_cast<std::uint8_t>(t.from);
                s.cy(t.cy);
            },
            [=](K0rState& s) {
                s.a = static_cast<std::uint8_t>(t.to);
                s.cy(t.cy_after);
            });
    }
    for (unsigned p = 0; p < 2; ++p) {
        const std::string text = std::string("ROLWC ") + kRp[p] + ", 1";
        const Bytes code = {0x61, static_cast<std::uint8_t>(0xEE + 16 * p)};
        l.add(
            text, code,
            [=](K0rState& s) {
                s.rp(p, 0x8000);
                s.cy(true);
            },
            [=](K0rState& s) {
                s.rp(p, 0x0001);
                s.cy(true);
            });
        l.add(
            text, code,
            [=](K0rState& s) {
                s.rp(p, 0x4080);
                s.cy(false);
            },
            [=](K0rState& s) {
                s.rp(p, 0x8100);
                s.cy(false);
            });
        l.add(
            text, code,
            [=](K0rState& s) {
                s.rp(p, 0x8080);
                s.cy(false);
            },
            [=](K0rState& s) {
                s.rp(p, 0x0100);
                s.cy(true);
            });
    }
    return l.cases;
}

namespace {

// Where the bit instructions find their byte, and what follows the opcode.
struct BitPlace {
    std::string text;
    Bytes operands;
    std::function<void(K0rState&, unsigned)> put;  // the byte, with what leads to it
};

std::vector<BitPlace> bit_places() {
    std::vector<BitPlace> places;
    for (const char* text : {"saddr", "sfr", "[HL]", "!addr16"}) {
        const unsigned t = place(text);
        const Mode m = mode(text, t);
        places.push_back({text, m.operands, [=](K0rState& s, unsigned v) {
                              m.setup(s);
                              s.mem[0xF0000 + t] = static_cast<std::uint8_t>(v);
                          }});
    }
    places.push_back({"A", {}, [](K0rState& s, unsigned v) { s.a = static_cast<std::uint8_t>(v); }});
    return places;
}

// 0x5A with one bit as given
unsigned with_bit(unsigned bit, bool on) { return (0x5Au & ~(1u << bit)) | (on ? 1u << bit : 0); }
// CY after MOV1, AND1, OR1 or XOR1 (the rows 4 to 7) of CY and a bit
bool cy_after(std::uint8_t row, bool cy, bool on) {
    switch (row) {
    case 4: return on;
    case 5: return cy && on;
    case 6: return cy || on;
    default: return cy != on;
    }
}

}  // namespace

std::vector<K0rCase> bit_cases() {
    List l;
    const std::vector<BitPlace> places = bit_places();  // saddr, sfr, [HL], !addr16, A
    const auto op = [](unsigned base, unsigned bit) { return static_cast<std::uint8_t>(base + 16 * bit); };
    for (unsigned bit = 0; bit < 8; ++bit) {
        const std::string dot = "." + std::to_string(bit);
        const struct {
            const char* name;
            std::uint8_t row;
        } reads[] = {{"MOV1", 4}, {"AND1", 5}, {"OR1", 6}, {"XOR1", 7}};
        const std::uint8_t column[] = {0x00, 0x08, 0x80, 0xFF, 0x88};
        for (const auto& [name, row] : reads) {
            for (unsigned p : {0u, 1u, 2u, 4u}) {
                for (unsigned v = 0; v < 4; ++v) {
                    const bool cy = v & 1;
                    const bool on = v & 2;
                    const bool result = cy_after(row, cy, on);
                    l.add(
                        std::string(name) + " CY, " + places[p].text + dot,
                        Bytes{0x71, op(column[p] + row, bit)} + places[p].operands,
                        [=](K0rState& s) {
                            places[p].put(s, with_bit(bit, on));
                            s.cy(cy);
                        },
                        [=](K0rState& s) { s.cy(result); });
                }
            }
        }
        for (const auto& [name, row] : reads) {
            for (const bool on : {false, true}) {
                l.add(
                    std::string(name) + " CY, [HL]" + dot, {0x71, op(0x80 + row, bit)},
                    [=](K0rState& s) {
                        s.rp(3, kFlashAt);
                        s.mem[kFlashAt] = static_cast<std::uint8_t>(with_bit(bit, on));
                        s.cy(row != 6);
                    },
                    [=](K0rState& s) { s.cy(row == 7 ? !on : on); }, 4);
            }
        }
        const std::uint8_t store[] = {0x01, 0x09, 0x81, 0xFF, 0x89};
        const std::uint8_t set[] = {0x02, 0x0A, 0x82, 0x00, 0x8A};
        const std::uint8_t clear[] = {0x03, 0x0B, 0x83, 0x08, 0x8B};
        for (unsigned p = 0; p < 5; ++p) {
            const unsigned clocks = p == 4 ? 1 : 2;
            for (const bool on : {false, true}) {
                if (p != 3) {
                    l.add(
                        "MOV1 " + places[p].text + dot + ", CY", Bytes{0x71, op(store[p], bit)} + places[p].operands,
                        [=](K0rState& s) {
                            places[p].put(s, with_bit(bit, !on));
                            s.cy(on);
                        },
                        [=](K0rState& s) { places[p].put(s, with_bit(bit, on)); }, clocks);
                }
                l.keep((on ? "SET1 " : "CLR1 ") + places[p].text + dot,
                       Bytes{0x71, op(on ? set[p] : clear[p], bit)} + places[p].operands,
                       [=](K0rState& s) { places[p].put(s, with_bit(bit, !on)); },
                       [=](K0rState& s) { places[p].put(s, with_bit(bit, on)); }, clocks);
            }
        }
    }
    for (const bool cy : {false, true}) {
        const Change before = [=](K0rState& s) { s.cy(cy); };
        l.add("SET1 CY", hex("7180"), before, [](K0rState& s) { s.cy(true); });
        l.add("CLR1 CY", hex("7188"), before, [](K0rState& s) { s.cy(false); });
        l.add("NOT1 CY", hex("71C0"), before, [=](K0rState& s) { s.cy(!cy); });
    }
    l.add("SET1 sfr.7", hex("717AFA"), none, [](K0rState& s) { s.psw = 0x86; }, 4);                               // EI
    l.add("CLR1 sfr.7", hex("717BFA"), [](K0rState& s) { s.psw = 0xD7; }, [](K0rState& s) { s.psw = 0x57; }, 4);  // DI
    l.add("MOV1 sfr.0, CY", hex("7109FA"), [](K0rState& s) { s.psw = 0x47; }, none, 4);
    l.add("MOV1 sfr.6, CY", hex("7169FA"), [](K0rState& s) { s.psw = 0x07; }, [](K0rState& s) { s.psw = 0x47; }, 4);
    l.add("MOV1 CY, sfr.6", hex("716CFA"), [](K0rState& s) { s.psw = 0x46; }, [](K0rState& s) { s.psw = 0x47; });
    return l.cases;
}

std::vector<K0rCase> flow_cases() {
    List l;
    const auto to = [](std::uint32_t pc) { return Change([=](K0rState& s) { s.pc = pc; }); };
    const auto z_cy = [](unsigned v) { return Change([=](K0rState& s) { s.flags(v & 2, false, v & 1); }); };
    // ---- on Z and CY: branches, and the skips, which find a NOP behind them
    const struct {
        const char *name, *branch, *skip_name, *skip;
        bool when[4];
    } conditions[] = {// Z, CY = 00, 01, 10, 11
                      {"BC", "DC", "SKC", "61C8", {false, true, false, true}},
                      {"BNC", "DE", "SKNC", "61D8", {true, false, true, false}},
                      {"BZ", "DD", "SKZ", "61E8", {false, false, true, true}},
                      {"BNZ", "DF", "SKNZ", "61F8", {true, true, false, false}},
                      {"BH", "61C3", "SKH", "61E3", {true, false, false, false}},
                      {"BNH", "61D3", "SKNH", "61F3", {false, true, true, true}}};
    for (const auto& c : conditions) {
        for (unsigned v = 0; v < 4; ++v) {
            const Bytes code = hex(c.branch);
            const std::uint32_t end = 0x02001 + static_cast<std::uint32_t>(code.size());
            const std::string text = std::string(c.name) + " $addr20";
            l.add(text, code + Bytes{0x10}, z_cy(v), c.when[v] ? to(end + 0x10) : none, c.when[v] ? 4 : 2);
            l.add(text, code + Bytes{0xFE}, z_cy(v), c.when[v] ? to(end - 2) : none, c.when[v] ? 4 : 2);
            l.add(c.skip_name, hex(c.skip), z_cy(v), c.when[v] ? to(0x02003) : none, c.when[v] ? 2 : 1);
        }
    }
    // ---- always
    l.keep("BR $addr20", hex("EF80"), none, to(0x01F82), 3);
    l.keep("BR $addr20", hex("EF7F"), none, to(0x02081), 3);
    l.keep("BR $!addr20", hex("EE0080"), none, to(0xFA003), 3);  // wraps in 20 bits
    l.keep("BR $!addr20", hex("EEFF7F"), none, to(0x0A002), 3);
    l.keep("BR !addr16", hex("ED3412"), none, to(0x01234), 3);
    l.keep("BR !!addr20", hex("EC563402"), none, to(0x23456), 3);
    l.keep(
        "BR AX", hex("61CB"),
        [](K0rState& s) {
            s.cs = 2;
            s.rp(0, 0x3456);
        },
        to(0x23456), 3);
    const auto call = [](std::uint8_t back, std::uint32_t pc) {
        return Change([=](K0rState& s) {
            s.sp = 0xFDFC;
            s.word(0xFFDFC, 0x2000u + back);
            s.word(0xFFDFE, 0);
            s.pc = pc;
        });
    };
    l.keep("CALL !addr16", hex("FD3412"), none, call(3, 0x01234), 3);
    l.keep("CALL !!addr20", hex("FC563402"), none, call(4, 0x23456), 3);
    l.keep("CALL $!addr20", hex("FE0010"), none, call(3, 0x03003), 3);
    l.keep("CALL $!addr20", hex("FEFDFF"), none, call(3, 0x02000), 3);
    for (unsigned n = 0; n < 4; ++n) {
        l.keep(
            std::string("CALL ") + kRp[n], {0x61, static_cast<std::uint8_t>(0xCA + 16 * n)},
            [=](K0rState& s) {
                s.cs = 2;
                s.rp(n, 0x3456);
            },
            call(2, 0x23456), 3);
    }
    for (unsigned at = 0x80; at < 0xC0; at += 2) {
        char text[24];
        std::snprintf(text, sizeof text, "CALLT [%04XH]", at);
        const auto code = static_cast<std::uint8_t>(0x84 + (at / 16 - 8) + at % 16 / 2 * 16);
        l.keep(text, {0x61, code}, [=](K0rState& s) { s.word(at, 0x1200 + at); }, call(2, 0x1200 + at), 5);
    }
    l.keep(
        "RET", hex("D7"),
        [](K0rState& s) {
            s.word(0xFFE00, 0x3456);
            s.word(0xFFE02, 0xFF02);
        },
        [](K0rState& s) {
            s.sp = 0xFE04;
            s.pc = 0x23456;
        },
        6);
    l.keep(
        "RET", hex("D7"),
        [](K0rState& s) {
            s.word(0xFFE00, 0x3456);
            s.word(0xFFE02, 0x00F1);
        },
        [](K0rState& s) {
            s.sp = 0xFE04;
            s.pc = 0x13456;
        },
        6);
    // ---- on a bit
    const std::vector<BitPlace> places = bit_places();
    for (unsigned bit = 0; bit < 8; ++bit) {
        for (unsigned p : {0u, 1u, 2u, 4u}) {
            for (const bool on : {false, true}) {
                const struct {
                    const char* name;
                    std::uint8_t row;
                    bool taken;
                } kinds[] = {{"BTCLR ", 0, on}, {"BT ", 2, on}, {"BF ", 4, !on}};
                for (const auto& [name, row, taken] : kinds) {
                    constexpr std::uint8_t kColumns[] = {0x00, 0x80, 0x81, 0xFF, 0x01};  // by p; there is no 3
                    const Bytes code = Bytes{0x31, static_cast<std::uint8_t>(row + kColumns[p] + 16 * bit)} +
                                       places[p].operands + Bytes{0x10};
                    const bool jumps = taken;
                    const bool clears = taken && row == 0;
                    l.keep(
                        std::string(name) + places[p].text + "." + std::to_string(bit) + ", $addr20", code,
                        [=](K0rState& s) { places[p].put(s, with_bit(bit, on)); },
                        [=, size = static_cast<std::uint32_t>(code.size())](K0rState& s) {
                            if (clears)
                                places[p].put(s, with_bit(bit, false));
                            if (jumps)
                                s.pc = 0x02010 + size;
                        },
                        jumps ? 5 : 3);
                }
            }
        }
    }
    for (const bool on : {false, true}) {
        const Change before = [=](K0rState& s) {
            s.rp(3, kFlashAt);
            s.mem[kFlashAt] = static_cast<std::uint8_t>(with_bit(5, on));
        };
        l.keep("BT [HL].5, $addr20", hex("31D310"), before, on ? to(0x02013) : none, on ? 7 : 6);
        l.keep("BF [HL].5, $addr20", hex("31D510"), before, on ? none : to(0x02013), on ? 6 : 7);
    }
    l.add(
        "BTCLR sfr.7, $addr20", hex("31F0FA10"), [](K0rState& s) { s.psw = 0x86; },
        [](K0rState& s) {
            s.psw = 0x06;
            s.pc = 0x02014;
        },
        5);
    l.add("BTCLR sfr.7, $addr20", hex("31F0FA10"), none, none, 3);
    return l.cases;
}

}  // namespace vitaemu
