// The codes are H.264's (ITU-T H.264, 7.3.5 and 9.1 to 9.2).
#include "hw/venezia/avc_slice.h"

#include "hw/venezia/avc_codes.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string_view>
#include <utility>

namespace vitaemu {
namespace {

constexpr unsigned kI16x16 = 1, kI16x16Coded = 13, kIPcm = 25;
constexpr unsigned kPTypes = 5, kP8x8 = 3, kP8x8First = 4, kBTypes = 23, kBDirect = 0, kB8x8 = 22;
constexpr std::uint8_t kZigzag[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
constexpr unsigned kPlaneAt[3] = {0, 4, 6};  // in the counts of an edge

// How many mb_type values of a slice of this type come before the intra ones.
unsigned inter_types(AvcSlice::Type type) {
    if (type == AvcSlice::kI)
        return 0;
    return type == AvcSlice::kP ? kPTypes : kBTypes;
}

// A prefix code: the values are its codes' places in the list.
struct Code {
    struct Entry {
        std::uint16_t bits;
        std::uint8_t length, value;
    };
    explicit Code(std::initializer_list<std::string_view> codes) {
        std::uint8_t value = 0;
        for (std::string_view c : codes) {
            Entry e{0, static_cast<std::uint8_t>(c.size()), value++};
            for (char bit : c)
                e.bits = static_cast<std::uint16_t>(e.bits << 1 | (bit == '1'));
            if (e.length)  // "": no such value
                entries.push_back(e);
        }
    }
    unsigned read(StreamBits& bits) const {
        const std::uint32_t next = bits.peek(16);
        for (const Entry& e : entries) {
            if (next >> (16 - e.length) == e.bits) {
                bits.skip(e.length);
                return e.value;
            }
        }
        throw BrokenStream{};
    }
    std::vector<Entry> entries;
};

// Table 9-5: for each number of coefficients, the codes with 0, 1, 2 and 3 ones at the end.
// clang-format off
const Code kCoefficients[3] = {
    Code{"1", "", "", "",
         "000101", "01", "", "",
         "00000111", "000100", "001", "",
         "000000111", "00000110", "0000101", "00011",
         "0000000111", "000000110", "00000101", "000011",
         "00000000111", "0000000110", "000000101", "0000100",
         "0000000001111", "00000000110", "0000000101", "00000100",
         "0000000001011", "0000000001110", "00000000101", "000000100",
         "0000000001000", "0000000001010", "0000000001101", "0000000100",
         "00000000001111", "00000000001110", "0000000001001", "00000000100",
         "00000000001011", "00000000001010", "00000000001101", "0000000001100",
         "000000000001111", "000000000001110", "00000000001001", "00000000001100",
         "000000000001011", "000000000001010", "000000000001101", "00000000001000",
         "0000000000001111", "000000000000001", "000000000001001", "000000000001100",
         "0000000000001011", "0000000000001110", "0000000000001101", "000000000001000",
         "0000000000000111", "0000000000001010", "0000000000001001", "0000000000001100",
         "0000000000000100", "0000000000000110", "0000000000000101", "0000000000001000"},
    Code{"11", "", "", "",
         "001011", "10", "", "",
         "000111", "00111", "011", "",
         "0000111", "001010", "001001", "0101",
         "00000111", "000110", "000101", "0100",
         "00000100", "0000110", "0000101", "00110",
         "000000111", "00000110", "00000101", "001000",
         "00000001111", "000000110", "000000101", "000100",
         "00000001011", "00000001110", "00000001101", "0000100",
         "000000001111", "00000001010", "00000001001", "000000100",
         "000000001011", "000000001110", "000000001101", "00000001100",
         "000000001000", "000000001010", "000000001001", "00000001000",
         "0000000001111", "0000000001110", "0000000001101", "000000001100",
         "0000000001011", "0000000001010", "0000000001001", "0000000001100",
         "0000000000111", "00000000001011", "0000000000110", "0000000001000",
         "00000000001001", "00000000001000", "00000000001010", "0000000000001",
         "00000000000111", "00000000000110", "00000000000101", "00000000000100"},
    Code{"1111", "", "", "",
         "001111", "1110", "", "",
         "001011", "01111", "1101", "",
         "001000", "01100", "01110", "1100",
         "0001111", "01010", "01011", "1011",
         "0001011", "01000", "01001", "1010",
         "0001001", "001110", "001101", "1001",
         "0001000", "001010", "001001", "1000",
         "00001111", "0001110", "0001101", "01101",
         "00001011", "00001110", "0001010", "001100",
         "000001111", "00001010", "00001101", "0001100",
         "000001011", "000001110", "00001001", "00001100",
         "000001000", "000001010", "000001101", "00001000",
         "0000001101", "000000111", "000001001", "000001100",
         "0000001001", "0000001100", "0000001011", "0000001010",
         "0000000101", "0000001000", "0000000111", "0000000110",
         "0000000001", "0000000100", "0000000011", "0000000010"}};
const Code kChromaDcCoefficients{"01", "", "", "",
         "000111", "1", "", "",
         "000100", "000110", "001", "",
         "000011", "0000011", "0000010", "000101",
         "000010", "00000011", "00000010", "0000000"};
// Tables 9-7 to 9-9: the zeros before the last coefficient, by the number of coefficients.
const Code kZeros[15] = {
    Code{"1", "011", "010", "0011", "0010", "00011", "00010", "000011", "000010", "0000011", "0000010", "00000011", "00000010", "000000011", "000000010", "000000001"},
    Code{"111", "110", "101", "100", "011", "0101", "0100", "0011", "0010", "00011", "00010", "000011", "000010", "000001", "000000"},
    Code{"0101", "111", "110", "101", "0100", "0011", "100", "011", "0010", "00011", "00010", "000001", "00001", "000000"},
    Code{"00011", "111", "0101", "0100", "110", "101", "100", "0011", "011", "0010", "00010", "00001", "00000"},
    Code{"0101", "0100", "0011", "111", "110", "101", "100", "011", "0010", "00001", "0001", "00000"},
    Code{"000001", "00001", "111", "110", "101", "100", "011", "010", "0001", "001", "000000"},
    Code{"000001", "00001", "101", "100", "011", "11", "010", "0001", "001", "000000"},
    Code{"000001", "0001", "00001", "011", "11", "10", "010", "001", "000000"},
    Code{"000001", "000000", "0001", "11", "10", "001", "01", "00001"},
    Code{"00001", "00000", "001", "11", "10", "01", "0001"},
    Code{"0000", "0001", "001", "010", "1", "011"},
    Code{"0000", "0001", "01", "1", "001"},
    Code{"000", "001", "1", "01"},
    Code{"00", "01", "1"},
    Code{"0", "1"}};
const Code kChromaDcZeros[3] = {Code{"1", "01", "001", "000"}, Code{"1", "01", "00"}, Code{"1", "0"}};
// Table 9-10: the zeros before each of the others, by those that are left.
const Code kRuns[7] = {
    Code{"1", "0"},
    Code{"1", "01", "00"},
    Code{"11", "10", "01", "00"},
    Code{"11", "10", "01", "001", "000"},
    Code{"11", "10", "011", "010", "001", "000"},
    Code{"11", "000", "001", "011", "010", "101", "100"},
    Code{"111", "110", "101", "100", "011", "010", "001", "0001", "00001", "000001", "0000001", "00000001", "000000001", "0000000001", "00000000001"}};
// Table 9-4: coded_block_pattern by its code, of an intra and of another macroblock.
constexpr std::uint8_t kPatterns[2][48] = {
    {47, 31, 15, 0, 23, 27, 29, 30, 7, 11, 13, 14, 39, 43, 45, 46, 16, 3, 5, 10, 12, 19, 21, 26,
     28, 35, 37, 42, 44, 1, 2, 4, 8, 17, 18, 20, 24, 6, 9, 22, 25, 32, 33, 34, 36, 40, 38, 41},
    {0, 16, 1, 2, 4, 8, 32, 3, 5, 10, 12, 15, 47, 7, 11, 13, 14, 6, 9, 31, 35, 37, 42, 44,
     33, 34, 36, 40, 39, 43, 45, 46, 17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41}};
// clang-format on

// Which lists the halves of a B macroblock's types 4, 6, ... 20 use: bit 0 list 0, bit 1 list 1.
constexpr std::uint8_t kHalves[9][2] = {{1, 1}, {2, 2}, {1, 2}, {2, 1}, {1, 3}, {2, 3}, {3, 1}, {3, 2}, {3, 3}};
// Its quarters' types: the lists, and how many vectors.
constexpr std::uint8_t kQuarters[13][2] = {{0, 0}, {1, 1}, {2, 1}, {3, 1}, {1, 2}, {1, 2}, {2, 2},
                                           {2, 2}, {3, 2}, {3, 2}, {1, 4}, {2, 4}, {3, 4}};

unsigned limited(std::uint32_t value, unsigned most) {
    if (value > most)
        throw BrokenStream{};
    return value;
}

std::uint8_t* take(AvcSlice::Room& room, std::size_t size) {
    if (static_cast<std::size_t>(room.end - room.at) < size)
        throw BrokenStream{};
    return std::exchange(room.at, room.at + size);
}

void put(AvcSlice::Room& room, const std::int16_t* from, unsigned count) {
    std::memcpy(take(room, count * 2), from, count * 2);
}

}  // namespace

void AvcSlice::begin(const Setup& setup, StreamBits bits) {
    setup_ = setup;
    bits_ = std::move(bits);
    column_ = setup.column;
    done_ = 0;
    skip_ = -1;
    left_ = {};
    above_.assign(setup.width, {});
}

AvcSlice::State AvcSlice::macroblock(Tables& tables) {
    try {
        if (setup_.type != kI && skip_ < 0)
            skip_ = static_cast<int>(limited(bits_.ue(), 0xFFFF));
        if (setup_.type != kI && skip_ > 0) {
            std::uint8_t* info = take(tables[kMacroblocks], 16);
            std::fill_n(info, 16, std::uint8_t{0});
            info[0] = 1;
            counted_all(0);
            skip_--;
        } else {
            layer(tables);
            skip_ = -1;
        }
    } catch (const BrokenStream&) {
        return State::Broken;
    }
    done_++;
    if (++column_ == setup_.width)
        column_ = 0;
    return skip_ > 0 || bits_.more() ? State::GoesOn : State::Ended;
}

void AvcSlice::layer(Tables& tables) {
    std::uint8_t* info = take(tables[kMacroblocks], 16);
    std::fill_n(info, 16, std::uint8_t{0});
    const unsigned others = inter_types(setup_.type);
    const unsigned type = limited(bits_.ue(), others + kIPcm);
    info[1] = static_cast<std::uint8_t>(type);
    const bool intra = type >= others;
    const unsigned intra_type = type - others;
    if (intra && intra_type == kIPcm) {
        bits_.align();
        for (const auto [table, size] : {std::pair{kPcmLuma, 256u}, {kPcmCb, 64u}, {kPcmCr, 64u}}) {
            std::uint8_t* out = take(tables[table], size);
            for (unsigned i = 0; i < size; i++)
                out[i] = static_cast<std::uint8_t>(bits_.read(8));
        }
        counted_all(16);
        return;
    }
    if (intra) {
        intra_modes(tables, intra_type < kI16x16);
    } else {
        std::array<std::uint8_t, 4> parts = {};
        const bool quarters = setup_.type == kP ? type >= kP8x8 : type == kB8x8;
        for (unsigned i = 0; quarters && i < 4; i++)
            info[4 + i] = parts[i] = static_cast<std::uint8_t>(limited(bits_.ue(), setup_.type == kP ? 3 : 12));
        motion(tables, type, parts);
    }
    const bool intra16 = intra && intra_type >= kI16x16;
    unsigned pattern;
    if (intra16) {
        pattern = (intra_type - kI16x16) / 4 % 3 << 4 | (intra_type >= kI16x16Coded ? 15 : 0);
    } else {
        pattern = kPatterns[!intra][limited(bits_.ue(), 47)];
    }
    info[2] = static_cast<std::uint8_t>(pattern);
    if (pattern || intra16)
        info[8] = static_cast<std::uint8_t>(bits_.se());
    std::uint32_t coded = luma(tables, intra16, pattern & 15);
    coded |= chroma(tables, pattern >> 4);
    std::memcpy(info + 12, &coded, 4);
}

void AvcSlice::intra_modes(Tables& tables, bool nxn) {
    if (nxn) {
        std::uint8_t* modes = take(tables[kIntraModes], 16);
        for (unsigned i = 0; i < 16; i++)
            modes[i] = static_cast<std::uint8_t>(bits_.read(1) ? 0xFF : bits_.read(3));
    }
    *take(tables[kChromaModes], 1) = static_cast<std::uint8_t>(limited(bits_.ue(), 3));
}

void AvcSlice::motion(Tables& tables, unsigned type, const std::array<std::uint8_t, 4>& quarters) {
    // Of each part of the macroblock: the lists it uses, and its vectors in each.
    std::array<std::uint8_t, 4> lists = {};
    std::array<std::uint8_t, 4> vectors = {};
    unsigned parts = 0;
    if (setup_.type == kP) {
        if (type == 0) {
            parts = 1;
        } else {
            parts = type < kP8x8 ? 2 : 4;
        }
        for (unsigned i = 0; i < parts; i++) {
            lists[i] = 1;
            vectors[i] = parts == 4 ? kSubVectors[quarters[i]] : 1;
        }
    } else if (type == kB8x8) {
        parts = 4;
        for (unsigned i = 0; i < 4; i++) {
            lists[i] = kQuarters[quarters[i]][0];
            vectors[i] = kQuarters[quarters[i]][1];
        }
    } else if (type != kBDirect) {
        parts = type < 4 ? 1 : 2;
        for (unsigned i = 0; i < parts; i++) {
            lists[i] = type < 4 ? static_cast<std::uint8_t>(type) : kHalves[type / 2 - 2][i];
            vectors[i] = 1;
        }
    }
    std::uint8_t* references = nullptr;
    for (unsigned list = 0; list < 2; list++) {
        const unsigned more = setup_.references[list];
        for (unsigned i = 0; i < parts; i++) {
            if (more == 0 || !(lists[i] >> list & 1) || (setup_.type == kP && type == kP8x8First))
                continue;
            if (!references)
                references = take(tables[kReferences], 8);
            references[list * 4 + i] = static_cast<std::uint8_t>(more == 1 ? !bits_.read(1) : limited(bits_.ue(), 31));
        }
    }
    for (unsigned list = 0; list < 2; list++) {
        for (unsigned i = 0; i < parts; i++) {
            for (unsigned n = 0; (lists[i] >> list & 1) && n < vectors[i]; n++) {
                const auto x = static_cast<std::int16_t>(bits_.se());
                const std::int16_t both[2] = {x, static_cast<std::int16_t>(bits_.se())};
                put(tables[kVectors], both, 2);
            }
        }
    }
}

std::uint32_t AvcSlice::luma(Tables& tables, bool intra16, unsigned pattern) {
    std::uint32_t coded = 0;
    std::int16_t out[16] = {};
    if (intra16) {
        const bool some = block(out, context(0, 0, 0), 16, true) != 0;
        coded = std::uint32_t{some} << 24;
        if (some || pattern)
            put(tables[kLuma], out, 16);
    }
    for (unsigned i = 0; i < 16; i++) {
        const unsigned x = (i & 1) | (i >> 1 & 2);
        const unsigned y = (i >> 1 & 1) | (i >> 2 & 2);
        unsigned count = 0;
        if (pattern >> (i / 4) & 1) {
            count = block(out, context(0, x, y), intra16 ? 15 : 16, true);
            if (count) {
                coded |= 1u << i;
                put(tables[kLuma], out, 16);
            }
        }
        counted(0, x, y, count);
    }
    return coded;
}

std::uint32_t AvcSlice::chroma(Tables& tables, unsigned pattern) {
    std::uint32_t coded = 0;
    std::int16_t dc[2][4] = {};
    std::int16_t out[16] = {};
    for (unsigned c = 0; pattern && c < 2; c++) {
        if (block(dc[c], -1, 4, false))
            coded |= 1u << (25 + c);
    }
    for (unsigned c = 0; c < 2; c++) {
        Room& room = tables[kCb + c];
        const bool some = coded >> (25 + c) & 1;
        bool put_dc = false;
        if (some) {
            put(room, dc[c], 4);
            put_dc = true;
        }
        for (unsigned i = 0; i < 4; i++) {
            unsigned count = 0;
            if (pattern == 2) {
                count = block(out, context(1 + c, i & 1, i >> 1), 15, true);
                if (count) {
                    coded |= 1u << (16 + 4 * c + i);
                    if (!std::exchange(put_dc, true))  // its place is there with any other's
                        put(room, dc[c], 4);
                    put(room, out, 16);
                }
            }
            counted(1 + c, i & 1, i >> 1, count);
        }
    }
    return coded;
}

// One block of up to `count` coefficients; how many there were. Of 15, the first is left 0.
unsigned AvcSlice::block(std::int16_t* out, int context, unsigned count, bool scanned) {
    std::fill(out, out + (count == 4 ? 4 : 16), std::int16_t{0});
    unsigned token;
    if (context < 0) {
        token = kChromaDcCoefficients.read(bits_);
    } else if (context < 8) {
        token = kCoefficients[std::min(context / 2, 2)].read(bits_);
    } else if (const std::uint32_t fixed = bits_.read(6); fixed == 3) {
        token = 0;
    } else {
        token = fixed + 4;
    }
    const unsigned total = token >> 2;
    const unsigned ones = token & 3;
    if (total > count || ones > total)
        throw BrokenStream{};
    if (total == 0)
        return 0;
    std::int32_t level[16];
    unsigned suffix = total > 10 && ones < 3;
    for (unsigned i = 0; i < total; i++) {
        if (i < ones) {
            level[i] = bits_.read(1) ? -1 : 1;
            continue;
        }
        const unsigned prefix = bits_.zeros(25);
        std::int32_t code = static_cast<std::int32_t>(std::min(prefix, 15u) << suffix);
        unsigned size = suffix;  // of level_suffix
        if (prefix >= 15) {
            size = prefix - 3;
        } else if (prefix == 14 && suffix == 0) {
            size = 4;
        }
        code += static_cast<std::int32_t>(bits_.read(size));
        if (prefix >= 15 && suffix == 0)
            code += 15;
        if (prefix >= 16)
            code += (1 << (prefix - 3)) - 4096;
        if (i == ones && ones < 3)
            code += 2;
        level[i] = code & 1 ? -(code + 1) / 2 : code / 2 + 1;
        if (suffix == 0)
            suffix = 1;
        if (std::abs(level[i]) > 3 << (suffix - 1) && suffix < 6)
            suffix++;
    }
    unsigned zeros = 0;
    if (total < count)
        zeros = count == 4 ? kChromaDcZeros[total - 1].read(bits_) : kZeros[total - 1].read(bits_);
    if (total + zeros > count)
        throw BrokenStream{};
    unsigned at = total + zeros - 1 + (count == 15);
    for (unsigned i = 0; i < total; i++) {
        out[scanned ? kZigzag[at] : at] = static_cast<std::int16_t>(level[i]);
        if (i + 1 == total)
            break;
        unsigned run = 0;
        if (zeros) {
            run = kRuns[std::min(zeros, 7u) - 1].read(bits_);
            if (run > zeros)
                throw BrokenStream{};
            zeros -= run;
        }
        at -= 1 + run;
    }
    return total;
}

// What the next block's code depends on: the counts of the blocks beside and above it, in
// this slice.
int AvcSlice::context(unsigned plane, unsigned x, unsigned y) const {
    const bool beside = x > 0 || (column_ > 0 && done_ > 0);
    const bool over = y > 0 || done_ >= setup_.width;
    const int a = left_[kPlaneAt[plane] + y];
    const int b = above_[column_][kPlaneAt[plane] + x];
    if (beside && over)
        return (a + b + 1) >> 1;
    if (beside)
        return a;
    return over ? b : 0;
}

void AvcSlice::counted(unsigned plane, unsigned x, unsigned y, unsigned count) {
    left_[kPlaneAt[plane] + y] = above_[column_][kPlaneAt[plane] + x] = static_cast<std::uint8_t>(count);
}

void AvcSlice::counted_all(unsigned count) {
    left_.fill(static_cast<std::uint8_t>(count));
    above_[column_].fill(static_cast<std::uint8_t>(count));
}

}  // namespace vitaemu

namespace vitaemu::avc {
namespace {
Bits of(const Code& code, unsigned value) {
    for (const Code::Entry& e : code.entries) {
        if (e.value == value)
            return {e.bits, e.length};
    }
    return {};
}
}  // namespace

Bits coefficient_code(int context, unsigned total, unsigned ones) {
    const unsigned token = total * 4 + ones;
    if (context < 0)
        return of(kChromaDcCoefficients, token);
    if (context < 8)
        return of(kCoefficients[std::min(context / 2, 2)], token);
    return {total ? token - 4 : 3, 6};
}

Bits zeros_code(bool chroma_dc, unsigned total, unsigned zeros) {
    return of(chroma_dc ? kChromaDcZeros[total - 1] : kZeros[total - 1], zeros);
}

Bits run_code(unsigned left, unsigned run) { return of(kRuns[std::min(left, 7u) - 1], run); }

std::uint32_t pattern_code(bool intra, unsigned pattern) {
    const auto* table = kPatterns[!intra];
    return static_cast<std::uint32_t>(std::find(table, table + 48, pattern) - table);
}

}  // namespace vitaemu::avc
