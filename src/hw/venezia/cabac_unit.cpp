// The syntax, its contexts and the arithmetic coder are H.264's (ITU-T H.264, 7.3 and 9.3).
#include "hw/venezia/cabac_unit.h"

#include <algorithm>
#include <cstdlib>

#include "hw/venezia/cabac_tables.h"

namespace vitaemu {
namespace {
// Registers, by word.
constexpr unsigned kReset = 0x00, kCommand = 0x01, kStatus = 0x02, kPicture = 0x10, kSlice = 0x11, kHeader = 0x12,
                   kWidth = 0x13, kBits = 0x14, kValue = 0x15, kPending = 0x16, kWrite = 0x17, kSliceHeader = 0x400;
// The command's word: an operation, the output buffer, the bins', the bytes in the output's.
constexpr unsigned kContinue = 0, kNalHeader = 3, kSliceInit = 5, kCode = 6, kSliceHeaderOp = 10, kFlush = 11,
                   kAlign = 15;
constexpr std::uint32_t kCommandBits = 0x01FF'030F;
// Work, in the status.
constexpr std::uint32_t kTookBins = 1, kFull = 2;
constexpr std::uint32_t kHeaderWord = 0x1042'0001;  // besides log2(MaxFrameNum) - 4 at bit 23
constexpr unsigned kMostWidth = 120;

struct OutOfBins {};

// A 4x4 block's place in its macroblock by its number.
constexpr unsigned column_of(unsigned i) { return (i & 1) | (i >> 1 & 2); }
constexpr unsigned row_of(unsigned i) { return (i >> 1 & 1) | (i >> 2 & 2); }
constexpr unsigned number_of(unsigned x, unsigned y) { return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2; }
}  // namespace

void CabacUnit::reset() {
    header_ = {};
    picture_ = slice_ = header_word_ = width_ = bits_ = value_ = pending_ = work_ = nal_ = 0;
    write_ = coding_ = took_ = false;
    buffer_ = position_ = bins_buffer_ = 0;
    bins_.clear();
    output_.clear();
    state_ = {};
}

std::uint32_t CabacUnit::read(Addr offset, unsigned size) {
    const auto r = static_cast<unsigned>(offset / 4);
    if (size != 4 || offset % 4)
        refuse(offset);
    if (r >= kSliceHeader && r < kSliceHeader + header_.size())
        return header_[r - kSliceHeader];
    if (r == kStatus)  // done as soon as asked
        return work_ << 8 | position_ << 16;
    if (r == kPending)
        return pending_;
    refuse(offset);
}

void CabacUnit::write(Addr offset, unsigned size, std::uint32_t value) {
    const auto r = static_cast<unsigned>(offset / 4);
    if (size != 4 || offset % 4)
        refuse(offset);
    if (r >= kSliceHeader && r < kSliceHeader + header_.size()) {
        header_[r - kSliceHeader] = value;
        return;
    }
    switch (r) {
    case kReset:
        if (value != 1)
            break;
        reset();
        return;
    case kCommand: {
        command(value);
        return;
    }
    case kPicture: picture_ = value; return;
    case kSlice: slice_ = value; return;
    case kHeader: header_word_ = value; return;
    case kWidth: width_ = value; return;
    case kBits: bits_ = value; return;
    case kValue: value_ = value; return;
    case kPending:
        if (value >= 8)
            break;
        pending_ = value;
        return;
    case kWrite:
        if (value != 1)
            break;
        write_ = true;
        return;
    default: break;
    }
    refuse(offset);
}

void CabacUnit::command(std::uint32_t word) {
    const unsigned operation = word & 0xF;
    const unsigned buffer = word >> 8 & 1;
    const unsigned bins = word >> 9 & 1;
    const unsigned at = word >> 16 & 0x1FF;
    constexpr Addr kAt = kCommand * 4;
    if (word & ~kCommandBits)
        refuse(kAt);
    if (operation == kAlign) {
        // What the stream has past its last 8 bytes' start is in the buffer already.
        if (buffer != 0 || at != pending_ || position_ != 0 || !output_.empty())
            refuse(kAt);
        position_ = at;
        state_.zeros = 0;
        for (unsigned i = 0; i < at; i++)
            state_.zeros = buffers_->bytes()[2 * kBuffer + (i ^ 3)] ? 0 : state_.zeros + 1;
        return;
    }
    // The program says where the output goes on: it has to be where this has it.
    if (buffer != buffer_ || at != position_)
        refuse(kAt);
    switch (operation) {
    case kNalHeader:
        if (!write_ || bits_ != 8 || value_ > 0xFF)
            refuse(kAt);
        write_ = false;
        nal_ = value_;
        output_.insert(output_.end(), {0, 0, 0, 1});
        output_.push_back(static_cast<std::uint8_t>(value_));
        state_.zeros = 0;
        break;
    case kSliceHeaderOp: slice_header(); break;
    case kSliceInit: slice_init(); break;
    case kCode:
    case kContinue:
        if (operation == kCode) {
            if (coding_ || width_ >= kMostWidth || picture_ != (slice_ & 0x300) >> 4)
                refuse(kAt);
            coding_ = took_ = true;
            state_.above.assign(width_ + 1, {});
        }
        if (!coding_)
            refuse(kAt);
        if (took_) {  // the next buffer of bins, the other one
            if (operation == kContinue && bins == bins_buffer_)
                refuse(kAt);
            bins_buffer_ = bins;
            const std::uint8_t* from = buffers_->bytes().data() + bins * kBuffer;
            for (unsigned i = 0; i < kBuffer; i += 4)
                bins_.push_back(from[i] | from[i + 1] << 8 | from[i + 2] << 16 | std::uint32_t{from[i + 3]} << 24);
            took_ = false;
        } else if (bins != bins_buffer_) {
            refuse(kAt);
        }
        break;
    case kFlush:
        if (!state_.ended)
            refuse(kAt);
        while (state_.held_bits)  // zeros after the stop bit
            write_bit(0);
        break;
    default: refuse(kAt);
    }
    // Code until a buffer of output is full or the bins end.
    bool ran_out = false;
    if (coding_) {
        try {
            code();
        } catch (const OutOfBins&) {
            ran_out = true;
        }
    }
    work_ = 0;
    std::uint8_t* out = buffers_->bytes().data() + (2 + buffer_) * kBuffer;
    const std::size_t fits = std::min<std::size_t>(output_.size(), kBuffer - position_);
    for (std::size_t i = 0; i < fits; i++)  // words with their first byte highest
        out[(position_ + i) ^ 3] = output_[i];
    output_.erase(output_.begin(), output_.begin() + static_cast<std::ptrdiff_t>(fits));
    position_ += static_cast<unsigned>(fits);
    if (position_ == kBuffer) {
        work_ |= kFull;
        buffer_ ^= 1;
        position_ = 0;
    }
    if (ran_out) {
        work_ |= kTookBins;
        took_ = true;
    }
    pending_ = position_;
}

// The header's fields are the program's; the rest of it is what its parameter sets say.
void CabacUnit::slice_header() {
    constexpr Addr kAt = 0x1000;
    const std::uint32_t first = header_[0];
    const std::uint32_t last = header_[7];
    const unsigned type = first >> 12 & 0xF;
    const unsigned idr = first >> 3 & 1;
    const unsigned log2 = header_word_ >> 23 & 0xF;
    const bool p = type == 5;
    if ((first & 0xE000'0FF7) != 0x4 || (type != 5 && type != 7) || (header_[1] & 0xFFFF) || (header_[2] & 0xFFFF) ||
        header_[3] || header_[4] || header_[5] || header_[6] || (last & 0xC018'07FF) ||
        (last >> 28 & 3) != (p ? 0u : 3u) || (header_word_ & ~(0xFu << 23)) != kHeaderWord)
        refuse(kAt);
    ue(first >> 16 & 0x1FFF);
    ue(type);
    ue(0);  // pic_parameter_set_id
    write_bits(header_[1] >> 16 & ((1u << (log2 + 4)) - 1), log2 + 4);
    if (idr)
        ue(header_[2] >> 16);
    if (p)
        write_bits(0, 2);  // num_ref_idx_active_override_flag, ref_pic_list_modification_flag_l0
    if (nal_ >> 5 & 3)
        write_bits(0, idr ? 2 : 1);  // the reference marking
    if (p)
        ue(0);  // cabac_init_idc
    const auto se = [this](int v) { ue(v > 0 ? 2 * v - 1 : -2 * v); };
    const auto field = [last](unsigned at, unsigned width) {
        return static_cast<int>(last << (32 - at - width)) >> (32 - width);
    };
    se(field(21, 7));  // slice_qp_delta
    ue(0);             // disable_deblocking_filter_idc
    se(field(15, 4));  // alpha, beta
    se(field(11, 4));
}

void CabacUnit::slice_init() {
    constexpr Addr kAt = kSlice * 4;
    const unsigned type = slice_ >> 8 & 3;
    const unsigned table = slice_ >> 6 & 3;
    const unsigned qp = slice_ & 0x3F;
    if ((slice_ & ~0x3FFu) || (type != 0 && type != 2) || table != (type == 2 ? 3u : 0u) || qp > 51)
        refuse(kAt);
    while (state_.held_bits)  // cabac_alignment_one_bit
        write_bit(1);
    const cabac::Start* start = type == 2 ? cabac::kStartI : cabac::kStartP;
    for (unsigned i = 0; i < state_.context.size(); i++) {
        const int pre = std::clamp(((start[i].m * static_cast<int>(qp)) >> 4) + start[i].n, 1, 126);
        state_.context[i] = static_cast<std::uint8_t>(pre <= 63 ? (63 - pre) << 1 : (pre - 64) << 1 | 1);
    }
    state_.low = 0;
    state_.range = 510;
    state_.outstanding = 0;
    state_.first_bit = true;
}

void CabacUnit::code() {
    while (!state_.ended && output_.size() < kBuffer - position_) {
        const State before = state_;
        const std::size_t had = output_.size();
        try {
            macroblock();
        } catch (const OutOfBins&) {
            state_ = before;
            output_.resize(had);
            throw;
        }
    }
}

unsigned CabacUnit::bin() {
    if (state_.at / 32 >= bins_.size())
        throw OutOfBins{};
    const unsigned value = bins_[state_.at / 32] >> (31 - state_.at % 32) & 1;
    state_.at++;
    return value;
}

// 9.3.4: EncodeDecision, EncodeBypass and EncodeTerminate, each of the next bin.
unsigned CabacUnit::decision(unsigned context) {
    const unsigned value = bin();
    std::uint8_t& c = state_.context[context];
    unsigned index = c >> 1;
    unsigned most = c & 1;
    const std::uint32_t lps = cabac::kRangeLps[index][state_.range >> 6 & 3];
    state_.range -= lps;
    if (value != most) {
        state_.low += state_.range;
        state_.range = lps;
        if (index == 0)
            most ^= 1;
        index = cabac::kNextLps[index];
    } else if (index < 62) {
        index++;
    }
    c = static_cast<std::uint8_t>(index << 1 | most);
    renormalize();
    return value;
}

unsigned CabacUnit::bypass() {
    const unsigned value = bin();
    state_.low <<= 1;
    if (value)
        state_.low += state_.range;
    if (state_.low >= 1024) {
        put_bit(1);
        state_.low -= 1024;
    } else if (state_.low < 512) {
        put_bit(0);
    } else {
        state_.low -= 512;
        state_.outstanding++;
    }
    return value;
}

unsigned CabacUnit::terminate() {
    const unsigned value = bin();
    state_.range -= 2;
    if (value) {  // EncodeFlush: its last bit is the stop bit
        state_.low += state_.range;
        state_.range = 2;
        renormalize();
        put_bit(state_.low >> 9 & 1);
        write_bits((state_.low >> 7 & 3) | 1, 2);
    } else {
        renormalize();
    }
    return value;
}

void CabacUnit::renormalize() {
    while (state_.range < 256) {
        if (state_.low < 256) {
            put_bit(0);
        } else if (state_.low >= 512) {
            state_.low -= 512;
            put_bit(1);
        } else {
            state_.low -= 256;
            state_.outstanding++;
        }
        state_.range <<= 1;
        state_.low <<= 1;
    }
}

void CabacUnit::put_bit(unsigned value) {
    if (state_.first_bit) {
        state_.first_bit = false;
    } else {
        write_bit(value);
    }
    for (; state_.outstanding; state_.outstanding--)
        write_bit(value ^ 1);
}

void CabacUnit::write_bit(unsigned value) {
    state_.held = state_.held << 1 | value;
    if (++state_.held_bits == 8) {
        emit(static_cast<std::uint8_t>(state_.held));
        state_.held = 0;
        state_.held_bits = 0;
    }
}

void CabacUnit::write_bits(std::uint32_t value, unsigned count) {
    while (count--)
        write_bit(value >> count & 1);
}

void CabacUnit::ue(std::uint32_t value) {
    const std::uint32_t code = value + 1;
    unsigned length = 0;
    while (code >> length > 1)
        length++;
    write_bits(0, length);
    write_bits(code, length + 1);
}

void CabacUnit::emit(std::uint8_t byte) {
    if (state_.zeros >= 2 && byte <= 3) {  // emulation prevention
        output_.push_back(3);
        state_.zeros = 0;
    }
    state_.zeros = byte ? 0 : state_.zeros + 1;
    output_.push_back(byte);
}

std::uint32_t CabacUnit::exp_golomb(unsigned order) {
    std::uint32_t value = 0;
    while (bypass()) {
        value += 1u << order;
        if (++order > 24)
            refuse(kCommand * 4);
    }
    while (order--)
        value += bypass() << order;
    return value;
}

// One macroblock's bins, each with the context 9.3.3.1 gives it, and its end_of_slice_flag.
void CabacUnit::macroblock() {
    const bool p = (slice_ >> 8 & 3) == 0;
    const unsigned width = width_ + 1;
    const unsigned first = header_[0] >> 16 & 0x1FFF;
    const unsigned column = (first + state_.count) % width;
    const Seen a = column > 0 && state_.count > 0 ? state_.left : Seen{};
    const Seen b = state_.count >= width ? state_.above[column] : Seen{};
    now_ = {};
    now_.there = true;
    bool skip = false;
    if (p)
        skip = decision(11 + (a.there && !a.skip) + (b.there && !b.skip));
    bool qp_changed = false;
    if (skip) {
        now_.skip = true;
    } else {
        unsigned type = 0;
        unsigned sub[4] = {};
        unsigned intra16 = 0;  // of a P slice's inter types; of Intra16x16's
        // What follows the first bin of an Intra16x16's type: I_PCM's flag, the luma, the
        // chroma and the prediction, with the contexts of the slice's type.
        const auto sixteen = [&](unsigned luma, unsigned some, unsigned both, unsigned high, unsigned low) {
            if (terminate())
                refuse(kCommand * 4);  // I_PCM: the encoder has no samples for it
            unsigned value = 1 + 12 * decision(luma);
            if (decision(some)) {
                value += 4;
                value += 4 * decision(both);
            }
            value += 2 * decision(high);
            value += decision(low);
            return value;
        };
        bool intra = !p;
        if (!p) {
            // A neighbour counts that is there and not I_NxN.
            if (decision(3 + (a.there && !a.nxn) + (b.there && !b.nxn)))
                intra16 = sixteen(6, 7, 8, 9, 10);
        } else if (!decision(14)) {
            const unsigned one = decision(15);
            const unsigned two = decision(one ? 17 : 16);
            if (one) {
                type = two ? 1 : 2;
            } else {
                type = two ? 3 : 0;
            }
        } else {
            intra = true;
            if (decision(17))
                intra16 = sixteen(18, 19, 19, 20, 20);
        }
        now_.intra = intra;
        now_.nxn = intra && !intra16;
        std::uint32_t& coded = now_.coded;
        unsigned cbp_luma = 0;
        unsigned cbp_chroma = 0;
        if (intra) {
            if (!intra16) {
                for (unsigned i = 0; i < 16; i++) {
                    if (!decision(68)) {
                        for (unsigned n = 0; n < 3; n++)
                            decision(69);
                    }
                }
            }
            const unsigned inc = (a.there && a.intra && a.chroma_mode) + (b.there && b.intra && b.chroma_mode);
            if (decision(64 + inc)) {
                now_.chroma_mode = true;
                if (decision(67))
                    decision(67);
            }
        } else {
            struct Part {
                unsigned x, y, w, h;
            };
            std::array<Part, 16> part = {};
            unsigned parts = 0;
            if (type == 0) {
                part[parts++] = {0, 0, 4, 4};
            } else if (type == 1) {
                part[parts++] = {0, 0, 4, 2};
                part[parts++] = {0, 2, 4, 2};
            } else if (type == 2) {
                part[parts++] = {0, 0, 2, 4};
                part[parts++] = {2, 0, 2, 4};
            } else {
                const auto sub_type = [this]() -> unsigned {
                    if (decision(21))
                        return 0;
                    if (!decision(22))
                        return 1;
                    return decision(23) ? 2 : 3;
                };
                for (unsigned& s : sub)
                    s = sub_type();
                for (unsigned i = 0; i < 4; i++) {
                    const unsigned x = (i & 1) * 2;
                    const unsigned y = i & 2;
                    const unsigned w = sub[i] & 2 ? 1 : 2;
                    const unsigned h = sub[i] & 1 ? 1 : 2;
                    for (unsigned dy = 0; dy < 2; dy += h) {
                        for (unsigned dx = 0; dx < 2; dx += w)
                            part[parts++] = {x + dx, y + dy, w, h};
                    }
                }
            }
            for (unsigned i = 0; i < parts; i++) {
                const Part& at = part[i];
                for (unsigned c = 0; c < 2; c++) {
                    const unsigned offset = c ? 47 : 40;
                    const unsigned sum = (at.x ? now_.mvd[at.y * 4 + at.x - 1][c] : a.mvd[at.y * 4 + 3][c]) +
                                         (at.y ? now_.mvd[at.y * 4 - 4 + at.x][c] : b.mvd[12 + at.x][c]);
                    unsigned magnitude = 0;
                    if (decision(offset + (sum > 32 ? 2 : sum > 2))) {
                        magnitude = 1;
                        while (magnitude < 9 && decision(offset + std::min(magnitude + 2, 6u)))
                            magnitude++;
                        if (magnitude >= 9)
                            magnitude += exp_golomb(3);
                        bypass();  // the sign
                    }
                    for (unsigned y = at.y; y < at.y + at.h; y++) {
                        for (unsigned x = at.x; x < at.x + at.w; x++)
                            now_.mvd[y * 4 + x][c] = static_cast<std::uint16_t>(std::min(magnitude, 0x4000u));
                    }
                }
            }
        }
        if (intra16) {
            cbp_luma = intra16 >= 13 ? 15 : 0;
            cbp_chroma = (intra16 - 1) / 4 % 3;
        } else {
            // A neighbouring 8x8 block counts that is there and has nothing coded.
            for (unsigned i = 0; i < 4; i++) {
                const bool left = i & 1 ? !(cbp_luma >> (i - 1) & 1) : a.there && !(a.cbp >> (i + 1) & 1);
                const bool up = i & 2 ? !(cbp_luma >> (i - 2) & 1) : b.there && !(b.cbp >> (i + 2) & 1);
                cbp_luma |= decision(73 + left + 2 * up) << i;
            }
            const auto chroma_of = [](const Seen& s) { return s.there ? s.cbp >> 4 : 0; };
            if (decision(77 + (chroma_of(a) != 0) + 2 * (chroma_of(b) != 0)))
                cbp_chroma = 1 + decision(81 + (chroma_of(a) == 2) + 2 * (chroma_of(b) == 2));
        }
        now_.cbp = static_cast<std::uint8_t>(cbp_luma | cbp_chroma << 4);
        if (now_.cbp || intra16) {
            // mb_qp_delta, in unary.
            unsigned n = 0;
            unsigned context = 60u + state_.qp_changed;  // of the first bin; then 62, then 63
            while (decision(context)) {
                context = n == 0 ? 62 : 63;
                if (++n > 104)
                    refuse(kCommand * 4);
            }
            qp_changed = n != 0;
        }
        // coded_block_flag's context: a neighbouring block with coefficients, and where
        // there is no macroblock, being intra.
        const auto flag = [&](const Seen& s, unsigned bit) {
            return s.there ? s.coded >> bit & 1 : std::uint32_t{intra};
        };
        const auto block = [&](unsigned category, unsigned count, std::uint32_t left, std::uint32_t up, unsigned bit) {
            static constexpr unsigned kFlag[5] = {85, 89, 93, 97, 101};
            if (decision(kFlag[category] + left + 2 * up)) {
                coded |= 1u << bit;
                residual(category, count);
            }
        };
        if (intra16)
            block(0, 16, flag(a, 24), flag(b, 24), 24);
        for (unsigned i = 0; i < 16; i++) {
            if (!(cbp_luma >> (i / 4) & 1))
                continue;
            const unsigned x = column_of(i);
            const unsigned y = row_of(i);
            block(intra16 ? 1 : 2, intra16 ? 15 : 16, x ? coded >> number_of(x - 1, y) & 1 : flag(a, number_of(3, y)),
                  y ? coded >> number_of(x, y - 1) & 1 : flag(b, number_of(x, 3)), i);
        }
        for (unsigned c = 0; cbp_chroma && c < 2; c++)
            block(3, 4, flag(a, 25 + c), flag(b, 25 + c), 25 + c);
        for (unsigned c = 0; cbp_chroma == 2 && c < 2; c++) {
            for (unsigned i = 0; i < 4; i++) {
                const unsigned base = 16 + 4 * c;
                block(4, 15, i & 1 ? coded >> (base + i - 1) & 1 : flag(a, base + i + 1),
                      i & 2 ? coded >> (base + i - 2) & 1 : flag(b, base + i + 2), base + i);
            }
        }
    }
    state_.qp_changed = qp_changed;
    state_.left = now_;
    state_.above[column] = now_;
    state_.count++;
    state_.ended = terminate();
}

// The significance map, then the levels from the last (7.3.5.3.3).
void CabacUnit::residual(unsigned category, unsigned count) {
    static constexpr unsigned kMap[5] = {0, 15, 29, 44, 47};
    static constexpr unsigned kLevel[5] = {0, 10, 20, 30, 39};
    unsigned significant = 0;
    bool last = false;
    for (unsigned i = 0; i + 1 < count && !last; i++) {
        const unsigned at = kMap[category] + (category == 3 ? std::min(i, 2u) : i);
        if (decision(105 + at)) {
            significant++;
            last = decision(166 + at);
        }
    }
    significant += !last;
    unsigned ones = 0;
    unsigned more = 0;
    const unsigned base = 227 + kLevel[category];
    while (significant--) {
        unsigned magnitude = 0;  // less one
        if (decision(base + (more ? 0 : std::min(4u, 1 + ones)))) {
            magnitude = 1;
            while (magnitude < 14 && decision(base + 5 + std::min(4u - (category == 3), more)))
                magnitude++;
            if (magnitude >= 14)
                magnitude += exp_golomb(0);
        }
        bypass();  // the sign
        magnitude ? more++ : ones++;
    }
}

}  // namespace vitaemu
