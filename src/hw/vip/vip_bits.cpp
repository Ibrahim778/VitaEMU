#include "hw/vip/vip_bits.h"

#include "core/device.h"
#include "hw/venezia/stream_bits.h"  // BrokenStream
#include "hw/vip/vip_slice_data.h"

#include <bit>
#include <stdexcept>

namespace vitaemu {

namespace {

constexpr std::uint32_t kLoad = 2, kDecode = 3, kRead = 4, kGolomb = 5, kCabacInit = 6, kSliceData = 7, kSps = 9,
                        kPps = 0xa, kSliceHeader = 0xb;
constexpr std::uint32_t kModeNal = 0x7c, kModeRaw = 0x4c;
constexpr std::uint32_t kDataError = 0x40;

constexpr std::size_t kBuffer = 1024, kHalf = 512;
constexpr std::size_t kWriteBuffer = 0x400, kParsed = 0x800;
constexpr std::size_t kBankLeast = 0x1000;

// The parse results, as the two cores' firmware read them.
constexpr unsigned kSpsWords = 7, kPpsWords = 2, kScalingWords = 57, kOffsetWords = 255;
constexpr unsigned kHeaderWords = 8, kListWords = 32, kWeightWords = 128, kMarkingWords = 32;
constexpr unsigned kMostListChanges = 33;

}  // namespace

VipBits::VipBits(std::span<std::uint8_t> bank1, std::function<void()> finished,
                 std::function<void(bool, unsigned)> half_done)
    : bank1_(bank1), finished_(std::move(finished)), half_done_(std::move(half_done)) {
    if (bank1.size() < kBankLeast)
        throw std::invalid_argument("VipBits: bank 1 is too small");
}

void VipBits::reset() {
    enable_ = mode_ = pending_ = status_ = 0;
    nal_header_ = slice_setup_ = cabac_setup_ = picture_setup_ = 0;
    small_ = width_ = start_ = nal_bits_ = length_ = value_ = golomb_bits_ = write_words_ = 0;
    read_ready_[0] = read_ready_[1] = write_ready_[0] = write_ready_[1] = false;
    header_ok_ = false;
    load();
}

void VipBits::load() {
    bytes_.clear();
    raw_.clear();
    next_raw_ = shift_ = 0;
    zeros_ = read_half_ = 0;
    at_ = 0;
    overrun_ = false;
}

// ---- the read stream

// Emulation prevention is removed in both modes of register 7002: the firmware reads the VUI
// and SEI messages in the "raw" one, and their timing fields hold 00 00 03 in ordinary streams.
bool VipBits::pull() {
    while (next_raw_ < nal_bits_ / 8) {
        const std::uint32_t where = (next_raw_ + shift_) % kBuffer;
        if (streaming_) {
            const unsigned half = where / kHalf;
            if (half != read_half_) {
                read_ready_[read_half_] = false;
                const unsigned emptied = read_half_;
                read_half_ = half;
                half_done_(false, emptied);
            }
            if (!read_ready_[half])
                throw NeedData{};
        }
        const std::uint8_t byte = byte_at(where);
        next_raw_++;
        if (zeros_ >= 2 && byte == 3) {
            zeros_ = 0;
            continue;
        }
        zeros_ = byte ? 0 : zeros_ + 1;
        bytes_.push_back(byte);
        raw_.push_back(next_raw_ - 1);
        return true;
    }
    return false;
}

bool VipBits::have(std::size_t byte) {
    while (bytes_.size() <= byte) {
        if (!pull())
            return false;
    }
    return true;
}

std::uint32_t VipBits::bits(unsigned count) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < count; i++, at_++) {
        value <<= 1;
        if (have(at_ / 8)) {
            value |= bytes_[at_ / 8] >> (7 - at_ % 8) & 1;
        } else {
            overrun_ = true;
        }
    }
    return value;
}

std::uint32_t VipBits::golomb(unsigned& length) {
    unsigned zeros = 0;
    while (!flag()) {
        if (++zeros > 31)
            throw BrokenStream{};
    }
    length = 2 * zeros + 1;
    return (std::uint32_t{1} << zeros) - 1 + bits(zeros);
}

std::uint32_t VipBits::ue(std::uint32_t most) {
    unsigned length;
    const std::uint32_t value = golomb(length);
    if (value > most)
        throw BrokenStream{};
    return value;
}

namespace {

std::int32_t signed_code(std::uint32_t code) {
    const auto half = static_cast<std::int32_t>(code / 2);
    return code & 1 ? half + 1 : -half;
}

}  // namespace

std::int32_t VipBits::se(std::int32_t least, std::int32_t most) {
    unsigned length;
    const std::int32_t value = signed_code(golomb(length));
    if (value < least || value > most)
        throw BrokenStream{};
    return value;
}

// more_rbsp_data(): a one bit, the unit's last, is not data.
bool VipBits::more_data() {
    constexpr std::size_t kNear = 16;  // with more than these bytes left there is data
    const std::size_t first = at_ / 8;
    if (have(first + kNear))
        return true;
    std::size_t last = bytes_.size();
    while (last > first && !bytes_[last - 1])
        last--;
    if (last <= first)
        return false;
    return at_ < last * 8 - 1 - std::countr_zero(bytes_[last - 1]);
}

// ---- parameter sets and slice headers

void VipBits::scaling_list(std::vector<std::uint32_t>& words, unsigned size) {
    const std::size_t at = words.size();
    words.resize(at + size / 4);
    unsigned last = 8;
    unsigned next = 8;
    for (unsigned i = 0; i < size && next; i++) {
        const unsigned delta = static_cast<unsigned>(se(-128, 127)) & 0xff;
        words[at + i / 4] |= delta << (24 - 8 * (i % 4));
        next = (last + delta) & 0xff;
        last = next ? next : last;
    }
}

std::vector<std::uint32_t> VipBits::parse_sps() {
    std::vector<std::uint32_t> w(kSpsWords);
    const std::uint32_t profile = bits(8);
    const std::uint32_t constraints = bits(8);
    const std::uint32_t level = bits(8);
    const std::uint32_t id = ue(31);
    w[0] = profile << 22 | (constraints >> 4) << 18 | level << 10 | id << 2;
    bool scaling = false;
    std::uint32_t chroma = 1;
    if (profile == 100) {
        chroma = ue(1);  // 4:2:0 or none: the units have no 4:2:2
        ue(0);           // bit_depth_luma_minus8
        ue(0);           // bit_depth_chroma_minus8
        if (flag())      // qpprime_y_zero_transform_bypass_flag
            throw BrokenStream{};
        scaling = flag();
    } else if (profile != 66 && profile != 77 && profile != 88) {
        throw BrokenStream{};
    }
    w[0] |= chroma;
    std::vector<std::uint32_t> lists;
    if (scaling) {
        w[0] |= 1u << 31;
        lists.push_back(0);
        for (unsigned i = 0; i < 8; i++) {
            const std::size_t at = lists.size();
            if (flag()) {
                lists[0] |= 1u << (31 - i);
                scaling_list(lists, i < 6 ? 16 : 64);
            } else {
                lists.resize(at + (i < 6 ? 4 : 16));
            }
        }
    }
    w[1] = ue(12) << 28;  // log2_max_frame_num_minus4
    const std::uint32_t type = ue(2);
    w[1] |= type << 26;
    std::vector<std::uint32_t> offsets;
    if (type == 0) {
        w[1] |= ue(12) << 22;
    } else if (type == 1) {
        w[0] |= 1u << 30;
        w[1] |= bits(1) << 21;
        w[2] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
        w[3] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
        const std::uint32_t count = ue(kOffsetWords);
        w[1] |= count << 13;
        offsets.resize(kOffsetWords);
        for (std::uint32_t i = 0; i < count; i++)
            offsets[i] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
    }
    w[4] = ue(16) << 27;  // max_num_ref_frames
    flag();               // gaps_in_frame_num_value_allowed_flag: no word the firmware reads
    w[4] |= ue(255) << 16;
    w[4] |= ue(255) << 8;
    const bool frames = flag();
    w[4] |= frames << 4;
    if (!frames)
        w[4] |= bits(1) << 3;
    w[4] |= bits(1) << 2;
    if (flag()) {
        w[4] |= 2;
        w[5] = ue(0x7ff) << 21;
        w[5] |= ue(0x7ff) << 5;
        w[6] = ue(0x7ff) << 21;
        w[6] |= ue(0x7ff) << 5;
    }
    w[4] |= bits(1);  // vui_parameters_present_flag: the firmware reads the VUI from here
    w.insert(w.end(), lists.begin(), lists.end());
    w.insert(w.end(), offsets.begin(), offsets.end());
    return w;
}

std::vector<std::uint32_t> VipBits::parse_pps() {
    std::vector<std::uint32_t> w(kPpsWords);
    w[0] = ue(255) << 23;
    w[0] |= ue(31) << 15;
    w[0] |= bits(1) << 14;  // entropy_coding_mode_flag
    w[0] |= bits(1) << 13;  // bottom_field_pic_order_in_frame_present_flag
    ue(0);                  // num_slice_groups_minus1: one slice group only
    w[0] |= ue(31) << 8;
    w[0] |= ue(31) << 3;
    w[1] = bits(1) << 31;
    const std::uint32_t bipred = bits(2);
    if (bipred > 2)
        throw BrokenStream{};
    w[1] |= bipred << 29;
    w[1] |= (static_cast<std::uint32_t>(se(-26, 25)) & 0x3f) << 23;
    se(-26, 25);  // pic_init_qs_minus26
    const std::uint32_t offset = static_cast<std::uint32_t>(se(-12, 12)) & 0x1f;
    w[1] |= offset << 18;
    w[1] |= bits(1) << 17;  // deblocking_filter_control_present_flag
    w[1] |= bits(1) << 15;  // constrained_intra_pred_flag
    if (flag())             // redundant_pic_cnt_present_flag: the headers are read without it
        throw BrokenStream{};
    std::uint32_t second = offset;
    std::vector<std::uint32_t> lists;
    if (more_data()) {
        const bool transform8x8 = flag();
        w[1] |= transform8x8 << 16;
        if (flag()) {
            w[0] |= 1u << 31;
            lists.push_back(0);
            for (unsigned i = 0; i < 8; i++) {
                const std::size_t at = lists.size();
                if ((i < 6 || transform8x8) && flag()) {
                    lists[0] |= 1u << (31 - i);
                    scaling_list(lists, i < 6 ? 16 : 64);
                } else {
                    lists.resize(at + (i < 6 ? 4 : 16));
                }
            }
        }
        second = static_cast<std::uint32_t>(se(-12, 12)) & 0x1f;
    }
    w[1] |= second << 10;
    w.insert(w.end(), lists.begin(), lists.end());
    return w;
}

// ref_pic_list_modification() of one list: only passed over, the firmware reads it itself.
void VipBits::list_changes() {
    for (unsigned i = 0; i <= kMostListChanges; i++) {
        const std::uint32_t idc = ue(3);
        if (idc == 3)
            return;
        ue(0x1ffff);
    }
    throw BrokenStream{};
}

void VipBits::weights(std::vector<std::uint32_t>& w, std::size_t at, unsigned type, unsigned count0, unsigned count1) {
    const bool chroma = (picture_setup_ >> 27 & 1) != 0;
    const std::uint32_t luma_denom = ue(7);
    const std::uint32_t chroma_denom = chroma ? ue(7) : 0;
    w[6] |= luma_denom << 15 | chroma_denom << 12;
    const VipWeights flat{{1 << luma_denom, 1 << chroma_denom, 1 << chroma_denom}, {}};
    for (unsigned list = 0; list < 2; list++) {
        for (unsigned i = 0; i < 32; i++) {
            VipWeights entry = flat;
            if (i < (list ? count1 : count0) && (list == 0 || type == 1)) {
                if (flag()) {
                    entry.weight[0] = se(-128, 127);
                    entry.offset[0] = se(-128, 127);
                }
                if (chroma && flag()) {
                    for (unsigned c = 1; c < 3; c++) {
                        entry.weight[c] = se(-128, 127);
                        entry.offset[c] = se(-128, 127);
                    }
                }
            }
            const auto packed = vip_pack_weights(entry);
            w[at + vip_weight_index(list, i)] = packed[0];
            w[at + vip_weight_index(list, i) + 1] = packed[1];
        }
    }
}

// dec_ref_pic_marking()'s operations; operation 2's long_term_pic_num goes where the others
// have difference_of_pic_nums_minus1.
void VipBits::marking(std::vector<std::uint32_t>& w, std::size_t at) {
    for (unsigned i = 0; i < kMarkingWords; i++) {
        const std::uint32_t op = ue(6);
        if (!op)
            return;
        std::uint32_t word = op << 29;
        if (op == 1 || op == 2 || op == 3)
            word |= ue(0x3ffff) << 11;
        if (op == 3 || op == 6)
            word |= ue(31) << 6;
        if (op == 4)
            word |= ue(31) << 1;
        w[at + i] = word;
    }
    throw BrokenStream{};
}

std::vector<std::uint32_t> VipBits::parse_slice_header() {
    const std::uint32_t setup = picture_setup_;
    const unsigned nal_type = nal_header_ & 0x1f;
    const unsigned ref_idc = nal_header_ >> 5 & 3;
    if (nal_type != 1 && nal_type != 5)
        throw BrokenStream{};
    const bool idr = nal_type == 5;
    const bool cabac = (setup >> 28 & 1) != 0;
    const bool frames = (setup >> 22 & 1) != 0;
    const unsigned poc_type = setup >> 16 & 3;

    std::vector<std::uint32_t> w(kHeaderWords);
    const std::uint32_t first_mb = ue(0x1fff);
    const std::uint32_t type_code = ue(9);
    const std::uint32_t type = type_code % 5;
    if (type > 2)  // SP and SI
        throw BrokenStream{};
    w[0] = first_mb << 16 | type_code << 12;
    w[0] |= ue(255) << 4;
    w[1] = bits((setup >> 23 & 0xf) + 4) << 16;
    bool field = false;
    if (!frames) {
        field = flag();
        w[1] |= field << 15;
        if (field)
            w[1] |= bits(1) << 14;
    }
    if (idr)
        ue(0xffff);  // idr_pic_id
    const bool bottom = (setup >> 15 & 1) && !field;
    if (poc_type == 0) {
        w[2] = bits((setup >> 18 & 0xf) + 4);
        if (bottom)
            w[3] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
    } else if (poc_type == 1 && !(setup >> 14 & 1)) {
        w[4] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
        if (bottom)
            w[5] = static_cast<std::uint32_t>(se(-0x7fffffff, 0x7fffffff));
    }
    if (type == 1)
        w[6] |= bits(1) << 31;  // direct_spatial_mv_pred_flag
    unsigned count0 = (setup >> 9 & 0x1f) + 1;
    unsigned count1 = (setup >> 4 & 0x1f) + 1;
    if (type != 2 && flag()) {
        count0 = ue(31) + 1;
        if (type == 1)
            count1 = ue(31) + 1;
        w[6] |= 1u << 30 | (count0 - 1) << 25 | (type == 1 ? count1 - 1 : 0) << 20;
    }
    bool changes = false;
    if (type != 2) {
        if (flag()) {
            w[6] |= 1u << 19;
            list_changes();
            changes = true;
        }
        if (type == 1 && flag()) {
            w[6] |= 1u << 18;
            list_changes();
            changes = true;
        }
    }
    // The parts that follow, in the order the first word gives; the lists' words are left empty
    // for the firmware to fill.
    if (changes) {
        w[0] |= 1u << 31;
        w.resize(w.size() + kListWords);
    }
    const bool weighted = ((setup >> 3 & 1) && type == 0) || ((setup >> 1 & 3) == 1 && type == 1);
    if (weighted) {
        w[0] |= 1u << 30;
        const std::size_t at = w.size();
        w.resize(at + kWeightWords);
        weights(w, at, type, count0, count1);
    }
    if (ref_idc) {
        if (idr) {
            w[7] |= bits(1) << 31;  // no_output_of_prior_pics_flag
            w[7] |= bits(1) << 30;  // long_term_reference_flag
        } else if (flag()) {
            w[0] |= 1u << 29;
            const std::size_t at = w.size();
            w.resize(at + kMarkingWords);
            marking(w, at);
        }
    }
    if (changes)
        w.resize(w.size() + kListWords);
    if (cabac && type != 2)
        w[7] |= ue(2) << 28;  // cabac_init_idc
    w[7] |= (static_cast<std::uint32_t>(se(-51, 51)) & 0x7f) << 21;
    if (setup & 1) {
        const std::uint32_t idc = ue(2);
        w[7] |= idc << 19;
        if (idc != 1) {
            w[7] |= (static_cast<std::uint32_t>(se(-6, 6)) & 0xf) << 15;
            w[7] |= (static_cast<std::uint32_t>(se(-6, 6)) & 0xf) << 11;
        }
    }
    return w;
}

// ---- slice data

void VipBits::put(std::uint32_t value, unsigned count) {
    total_bits_ += count;
    accumulator_ = accumulator_ << count | value;
    accumulator_count_ += count;
    while (accumulator_count_ >= 8) {
        accumulator_count_ -= 8;
        out_.push_back(static_cast<std::uint8_t>(accumulator_ >> accumulator_count_));
    }
}

void VipBits::start_data(bool cabac) {
    cabac_ = cabac;
    source_done_ = data_error_ = false;
    held_ = total_bits_ = accumulator_ = 0;
    held_count_ = accumulator_count_ = 0;
    held_zeros_ = 0;
    out_.clear();
    out_head_ = placed_ = 0;
    write_half_ = 0;
    if (!cabac) {
        data_from_ = at_ % 8 ? at_ % 8 : 8;
        put(1, static_cast<unsigned>(data_from_));
        return;
    }
    while (at_ % 8) {
        if (!bits(1))  // cabac_alignment_one_bit
            data_error_ = true;
    }
    for (std::uint8_t b : vip_cabac_header(cabac_setup_ >> 6 & 3, cabac_setup_ & 0x3f, cabac_setup_ >> 8 & 3))
        put(b, 8);
}

// The bytes up to the last one that is not zero may still be the unit's end, so that one and the
// zeros after it are held back.
void VipBits::take_data() {
    if (have(at_ / 8)) {
        const unsigned count = 8 - at_ % 8;
        const std::uint32_t value = bytes_[at_ / 8] & ((1u << count) - 1);
        at_ += count;
        if (!value) {
            held_zeros_ += count;
            return;
        }
        if (held_count_)
            put(held_, held_count_);
        for (; held_zeros_; held_zeros_ -= held_zeros_ < 8 ? held_zeros_ : 8)
            put(0, held_zeros_ < 8 ? static_cast<unsigned>(held_zeros_) : 8);
        held_ = value;
        held_count_ = count;
        return;
    }
    source_done_ = true;
    if (!held_count_) {
        data_error_ = true;
    } else if (cabac_) {
        put(held_, held_count_);  // the last byte holds the code's end as well as the stop bit
    } else {
        const unsigned after = static_cast<unsigned>(std::countr_zero(held_)) + 1;  // the stop bit and zeros
        put(held_ >> after, held_count_ - after);
    }
    if (!cabac_ && total_bits_ == data_from_)
        data_error_ = true;
    if (accumulator_count_)
        out_.push_back(static_cast<std::uint8_t>(accumulator_ << (8 - accumulator_count_)));
    while ((placed_ + out_.size() - out_head_) % 4)
        out_.push_back(0);
}

bool VipBits::place() {
    while (out_head_ < out_.size()) {
        const unsigned half = placed_ / kHalf % 2;
        if (half != write_half_) {  // told only when there is more, so the last half stays ours
            write_ready_[write_half_] = false;
            const unsigned filled = write_half_;
            write_half_ = half;
            half_done_(true, filled);
        }
        if (!write_ready_[half])
            return false;
        byte_at(kWriteBuffer + placed_ % kBuffer) = out_[out_head_++];
        placed_++;
    }
    out_.clear();
    out_head_ = 0;
    return true;
}

// ---- commands

void VipBits::done() {
    pending_ = 0;
    finished_();
}

void VipBits::advance() {
    streaming_ = true;
    if (pending_ == kSps || pending_ == kPps || pending_ == kSliceHeader) {
        const std::size_t from = at_;
        try {
            overrun_ = false;
            const std::uint32_t command = pending_;
            const auto parse = [&] {
                if (command == kSps)
                    return parse_sps();
                if (command == kPps)
                    return parse_pps();
                return parse_slice_header();
            };
            const std::vector<std::uint32_t> words = parse();
            if (overrun_)
                throw BrokenStream{};
            for (std::size_t i = 0; i < words.size(); i++) {
                for (unsigned b = 0; b < 4; b++)
                    byte_at(kParsed + 4 * i + b) = static_cast<std::uint8_t>(words[i] >> (24 - 8 * b));
            }
            status_ = 0;
            header_ok_ = command == kSliceHeader;
        } catch (const NeedData&) {
            at_ = from;  // again from the start once the half is there
            return;
        } catch (const BrokenStream&) {
            status_ = kDataError;
            header_ok_ = false;
        }
        done();
        return;
    }
    // slice data
    for (;;) {
        if (!place())
            return;
        if (source_done_)
            break;
        try {
            take_data();
        } catch (const NeedData&) {
            return;
        }
    }
    // The core handles a filled half before it takes the end.
    if (!write_ready_[0] || !write_ready_[1])
        return;
    const std::size_t last = placed_ - 1;
    write_words_ = static_cast<std::uint32_t>(last % kHalf / 4 | (last / kHalf % 2) << 7);
    status_ = total_bits_ % 32 | (data_error_ ? kDataError : 0);
    header_ok_ = false;
    done();
}

void VipBits::command(std::uint32_t code) {
    if (!enable_ || pending_)
        throw UnmappedOffset("VipBits: command while off or busy", code);
    streaming_ = false;
    switch (code) {
    case kLoad: load(); return;
    case kRead: {
        const std::uint32_t count = length_ ? length_ : 32;
        std::uint32_t left = count;
        for (; left > 32 && have(at_ / 8); left--)  // a long read only skips: the last word is the value
            at_++;
        value_ = bits(left > 32 ? 32 : left);
        return;
    }
    case kGolomb: {
        if (length_ > 1)
            throw UnmappedOffset("VipBits: exp-Golomb sign", length_);
        const std::size_t from = at_;
        try {
            unsigned length;
            const std::uint32_t read = golomb(length);
            value_ = length_ ? static_cast<std::uint32_t>(signed_code(read)) : read;
        } catch (const BrokenStream&) {
            value_ = 0;
        }
        golomb_bits_ = static_cast<std::uint32_t>(at_ - from);
        return;
    }
    case kCabacInit:  // the arithmetic code is undone by the second core's unit here
        return;
    case kSps:
    case kPps:
    case kSliceHeader: break;
    case kDecode:
    case kSliceData:
        if (!header_ok_) {
            // A unit without slice data: the firmware has the stream unit's output ended.
            if (code == kSliceData)
                throw UnmappedOffset("VipBits: slice data without a header", code);
            status_ = 0;
            pending_ = code;
            done();
            return;
        }
        start_data(code == kSliceData);
        break;
    default: throw UnmappedOffset("VipBits: command", code);
    }
    pending_ = code;
    advance();
}

// ---- registers

std::uint32_t VipBits::read(unsigned reg) {
    switch (reg) {
    case 0x7000: return enable_;
    case 0x7001: return pending_;
    case 0x7002: return mode_;
    case 0x7003: return status_;
    case 0x7016: return start_;
    case 0x7017: return nal_bits_ - 8 * std::min(next_raw_, nal_bits_ / 8);
    case 0x7019: return value_;
    case 0x701a: return golomb_bits_;
    case 0x701b: streaming_ = false; return more_data();
    case 0x7020: {
        const std::size_t byte = at_ / 8;
        const std::uint32_t place = byte < raw_.size() ? raw_[byte] : next_raw_;
        return (place + shift_) % kBuffer / 4;
    }
    case 0x7021: return write_words_;
    default: throw UnmappedOffset("VipBits", reg);
    }
}

void VipBits::write(unsigned reg, std::uint32_t value) {
    switch (reg) {
    case 0x7000:
        if (value > 1)
            throw UnmappedOffset("VipBits: enable", value);
        if (!value)
            reset();
        enable_ = value;
        break;
    case 0x7001: command(value); break;
    case 0x7002:
        if (value != 0 && value != kModeNal && value != kModeRaw)
            throw UnmappedOffset("VipBits: mode", value);
        mode_ = value;
        break;
    case 0x7010: nal_header_ = value; break;
    case 0x7011: slice_setup_ = value; break;
    case 0x7012: cabac_setup_ = value; break;
    case 0x7013: picture_setup_ = value; break;
    case 0x7014: small_ = value; break;
    case 0x7015: width_ = value; break;
    case 0x7016: start_ = value; break;
    case 0x7017: nal_bits_ = value; break;
    case 0x7018: length_ = value; break;
    case 0x701c:
    case 0x701d:
    case 0x701e:
    case 0x701f: {
        if (value > 1)
            throw UnmappedOffset("VipBits: buffer half", value);
        (reg < 0x701e ? read_ready_ : write_ready_)[reg & 1] = value != 0;
        if (value && pending_)
            advance();
        break;
    }
    case 0x7020: {
        // Moves where the unit's next bits are in the buffer: the firmware has loaded the
        // same bytes again, from another 8-byte boundary.
        const std::size_t byte = at_ / 8;
        const std::uint32_t place = byte < raw_.size() ? raw_[byte] : next_raw_;
        shift_ = (value * 4 + (place + shift_) % 4 - place) % kBuffer;
        break;
    }
    default: throw UnmappedOffset("VipBits", reg);
    }
}

}  // namespace vitaemu
