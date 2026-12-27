// The syntax and its codes are H.264's (ITU-T H.264, 7.3.4, 7.3.5 and 9.1 to 9.2).
#include "hw/venezia/avc_writer.h"

#include <cstdlib>
#include <cstring>

#include "hw/venezia/avc_codes.h"

namespace vitaemu {
namespace {
constexpr unsigned kI16x16 = 1, kIPcm = 25, kPTypes = 5, kP8x8 = 3;
constexpr std::uint8_t kZigzag[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
constexpr unsigned kPlaneAt[3] = {0, 4, 6};

// What is left of a row's table, taken in turn.
const std::uint8_t* take(AvcSlice::Room& room, std::size_t size) {
    if (static_cast<std::size_t>(room.end - room.at) < size)
        return nullptr;
    const std::uint8_t* at = room.at;
    room.at += size;
    return at;
}
}  // namespace

void AvcWriter::begin(bool predicted, unsigned width) {
    predicted_ = predicted;
    width_ = width;
    column_ = done_ = skipped_ = 0;
    left_ = {};
    above_.assign(width, {});
}

void AvcWriter::load(std::span<std::uint8_t> room, std::uint8_t two_back, std::uint8_t one_back) {
    room_ = room;
    at_ = 0;
    held_ = held_bits_ = 0;
    overflow_ = false;
    if (one_back) {
        zeros_ = 0;
    } else {
        zeros_ = two_back ? 1 : 2;
    }
}

void AvcWriter::byte(std::uint8_t value) {
    const bool escape = zeros_ >= 2 && value <= 3;  // emulation prevention
    if (at_ + 1 + escape > room_.size()) {
        overflow_ = true;
        return;
    }
    if (escape) {
        room_[at_++] = 3;
        zeros_ = 0;
    }
    zeros_ = value ? 0 : zeros_ + 1;
    room_[at_++] = value;
}

void AvcWriter::put(std::uint32_t value, unsigned count) {
    while (count--) {
        held_ = held_ << 1 | (value >> count & 1);
        if (++held_bits_ == 8) {
            byte(static_cast<std::uint8_t>(held_));
            held_ = held_bits_ = 0;
        }
    }
}

void AvcWriter::ue(std::uint32_t value) {
    const std::uint32_t code = value + 1;
    unsigned length = 0;
    while (code >> length > 1)
        length++;
    put(0, length);
    put(code, length + 1);
}

bool AvcWriter::macroblock(AvcSlice::Tables& tables) {
    const std::uint8_t* info = take(tables[AvcSlice::kMacroblocks], 16);
    if (!info)
        return false;
    const unsigned type = info[1];
    const unsigned others = predicted_ ? kPTypes : 0;
    if (info[0] > (predicted_ ? 1 : 0))
        return false;
    if (info[0]) {
        skipped_++;
        left_ = {};
        above_[column_] = {};
    } else {
        if (type >= others + kIPcm)
            return false;
        if (predicted_)
            ue(skipped_);
        skipped_ = 0;
        ue(type);
        const bool intra = type >= others;
        const bool intra16 = intra && type - others >= kI16x16;
        if (intra) {
            if (!intra16) {
                const std::uint8_t* modes = take(tables[AvcSlice::kIntraModes], 16);
                if (!modes)
                    return false;
                for (unsigned i = 0; i < 16; i++) {
                    put(modes[i] >> 7, 1);  // the predicted one
                    if (!(modes[i] >> 7))
                        put(modes[i] & 7, 3);
                }
            }
            const std::uint8_t* chroma_mode = take(tables[AvcSlice::kChromaModes], 1);
            if (!chroma_mode || *chroma_mode > 3)
                return false;
            ue(*chroma_mode);
        } else {
            // One vector for each partition; there is one reference, so no index of it.
            unsigned vectors = type == 0 ? 1 : 2;
            if (type >= kP8x8) {
                vectors = 0;
                for (unsigned i = 0; i < 4; i++) {
                    if (info[4 + i] > 3)
                        return false;
                    ue(info[4 + i]);
                    vectors += AvcSlice::kSubVectors[info[4 + i]];
                }
            }
            for (unsigned i = 0; i < 2 * vectors; i++) {
                const std::uint8_t* at = take(tables[AvcSlice::kVectors], 2);
                if (!at)
                    return false;
                std::int16_t v;
                std::memcpy(&v, at, 2);
                se(v);
            }
        }
        unsigned pattern;
        if (intra16) {
            const unsigned value = type - others - kI16x16;
            pattern = value / 4 % 3 << 4 | (value >= 12 ? 15 : 0);
        } else {
            pattern = info[2];
            const std::uint32_t code = avc::pattern_code(intra, pattern);
            if (code >= 48)
                return false;
            ue(code);
        }
        if (pattern || intra16)
            se(static_cast<std::int8_t>(info[8]));
        std::uint32_t coded;
        std::memcpy(&coded, info + 12, 4);
        if (!luma(tables, intra16, pattern & 15, coded) || !chroma(tables, pattern >> 4, coded))
            return false;
    }
    done_++;
    if (++column_ == width_)
        column_ = 0;
    return true;
}

// The blocks' coefficients are in the tables as the decoder has them: in raster order.
bool AvcWriter::luma(AvcSlice::Tables& tables, bool intra16, unsigned pattern, std::uint32_t coded) {
    static constexpr std::int16_t kNone[16] = {};
    AvcSlice::Room& room = tables[AvcSlice::kLuma];
    std::int16_t in[16];
    const auto next = [&](bool there) -> const std::int16_t* {
        if (!there)
            return kNone;
        const std::uint8_t* at = take(room, 32);
        if (!at)
            return nullptr;
        std::memcpy(in, at, 32);
        return in;
    };
    if (intra16) {
        const bool some = coded >> 24 & 1;
        const std::int16_t* dc = next(some || pattern);
        if (!dc || !block(some ? dc : kNone, context(0, 0, 0), 16))
            return false;
    }
    for (unsigned i = 0; i < 16; i++) {
        const unsigned x = (i & 1) | (i >> 1 & 2);
        const unsigned y = (i >> 1 & 1) | (i >> 2 & 2);
        unsigned count = 0;
        if (pattern >> (i / 4) & 1) {
            const std::int16_t* from = next(coded >> i & 1);
            if (!from || !block(from, context(0, x, y), intra16 ? 15 : 16))
                return false;
            for (unsigned n = intra16; n < 16; n++)
                count += from[n] != 0;
        }
        counted(0, x, y, count);
    }
    return true;
}

bool AvcWriter::chroma(AvcSlice::Tables& tables, unsigned pattern, std::uint32_t coded) {
    std::int16_t dc[2][4] = {};
    std::int16_t ac[2][4][16] = {};
    for (unsigned c = 0; pattern && c < 2; c++) {
        AvcSlice::Room& room = tables[AvcSlice::kCb + c];
        const bool some = coded >> (25 + c) & 1;
        const unsigned blocks = pattern == 2 ? coded >> (16 + 4 * c) & 0xF : 0;
        // With AC to come the DC's place is there even when it is not coded.
        if (some || blocks) {
            const std::uint8_t* at = take(room, 8);
            if (!at)
                return false;
            if (some)
                std::memcpy(dc[c], at, 8);
        }
        for (unsigned i = 0; i < 4; i++) {
            if (blocks >> i & 1) {
                const std::uint8_t* at = take(room, 32);
                if (!at)
                    return false;
                std::memcpy(ac[c][i], at, 32);
            }
        }
    }
    for (unsigned c = 0; pattern && c < 2; c++) {
        if (!block(dc[c], -1, 4))
            return false;
    }
    for (unsigned c = 0; c < 2; c++) {
        for (unsigned i = 0; i < 4; i++) {
            unsigned count = 0;
            if (pattern == 2) {
                if (!block(ac[c][i], context(1 + c, i & 1, i >> 1), 15))
                    return false;
                for (unsigned n = 1; n < 16; n++)
                    count += ac[c][i][n] != 0;
            }
            counted(1 + c, i & 1, i >> 1, count);
        }
    }
    return true;
}

// residual_block_cavlc of `count` coefficients: 16, 15 (the first of 16 left out) or the 4
// of chroma DC.
bool AvcWriter::block(const std::int16_t* from, int context, unsigned count) {
    std::int32_t level[16];  // from the highest frequency down
    unsigned run[16];
    unsigned total = 0;
    unsigned zeros = 0;
    unsigned ones = 0;
    for (unsigned at = count; at-- > 0;) {
        const unsigned place = at + (count == 15);
        const std::int32_t value = from[count == 4 ? place : kZigzag[place]];
        if (value) {
            run[total] = 0;
            level[total++] = value;
        } else if (total) {
            run[total - 1]++;
            zeros++;
        }
    }
    while (ones < total && ones < 3 && std::abs(level[ones]) == 1)
        ones++;
    const avc::Bits token = avc::coefficient_code(context, total, ones);
    put(token.value, token.length);
    if (!total)
        return true;
    unsigned suffix = total > 10 && ones < 3;
    for (unsigned i = 0; i < total; i++) {
        if (i < ones) {
            put(level[i] < 0, 1);
            continue;
        }
        std::int32_t code = level[i] > 0 ? 2 * level[i] - 2 : -2 * level[i] - 1;
        if (i == ones && ones < 3)
            code -= 2;
        unsigned prefix;
        unsigned size = suffix;
        std::int32_t rest;
        if (suffix == 0 && code < 14) {
            prefix = static_cast<unsigned>(code);
            rest = 0;
        } else if (suffix == 0 && code < 30) {
            prefix = 14;
            size = 4;
            rest = code - 14;
        } else if (suffix != 0 && code < 15 << suffix) {
            prefix = static_cast<unsigned>(code >> suffix);
            rest = code & ((1 << suffix) - 1);
        } else {
            prefix = 15;
            size = 12;
            rest = code - (suffix ? 15 << suffix : 30);
            if (rest >= 4096)
                return false;  // a longer prefix is only the High profiles'
        }
        put(1, prefix + 1);
        put(static_cast<std::uint32_t>(rest), size);
        if (suffix == 0)
            suffix = 1;
        if (std::abs(level[i]) > 3 << (suffix - 1) && suffix < 6)
            suffix++;
    }
    if (total < count) {
        const avc::Bits code = avc::zeros_code(count == 4, total, zeros);
        put(code.value, code.length);
    }
    for (unsigned i = 0; i + 1 < total && zeros; i++) {
        const avc::Bits code = avc::run_code(zeros, run[i]);
        put(code.value, code.length);
        zeros -= run[i];
    }
    return true;
}

void AvcWriter::end() {
    if (skipped_)
        ue(skipped_);
    skipped_ = 0;
    put(1, 1);
    put(0, (8 - held_bits_) % 8);
}

int AvcWriter::context(unsigned plane, unsigned x, unsigned y) const {
    const bool beside = x > 0 || (column_ > 0 && done_ > 0);
    const bool over = y > 0 || done_ >= width_;
    const int a = left_[kPlaneAt[plane] + y];
    const int b = above_[column_][kPlaneAt[plane] + x];
    if (beside && over)
        return (a + b + 1) >> 1;
    if (beside)
        return a;
    return over ? b : 0;
}

void AvcWriter::counted(unsigned plane, unsigned x, unsigned y, unsigned count) {
    left_[kPlaneAt[plane] + y] = above_[column_][kPlaneAt[plane] + x] = static_cast<std::uint8_t>(count);
}

}  // namespace vitaemu
