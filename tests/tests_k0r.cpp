// The 78K0R interpreter: every instruction of the manual, with flags and clocks.
// Registered from tests.cpp through register_k0r_tests.
#include <cstdio>
#include <set>
#include <string>

#include "cpu/rl78/k0r_table.h"
#include "test_util.h"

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

}  // namespace

void register_k0r_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["k0r_table_counts"] = k0r_table_counts;
    tests["k0r_table_rows"] = k0r_table_rows;
}
