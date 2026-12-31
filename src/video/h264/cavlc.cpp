#include "video/h264/cavlc.h"

#include <bit>
#include <cassert>
#include <cstdlib>

#include "hw/venezia/avc_codes.h"

namespace vitaemu::h264 {
namespace {

// A prefix code looked up by its leading zeros and the three bits after its first one: no code
// of the standard's tables is longer after that.
struct Table {
    struct Entry {
        std::uint8_t value = 0, length = 0;
    };
    Entry entries[17][8];

    template <typename F>
    void build(unsigned values, F code) {
        for (auto& row : entries) {
            for (Entry& e : row)
                e = {};
        }
        for (unsigned value = 0; value < values; value++) {
            const avc::Bits c = code(value);
            if (!c.length)
                continue;
            const Entry e{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(c.length)};
            if (!c.value) {  // all zeros
                for (unsigned zeros = c.length; zeros < 17; zeros++) {
                    for (Entry& slot : entries[zeros])
                        slot = e;
                }
                continue;
            }
            const unsigned zeros = c.length - std::bit_width(c.value);
            const unsigned rest = c.length - zeros - 1;
            assert(rest <= 3);
            for (unsigned i = 0; i < 1u << (3 - rest); i++)
                entries[zeros][((c.value & ((1u << rest) - 1)) << (3 - rest)) + i] = e;
        }
    }
    unsigned read(StreamBits& bits) const {
        const std::uint32_t next = bits.peek(20) << 12;
        const unsigned zeros = next ? std::min(std::countl_zero(next), 16) : 16;
        const Entry e = entries[zeros][(next << std::min(zeros + 1, 20u)) >> 29];
        if (!e.length)
            throw BrokenStream{};
        bits.skip(e.length);
        return e.value;
    }
};

struct Tables {
    Table coefficients[3], chroma_coefficients, zeros[15], chroma_zeros[3], runs[7];
    Tables() {
        constexpr int kContexts[3] = {0, 2, 4};
        for (unsigned t = 0; t < 3; t++)
            coefficients[t].build(68, [&](unsigned v) { return avc::coefficient_code(kContexts[t], v / 4, v % 4); });
        chroma_coefficients.build(20, [](unsigned v) { return avc::coefficient_code(-1, v / 4, v % 4); });
        for (unsigned total = 1; total < 16; total++)
            zeros[total - 1].build(17 - total, [&](unsigned v) { return avc::zeros_code(false, total, v); });
        for (unsigned total = 1; total < 4; total++)
            chroma_zeros[total - 1].build(5 - total, [&](unsigned v) { return avc::zeros_code(true, total, v); });
        for (unsigned left = 1; left < 8; left++)
            runs[left - 1].build(left < 7 ? left + 1 : 15, [&](unsigned v) { return avc::run_code(left, v); });
    }
};

// Built at first use: the codes themselves are objects of another file.
const Tables& tables() {
    static const Tables built;
    return built;
}

}  // namespace

unsigned read_block(StreamBits& bits, std::int16_t* out, const std::uint8_t* scan, unsigned first, unsigned step,
                    int context, unsigned count) {
    const Tables& t = tables();
    unsigned token;
    if (context < 0) {
        token = t.chroma_coefficients.read(bits);
    } else if (context < 8) {
        token = t.coefficients[std::min(context / 2, 2)].read(bits);
    } else if (const std::uint32_t fixed = bits.read(6); fixed == 3) {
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
            level[i] = bits.read(1) ? -1 : 1;
            continue;
        }
        const std::uint32_t next = bits.peek(32);
        if (!next)
            throw BrokenStream{};
        const auto prefix = static_cast<unsigned>(std::countl_zero(next));
        if (prefix > 19)
            throw BrokenStream{};
        bits.skip(prefix + 1);
        std::int32_t code = static_cast<std::int32_t>(std::min(prefix, 15u) << suffix);
        unsigned size = suffix;  // of level_suffix
        if (prefix >= 15) {
            size = prefix - 3;
        } else if (prefix == 14 && suffix == 0) {
            size = 4;
        }
        if (size)
            code += static_cast<std::int32_t>(bits.read(size));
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
        zeros = count == 4 ? t.chroma_zeros[total - 1].read(bits) : t.zeros[total - 1].read(bits);
    if (total + zeros > count)
        throw BrokenStream{};
    unsigned at = total + zeros - 1;
    for (unsigned i = 0; i < total; i++) {
        const unsigned place = first + at * step;
        out[scan ? scan[place] : place] = static_cast<std::int16_t>(level[i]);
        if (i + 1 == total)
            break;
        unsigned run = 0;
        if (zeros) {
            run = t.runs[std::min(zeros, 7u) - 1].read(bits);
            if (run > zeros)
                throw BrokenStream{};
            zeros -= run;
        }
        at -= 1 + run;
    }
    return total;
}

}  // namespace vitaemu::h264
