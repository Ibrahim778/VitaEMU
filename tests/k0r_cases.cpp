// The cases of every instruction. Opcodes are written out here a second time, from the
// manual's maps, and not taken from the table under test.
#include "k0r_case.h"

namespace {

using State = K0rState;
using Change = std::function<void(State&)>;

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
    const Change nothing = [](State&) {};
    const auto pair = [](unsigned n, unsigned v) { return Change([=](State& s) { s.rp(n, v); }); };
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
    if (text == "[HL + B]")
        return {text, {}, [=](State& s) { s.rp(3, t - 0x94); s.b = 0x94; }};
    if (text == "[HL + C]")
        return {text, {}, [=](State& s) { s.rp(3, t - 0xA6); s.c = 0xA6; }};
    if (text == "word[B]")
        return {text, lo_hi(t - 0x94), [](State& s) { s.b = 0x94; }};
    if (text == "word[C]")
        return {text, lo_hi(t - 0xA6), [](State& s) { s.c = 0xA6; }};
    if (text == "word[BC]")
        return {text, lo_hi(t - 0x0234), pair(1, 0x0234)};
    if (text == "[SP + byte]")
        return {text, {0x86}, [=](State& s) { s.sp = static_cast<std::uint16_t>(t - 0x86); }};
    throw TestFailure("no addressing mode " + text);
}

constexpr unsigned kRamAt = 0xFE46, kFlashAt = 0x3456;
unsigned place(const std::string& text) { return text.starts_with("sfr") ? 0xFF46 : kRamAt; }
bool from_flash(const std::string& text) {
    return !text.starts_with("s") && text != "[SP + byte]";
}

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

const Change none = [](State&) {};

}  // namespace

std::vector<K0rCase> transfer_cases() {
    List l;
    // ---- 8 bits
    const Form loads[] = {{"8D", "saddr"}, {"8E", "sfr"}, {"8F", "!addr16"}, {"89", "[DE]"}, {"8A", "[DE + byte]"},
                          {"8B", "[HL]"}, {"8C", "[HL + byte]"}, {"61C9", "[HL + B]"}, {"61E9", "[HL + C]"},
                          {"09", "word[B]"}, {"29", "word[C]"}, {"49", "word[BC]"}, {"88", "[SP + byte]"}};
    for (const Form& f : loads) {
        const unsigned t = place(f.mode);
        Mode m = mode(f.mode, t);
        l.keep("MOV A, " + m.text, hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.mem[0xF0000 + t] = 0x5A; },
               [](State& s) { s.a = 0x5A; });
        if (!from_flash(f.mode))
            continue;
        m = mode(f.mode, kFlashAt);
        l.keep("MOV A, " + m.text, hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.mem[kFlashAt] = 0xA5; },
               [](State& s) { s.a = 0xA5; }, 4);
    }
    const Form stores[] = {{"9D", "saddr"}, {"9E", "sfr"}, {"9F", "!addr16"}, {"99", "[DE]"}, {"9A", "[DE + byte]"},
                           {"9B", "[HL]"}, {"9C", "[HL + byte]"}, {"61D9", "[HL + B]"}, {"61F9", "[HL + C]"},
                           {"18", "word[B]"}, {"28", "word[C]"}, {"48", "word[BC]"}, {"98", "[SP + byte]"}};
    for (const Form& f : stores) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep("MOV " + m.text + ", A", hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.a = 0x5A; },
               [=](State& s) { s.mem[0xF0000 + t] = 0x5A; });
    }
    const Form store_byte[] = {{"CD", "saddr"}, {"CE", "sfr"}, {"CF", "!addr16"}, {"CA", "[DE + byte]"}, {"CC", "[HL + byte]"},
                               {"19", "word[B]"}, {"38", "word[C]"}, {"39", "word[BC]"}, {"C8", "[SP + byte]"}};
    for (const Form& f : store_byte) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep("MOV " + m.text + ", #byte", hex(f.code) + m.operands + Bytes{0xA5}, m.setup,
               [=](State& s) { s.mem[0xF0000 + t] = 0xA5; });
    }
    for (unsigned n = 0; n < 8; ++n) {
        const std::string r = kR[n];
        l.keep("MOV " + r + ", #byte", {static_cast<std::uint8_t>(0x50 + n), 0x5A}, none, [=](State& s) { s.r[n] = 0x5A; });
        if (n == 1)
            continue;
        l.keep("MOV A, " + r, {static_cast<std::uint8_t>(0x60 + n)}, [=](State& s) { s.r[n] = 0x5A; }, [](State& s) { s.a = 0x5A; });
        l.keep("MOV " + r + ", A", {static_cast<std::uint8_t>(0x70 + n)}, [](State& s) { s.a = 0xA5; }, [=](State& s) { s.r[n] = 0xA5; });
        l.keep("XCH A, " + r, n ? Bytes{0x61, static_cast<std::uint8_t>(0x88 + n)} : Bytes{0x08},
               [=](State& s) { s.a = 0xA5; s.r[n] = 0x5A; }, [=](State& s) { s.a = 0x5A; s.r[n] = 0xA5; });
    }
    const struct { std::uint8_t row; unsigned n; } xbc[] = {{0xD0, 0}, {0xE0, 3}, {0xF0, 2}};
    for (const auto& [row, n] : xbc) {
        const std::string r = kR[n];
        l.keep("MOV " + r + ", saddr", {static_cast<std::uint8_t>(row + 8), 0x46}, [](State& s) { s.mem[0xFFE46] = 0x5A; },
               [=](State& s) { s.r[n] = 0x5A; });
        l.keep("MOV " + r + ", !addr16", {static_cast<std::uint8_t>(row + 9), 0x46, 0xFE}, [](State& s) { s.mem[0xFFE46] = 0x5A; },
               [=](State& s) { s.r[n] = 0x5A; });
        l.keep("MOV " + r + ", !addr16", {static_cast<std::uint8_t>(row + 9), 0x56, 0x34}, [](State& s) { s.mem[0x03456] = 0xA5; },
               [=](State& s) { s.r[n] = 0xA5; }, 4);
    }
    const Form exchanges[] = {{"61A8", "saddr"}, {"61AB", "sfr"}, {"61AA", "!addr16"}, {"61AE", "[DE]"}, {"61AF", "[DE + byte]"},
                              {"61AC", "[HL]"}, {"61AD", "[HL + byte]"}, {"61B9", "[HL + B]"}, {"61A9", "[HL + C]"}};
    for (const Form& f : exchanges) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep("XCH A, " + m.text, hex(f.code) + m.operands,
               [=](State& s) { m.setup(s); s.a = 0x5A; s.mem[0xF0000 + t] = 0xA5; },
               [=](State& s) { s.a = 0xA5; s.mem[0xF0000 + t] = 0x5A; }, 2);
    }
    for (unsigned one = 0; one < 2; ++one) {
        const std::string name = one ? "ONEB " : "CLRB ", wide = one ? "ONEW " : "CLRW ";
        const std::uint8_t row = one ? 0xE0 : 0xF0, v = static_cast<std::uint8_t>(one);
        for (unsigned n = 0; n < 4; ++n)
            l.keep(name + kR[n], {static_cast<std::uint8_t>(row + n)}, none, [=](State& s) { s.r[n] = v; });
        l.keep(name + "saddr", {static_cast<std::uint8_t>(row + 4), 0x46}, none, [=](State& s) { s.mem[0xFFE46] = v; });
        l.keep(name + "!addr16", {static_cast<std::uint8_t>(row + 5), 0x46, 0xFE}, none, [=](State& s) { s.mem[0xFFE46] = v; });
        l.keep(wide + "AX", {static_cast<std::uint8_t>(row + 6)}, none, [=](State& s) { s.rp(0, v); });
        l.keep(wide + "BC", {static_cast<std::uint8_t>(row + 7)}, none, [=](State& s) { s.rp(1, v); });
    }
    // ---- 16 bits
    const Form word_loads[] = {{"AD", "saddrp"}, {"AE", "sfrp"}, {"AF", "!addr16"}, {"A9", "[DE]"}, {"AA", "[DE + byte]"},
                               {"AB", "[HL]"}, {"AC", "[HL + byte]"}, {"59", "word[B]"}, {"69", "word[C]"}, {"79", "word[BC]"},
                               {"A8", "[SP + byte]"}};
    for (const Form& f : word_loads) {
        const unsigned t = place(f.mode);
        Mode m = mode(f.mode, t);
        l.keep("MOVW AX, " + m.text, hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.word(0xF0000 + t, 0xA55B); },
               [](State& s) { s.rp(0, 0xA55B); });
        if (!from_flash(f.mode))
            continue;
        m = mode(f.mode, kFlashAt);
        l.keep("MOVW AX, " + m.text, hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.word(kFlashAt, 0xB55A); },
               [](State& s) { s.rp(0, 0xB55A); }, 4);
    }
    const Form word_stores[] = {{"BD", "saddrp"}, {"BE", "sfrp"}, {"BF", "!addr16"}, {"B9", "[DE]"}, {"BA", "[DE + byte]"},
                                {"BB", "[HL]"}, {"BC", "[HL + byte]"}, {"58", "word[B]"}, {"68", "word[C]"}, {"78", "word[BC]"},
                                {"B8", "[SP + byte]"}};
    for (const Form& f : word_stores) {
        const unsigned t = place(f.mode);
        const Mode m = mode(f.mode, t);
        l.keep("MOVW " + m.text + ", AX", hex(f.code) + m.operands, [=](State& s) { m.setup(s); s.rp(0, 0xA55B); },
               [=](State& s) { s.word(0xF0000 + t, 0xA55B); });
    }
    l.keep("MOVW saddrp, #word", hex("C9465BA5"), none, [](State& s) { s.word(0xFFE46, 0xA55B); });
    l.keep("MOVW sfrp, #word", hex("CB465BA5"), none, [](State& s) { s.word(0xFFF46, 0xA55B); });
    for (unsigned n = 0; n < 4; ++n) {
        const std::string rp = kRp[n];
        const auto op = [=](unsigned base) { return static_cast<std::uint8_t>(base + 2 * n); };
        l.keep("MOVW " + rp + ", #word", {op(0x30), 0x5B, 0xA5}, none, [=](State& s) { s.rp(n, 0xA55B); });
        l.keep("PUSH " + rp, {op(0xC1)}, [=](State& s) { s.rp(n, 0xA55B); }, [](State& s) { s.sp = 0xFDFE; s.word(0xFFDFE, 0xA55B); });
        l.keep("POP " + rp, {op(0xC0)}, [](State& s) { s.word(0xFFE00, 0xA55B); }, [=](State& s) { s.sp = 0xFE02; s.rp(n, 0xA55B); });
        if (!n)
            continue;
        l.keep("MOVW AX, " + rp, {op(0x11)}, [=](State& s) { s.rp(n, 0xA55B); }, [](State& s) { s.rp(0, 0xA55B); });
        l.keep("MOVW " + rp + ", AX", {op(0x10)}, [](State& s) { s.rp(0, 0xA55B); }, [=](State& s) { s.rp(n, 0xA55B); });
        l.keep("XCHW AX, " + rp, {op(0x31)}, [=](State& s) { s.rp(0, 0xA55B); s.rp(n, 0x1234); },
               [=](State& s) { s.rp(0, 0x1234); s.rp(n, 0xA55B); });
        const auto row = [=](unsigned low) { return static_cast<std::uint8_t>(0xC0 + 16 * n + low); };
        l.keep("MOVW " + rp + ", saddrp", {row(10), 0x46}, [](State& s) { s.word(0xFFE46, 0xA55B); }, [=](State& s) { s.rp(n, 0xA55B); });
        l.keep("MOVW " + rp + ", !addr16", {row(11), 0x46, 0xFE}, [](State& s) { s.word(0xFFE46, 0xA55B); },
               [=](State& s) { s.rp(n, 0xA55B); });
        l.keep("MOVW " + rp + ", !addr16", {row(11), 0x56, 0x34}, [](State& s) { s.word(0x03456, 0xB55A); },
               [=](State& s) { s.rp(n, 0xB55A); }, 4);
    }
    // ---- one by one
    l.add("MOV sfr, #byte", hex("CEFA81"), none, [](State& s) { s.psw = 0x81; }, 3);
    l.add("MOV sfr, A", hex("9EFA"), [](State& s) { s.a = 0x40; }, [](State& s) { s.psw = 0x40; }, 3);
    l.add("MOV A, sfr", hex("8EFA"), [](State& s) { s.psw = 0xC7; }, [](State& s) { s.a = 0xC7; });
    l.keep("MOVW sfrp, #word", hex("CBF801FE"), [](State& s) { s.sp = 0xFD00; }, [](State& s) { s.sp = 0xFE00; });
    l.keep("MOVW sfrp, AX", hex("BEF8"), [](State& s) { s.rp(0, 0xFD47); }, [](State& s) { s.sp = 0xFD46; });
    l.keep("MOVW AX, sfrp", hex("AEF8"), [](State& s) { s.sp = 0xFD46; }, [](State& s) { s.rp(0, 0xFD46); });
    l.keep("MOVW HL, !addr16", hex("FBF8FF"), [](State& s) { s.sp = 0xFD46; }, [](State& s) { s.rp(3, 0xFD46); });
    l.keep("MOV sfr, A", hex("9EF8"), [](State& s) { s.a = 0x33; }, [](State& s) { s.sp = 0xFE32; });
    l.keep("MOV sfr, A", hex("9EF9"), [](State& s) { s.a = 0xFD; }, [](State& s) { s.sp = 0xFD00; });
    l.keep("MOV sfr, A", hex("9EFD"), [](State& s) { s.a = 0xF3; }, [](State& s) { s.es = 0x03; });
    l.keep("MOV A, sfr", hex("8EFD"), none, [](State& s) { s.a = 0x0F; });
    l.keep("MOV sfr, A", hex("9EFC"), [](State& s) { s.a = 0xF2; }, [](State& s) { s.cs = 0x02; });
    l.keep("MOV A, sfr", hex("8EFC"), [](State& s) { s.cs = 0x02; }, [](State& s) { s.a = 0x02; });
    l.keep("MOV ES, #byte", hex("41F5"), none, [](State& s) { s.es = 0x05; });
    l.keep("MOV ES, saddr", hex("61B820"), [](State& s) { s.mem[0xFFE20] = 0x4C; }, [](State& s) { s.es = 0x0C; });
    l.add("MOVS [HL + byte], X", hex("61CE02"), [](State& s) { s.rp(3, 0xFE40); s.x = 0; s.a = 5; },
          [](State& s) { s.mem[0xFFE42] = 0; s.psw = 0x47; });
    l.add("MOVS [HL + byte], X", hex("61CE02"), [](State& s) { s.rp(3, 0xFE40); s.x = 0x55; s.a = 0; },
          [](State& s) { s.mem[0xFFE42] = 0x55; s.psw = 0x07; });
    l.add("MOVS [HL + byte], X", hex("61CE02"), [](State& s) { s.rp(3, 0xFE40); s.x = 0x55; s.a = 1; s.psw = 0x57; },
          [](State& s) { s.mem[0xFFE42] = 0x55; s.psw = 0x16; });  // AC stays
    l.add("PUSH PSW", hex("61DD"), [](State& s) { s.psw = 0xC7; }, [](State& s) { s.sp = 0xFDFE; s.word(0xFFDFE, 0xC700); });
    l.add("POP PSW", hex("61CD"), [](State& s) { s.word(0xFFE00, 0x28FF); }, [](State& s) { s.sp = 0xFE02; s.psw = 0x28; }, 3);
    l.keep("ADDW SP, #byte", hex("1084"), none, [](State& s) { s.sp = 0xFE84; });
    l.keep("ADDW SP, #byte", hex("1005"), none, [](State& s) { s.sp = 0xFE04; });
    l.keep("SUBW SP, #byte", hex("2084"), none, [](State& s) { s.sp = 0xFD7C; });
    l.keep("SEL RB0", hex("61CF"), none, none);
    l.keep("SEL RB1", hex("61DF"), none, [](State& s) { s.psw |= 0x08; });
    l.keep("SEL RB2", hex("61EF"), none, [](State& s) { s.psw |= 0x20; });
    l.keep("SEL RB3", hex("61FF"), none, [](State& s) { s.psw |= 0x28; });
    l.keep("NOP", hex("00"), none, none);
    return l.cases;
}
