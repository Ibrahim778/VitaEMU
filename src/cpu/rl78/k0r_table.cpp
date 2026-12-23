// The table built from k0r_insn.inc.
#include "cpu/rl78/k0r_table.h"

#include <array>
#include <deque>
#include <stdexcept>
#include <string>

namespace vitaemu {
namespace {

using Names = const char* const*;
constexpr Names kNone = nullptr;
constexpr const char* kR[] = {"X", "A", "C", "B", "E", "D", "L", "H"};
constexpr Names kRfromC = kR + 2;
constexpr Names kXACB = kR;
constexpr const char* kXBC[] = {"X", "B", "C"};
constexpr const char* kRp[] = {"AX", "BC", "DE", "HL"};
constexpr Names kRpFromBc = kRp + 1;
constexpr const char* kAlu[] = {"ADD", "ADDC", "SUB", "SUBC"};
constexpr const char* kAluLogic[] = {"AND", "OR", "XOR"};
constexpr const char* kBit[] = {"0", "1", "2", "3", "4", "5", "6", "7"};
constexpr const char* kCount[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
constexpr const char* kEven[] = {"0", "2", "4", "6", "8", "A", "C", "E"};

struct Family {
    K0rMap map;
    unsigned first, step, count;
    const char* text;
    Names names;
    K0rInsn insn;
};

}  // namespace

struct K0rOps {
    static const auto& families() {
#define K0R(map, first, step, count, text, names, length, clocks, flash_clocks, es, ...) \
    {K0rMap::map, first, step, count, text, names, {nullptr, length, clocks, flash_clocks, es, nullptr}},
        static const Family table[] = {
#include "cpu/rl78/k0r_insn.inc"
        };
#undef K0R
        return table;
    }
};

namespace {

struct Table {
    std::array<std::array<K0rInsn, 256>, 4> maps{};
    std::deque<std::string> texts;

    Table() {
        for (const Family& family : K0rOps::families())
            for (unsigned i = 0; i < family.count; ++i) {
                K0rInsn& insn = maps[static_cast<unsigned>(family.map)].at(family.first + i * family.step);
                std::string text = family.text;
                if (family.names)
                    text.replace(text.find('%'), 1, family.names[i]);
                if (insn.text)
                    throw std::logic_error("two 78K0R instructions with one opcode: " + text + ", " + insn.text);
                insn = family.insn;
                insn.text = texts.emplace_back(std::move(text)).c_str();
            }
    }
};

const Table kTable;

}  // namespace

const K0rInsn* k0r_decode(K0rMap map, std::uint8_t opcode) {
    const K0rInsn& insn = kTable.maps[static_cast<unsigned>(map)][opcode];
    return insn.text ? &insn : nullptr;
}

}  // namespace vitaemu
