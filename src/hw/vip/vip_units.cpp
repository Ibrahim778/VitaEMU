#include "hw/vip/vip_units.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "hw/vip/vip_slice_data.h"

namespace vitaemu {
namespace {
std::uint64_t swapped(std::uint64_t value) {
#ifdef _MSC_VER
    return _byteswap_uint64(value);
#else
    return __builtin_bswap64(value);
#endif
}

constexpr std::uint32_t kStart = 2, kStartCavlc = 3, kStartCabac = 4, kPair = 4;
constexpr std::uint32_t kPredictionCommand = 0x5001, kSpace = 0x5100, kDivider = 0x6201;
constexpr std::uint32_t kSlot = 0x601A, kLastSlot = 0x601D;
constexpr std::uint32_t kParameters = 0x7010, kPosition = 0x7011, kTopOrder = 0x7012, kBottomOrder = 0x7013,
                        kQp = 0x7014, kDataBits = 0x7018, kReady = 0x7019, kRunning = 0x701D, kFieldMacroblock = 0x7020,
                        kMotion = 0x7040, kMotionEnd = 0x7070;
constexpr std::uint32_t kMotionCommand = 0x7301;
// Measured on a dev kit (docs/hardware/vip.md, "Time").
constexpr unsigned kClocksOfArea = 216, kClocksOf16Samples = 11;
constexpr std::uint32_t kEntropy = 0x7001, kEntropyFault = 0x7003, kScalingMatrix = 0x7110, kCount = 0x7210;
constexpr std::uint32_t kLumaDenominator = 0x7314, kChromaDenominator = 0x7315;
constexpr std::uint32_t kFilterOff = 0x7411, kAlpha = 0x7412, kBeta = 0x7413;
constexpr std::uint32_t kWidth = 0x7510, kColocated = 0x7520, kPicture = 0x7550;
enum { kCommand, kMode, kBase, kLayout, kStride, kX, kY, kAddress, kRow };  // of a channel
constexpr std::uint32_t kLists = 0x7601, kListField = 0x7610, kListType = 0x7611, kModified = 0x7612, kLast = 0x7614,
                        kFrameNumber = 0x7616, kLog2 = 0x7617, kListTop = 0x7618, kListBottom = 0x7619,
                        kColocatedField = 0x761A;
constexpr std::uint32_t kWeights = 0x7701;

// The units' RAM.
constexpr std::uint32_t kStreamHalf = 512, kChanges = 0x200, kChangesSize = 0x80, kFinalList1 = 0x500,
                        kScaling = 0x2B00, kListP = 0x2C00, kListB = 0x2D80, kListSize = 0x180, kSlots = 0x3A00,
                        kSlotSize = 0x500, kSamples = 0x140, kViews = 0x6000, kViewsEnd = 0x7760;

constexpr unsigned kReadStreamInterrupt = 6;

// Where the picture channel's base is from the picture's, for frames and for fields: 5 and 11
// rows above its first macroblock.
constexpr std::uint32_t kFrameBase = 0x3FFFE8, kFieldBase = 0x3FFFB8, kBottomField = 0x8'0000, kOrigin = 0x40'0010;
constexpr unsigned kRows = 12;  // of a macroblock, 4 columns wide

// The views of a slot that macroblocks leave by, by what the picture is: which columns of the four,
// and which rows, from the macroblock's first.
enum Coding { kFrames, kFields, kPairs };
struct View {
    Coding coding;
    std::uint32_t at;
    unsigned columns, first;
    int from, to;
};
constexpr View kSent[] = {
    {kFrames, 0x6400, 4, 0, 0, 12},   {kFrames, 0x6A00, 4, 0, -5, 12}, {kFields, 0x6580, 2, 0, 0, 24},
    {kFields, 0x6C40, 2, 0, -11, 24}, {kPairs, 0x6400, 4, 0, 0, 12},   {kPairs, 0x6700, 4, 0, 12, 24},
    {kPairs, 0x7300, 4, 0, -11, 24},  {kPairs, 0x6580, 2, 0, 0, 24},   {kPairs, 0x6880, 2, 1, 0, 24},
    {kPairs, 0x6C40, 2, 0, -11, 24},  {kPairs, 0x70C0, 2, 1, -11, 24}};
constexpr std::uint32_t kAddressBits = 0x1FFF'FFE0, kFieldCoded = 1u << 30, kBottomEntry = 1u << 29,
                        kLongTerm = 1u << 31;

// Registers that are kept, and nothing more is known of or done with them.
struct Range {
    std::uint32_t first, count;
};
constexpr Range kKept[] = {
    {0x5000, 1},  {0x5002, 1}, {0x5011, 3}, {kSpace, 1}, {0x6011, 9},  {0x6200, 1},         {0x6210, 2}, {0x7000, 1},
    {0x7002, 1},  {0x7010, 5}, {0x7015, 4}, {0x701C, 4}, {0x7100, 1},  {kScalingMatrix, 1}, {0x7200, 1}, {0x7300, 1},
    {0x7310, 11}, {0x7400, 1}, {0x7410, 4}, {0x7415, 2}, {0x7500, 1},  {kWidth, 1},         {0x7521, 6}, {0x7528, 1},
    {0x7531, 6},  {0x7541, 6}, {0x7551, 6}, {0x7600, 1}, {0x7610, 10}, {0x7700, 1},         {0x7710, 3}};

// By the two bits of the picture's parameters.
constexpr h264::Weighting kWeighting[4] = {h264::Weighting::Default, h264::Weighting::Explicit,
                                           h264::Weighting::Implicit, h264::Weighting::Implicit};

// How many lists to make, by the firmware's type of a slice: 0 is P, 1 is B.
unsigned lists_to_make(std::uint32_t type) {
    if (type == 1)
        return 2;
    return type == 0 ? 1 : 0;
}

const std::bitset<VipUnits::kEnd - VipUnits::kFirst>& kept() {
    static const auto set = [] {
        std::bitset<VipUnits::kEnd - VipUnits::kFirst> s;
        for (const Range& r : kKept) {
            for (std::uint32_t n = 0; n < r.count; n++)
                s.set(r.first + n - VipUnits::kFirst);
        }
        return s;
    }();
    return set;
}

std::uint64_t load(const std::uint8_t* at) {
    std::uint64_t v;
    std::memcpy(&v, at, 8);
    return v;
}
void store(std::uint8_t* at, std::uint64_t v) { std::memcpy(at, &v, 8); }
int signed_bits(std::uint32_t value, unsigned bits) { return static_cast<int>(value << (32 - bits)) >> (32 - bits); }
}  // namespace

struct VipUnits::Frame {
    unsigned width = 0, height = 0;
    std::vector<std::uint8_t> samples, raw;  // raw: memory's bytes the samples were taken from
    std::vector<h264::MotionMb> motion;
    h264::Picture picture;

    void resize(unsigned w, unsigned h) {
        if (w == width && h == height)
            return;
        width = w;
        height = h;
        const std::size_t luma = std::size_t{w} * h * 256;
        samples.assign(luma * 3 / 2, 0);
        raw.clear();
        motion.assign(std::size_t{w} * h, h264::MotionMb{});
        picture.luma = samples.data();
        picture.cb = picture.luma + luma;
        picture.cr = picture.cb + luma / 4;
        picture.stride = static_cast<int>(w * 16);
        picture.chroma_stride = static_cast<int>(w * 8);
        picture.motion = motion.data();
    }
};

VipUnits::VipUnits(Bus& bus, Ram& ram, std::array<Addr, 2> work, Diagnostics& diag, std::function<void(unsigned)> raise)
    : bus_(bus),
      ram_(ram.bytes()),
      work_(work),
      diag_(diag),
      raise_(std::move(raise)),
      unfiltered_(std::make_unique<Frame>()) {}

VipUnits::~VipUnits() = default;

std::uint32_t VipUnits::word(std::uint32_t at) const {
    std::uint32_t v;
    std::memcpy(&v, ram_.data() + (at ^ 4), 4);
    return v;
}

void VipUnits::set_word(std::uint32_t at, std::uint32_t value) { std::memcpy(ram_.data() + (at ^ 4), &value, 4); }

bool VipUnits::read(std::uint32_t n, std::uint32_t& value) {
    if (n < kFirst || n >= kEnd)
        return false;
    value = 0;
    if (n == kEntropy) {
        value = entropy_;
        return true;
    }
    if (n >= kMotion && n < kMotionEnd) {  // only that it is a field macroblock's is known to matter
        value = n % 0x20 == 4 ? reg(kFieldMacroblock) << 31 : 0;
        return true;
    }
    switch (n) {
    case kPredictionCommand:
    case 0x5003:
    case 0x5010:
    case kDivider:
    case 0x7101:
    case 0x7103:
    case 0x7201:
    case 0x7203:
    case 0x7303:
    case 0x7401:
    case 0x7403:
    case 0x7520:
    case 0x7530:
    case 0x7540:
    case 0x7550:
    case kLists:
    case kWeights: return true;  // done, and all is well
    case kMotionCommand: value = clock && clock() < motion_ready_; return true;
    case 0x6212:
    case 0x6213:
    case kEntropyFault:
    case kFieldMacroblock:
    case kSlot:
    case kLastSlot:
    case kCount:
    case 0x7019:
    case 0x701A:
    case kColocatedField:
    case 0x7527:
    case 0x7537:
    case 0x7547:
    case 0x7557: value = reg(n); return true;
    default: value = reg(n); return kept()[n - kFirst];
    }
}

bool VipUnits::write(std::uint32_t n, std::uint32_t value) {
    if (n < kFirst || n >= kEnd)
        return false;
    if (n >= kMotion && n < kMotionEnd)
        return true;  // the motion of the colocated picture: we have it
    switch (n) {
    case kPredictionCommand: return value == 1 || value == kStart;
    case kDivider: divide(); return value == kStart;
    case kMotionCommand:
        // For the macroblock that was decoded last. The firmware has the units work on several at a time, so it is
        // another's turn by one or two: over a picture that is the same.
        if (clock) {
            const h264::Decoder::Fetched read = decoder_.fetched();
            motion_ready_ = clock() + read.areas * kClocksOfArea + read.samples * kClocksOf16Samples / 16;
        }
        return value == kStart;
    case 0x7101: return value == kStart;
    case 0x7401: return value == kStart || value == kPair;
    case kEntropy:
        if (value == kStart) {
            fresh_ = true;
            data_.clear();
            half_ = 0;
            reg(kEntropyFault) = 0;
            reg(kReady) = reg(kReady + 1) = 0;
            return true;
        }
        if (value != kStartCavlc && value != kStartCabac)
            return false;
        entropy_ = value;
        take_data();
        return true;
    case kReady:
    case kReady + 1:
        reg(n) = value;
        if (entropy_)
            take_data();
        return value <= 1;
    case kLists: make_lists(); return value == kStart;
    case kWeights: take_weights(); return value == kStart;
    case 0x7520:
    case 0x7530:
    case 0x7540:
    case 0x7550: start_channel(n); return value == kStart;
    case kLastSlot: return value == 0;
    case kSlot:
        reg(n) = value & 3;
        fill_slot();
        return true;
    case 0x7000:
        if (!(value & 1)) {
            entropy_ = 0;
            fresh_ = false;
        }
        break;
    case 0x7200:
        if (!(value & 1))
            reg(kCount) = 0;
        break;
    case kCount: reg(n) = value; return true;
    case kPicture + kBase:
        reg(n) = value;
        start_picture();
        return true;
    default: break;
    }
    reg(n) = value;
    return kept()[n - kFirst];
}

void VipUnits::divide() {
    const std::uint32_t dividend = reg(0x6210);
    const std::uint32_t divisor = reg(0x6211);
    reg(0x6212) = divisor ? dividend / divisor : 0;
    reg(0x6213) = divisor ? dividend % divisor : 0;
}

// The address of the macroblock at the channel's place; then the place moves on.
void VipUnits::start_channel(std::uint32_t channel) {
    const auto at = [&](unsigned n) -> std::uint32_t& { return reg(channel + n); };
    const std::uint32_t width = reg(kWidth) + 1;
    at(kAddress) = at(kBase) + (at(kX) << at(kLayout) << 19) + at(kY) * at(kStride);
    const std::uint32_t mode = at(kMode);
    if (mode == 2) {  // each row of it twice
        at(kX) = at(kX) + 1 >= width ? 0 : at(kX) + 1;
        if (++at(kRow) >= 2 * width) {
            at(kRow) = 0;
            at(kY)++;
        }
    } else if (++at(kX) >= (mode == 1 ? 2 * width : width)) {  // 1: a row of it is two of macroblocks
        at(kX) = 0;
        at(kY)++;
    }
}

void VipUnits::take_weights() {
    for (std::uint32_t i = 0; i < weights_.size(); i++)
        weights_[i] = word(4 * i);
}

// The lists after their modification (ITU-T H.264, 8.2.4.3).
void VipUnits::make_lists() {
    const bool fields = reg(kListField) != 0;
    const std::uint32_t type = reg(kListType);
    const std::uint32_t top = reg(kListTop);
    const std::uint32_t bottom = reg(kListBottom);
    lists_ = {};
    for (unsigned list = 0; list < lists_to_make(type); list++) {
        std::array<Entry, 33> entries = {};
        const std::uint32_t from = type == 0 ? kListP : kListB + list * kListSize;
        const std::uint32_t count = std::min(reg(kLast + list) + 1, 32u);
        for (std::uint32_t i = 0; i < count; i++) {
            const std::uint32_t at = from + i * (fields ? 12 : 24);
            entries[i] = {word(at), word(at + 4), word(at + 8), fields ? word(at + 4) : word(at + 16)};
        }
        if (reg(kModified + list)) {
            const std::uint32_t most = 1u << (reg(kLog2) + 4 + fields);
            const std::uint32_t number = fields ? 2 * reg(kFrameNumber) + 1 : reg(kFrameNumber);
            std::uint32_t predicted = number;
            for (std::uint32_t i = 0; i < count && 4 * i < kChangesSize; i++) {
                const std::uint32_t change = word(kChanges + list * kChangesSize + 4 * i);
                const std::uint32_t idc = change >> 29;
                const std::uint32_t amount = change & 0x1FFF'FFFF;
                if (idc > 2)
                    break;
                std::uint32_t wanted = amount | kLongTerm;
                if (idc < 2) {
                    predicted = (idc ? predicted + amount + 1 : predicted - amount - 1) & (most - 1);
                    wanted = predicted > number ? predicted - most : predicted;
                }
                const auto same = [&](const Entry& e) {
                    return (e.number >> 31) == (idc == 2 ? 1u : 0u) && ((e.number ^ wanted) & 0x3'FFFF) == 0;
                };
                const auto found = std::find_if(entries.begin(), entries.begin() + count, same);
                if (found == entries.begin() + count)
                    continue;  // a reference the picture buffer does not have
                const Entry entry = *found;
                for (std::uint32_t k = count; k > i; k--)
                    entries[k] = entries[k - 1];
                entries[i] = entry;
                std::uint32_t to = i + 1;
                for (std::uint32_t k = i + 1; k <= count; k++) {
                    if (!same(entries[k]))
                        entries[to++] = entries[k];
                }
            }
        }
        std::copy_n(entries.begin(), 32, lists_[list].begin());
    }
    for (std::uint32_t i = 0; i < 32; i++) {
        const Entry& e = lists_[1][i];
        set_word(kFinalList1 + 12 * i, e.picture);
        set_word(kFinalList1 + 12 * i + 4, e.order);
        set_word(kFinalList1 + 12 * i + 8, e.number);
    }
    // Of a frame that was coded as two fields, direct prediction takes the nearer (8.4.1.2.1).
    const Entry& e = lists_[1][0];
    const auto apart = [&](std::uint32_t order) {
        return std::abs(static_cast<int>(
            order - static_cast<std::uint32_t>(std::min(static_cast<int>(top), static_cast<int>(bottom)))));
    };
    reg(kColocatedField) = !fields && (e.picture & kFieldCoded) && apart(e.order) >= apart(e.second_order);
}

std::uint32_t VipUnits::picture_address() const {
    const bool rows_of_fields = field() || reg(0x7410);
    const bool bottom = field() && (reg(kPosition) >> 13 & 1);
    return reg(kPicture + kBase) - (rows_of_fields ? kFieldBase : kFrameBase) - (bottom ? kBottomField : 0);
}

VipUnits::Frame& VipUnits::frame(std::uint32_t address) {
    auto& f = frames_[address];
    if (!f)
        f = std::make_unique<Frame>();
    f->resize(width(), height());
    f->picture.id = ((address & kAddressBits) >> 5) + 1;
    return *f;
}

std::uint64_t VipUnits::pack(const h264::Picture& p, unsigned c, unsigned r) {
    const unsigned line = c & 1;
    const unsigned x = c / 4 * 16 + (c & 2) * 4;
    std::uint64_t bytes;
    if (r % 3 == 1) {
        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(r / 3 * 2 + line) * p.chroma_stride + x / 2;
        std::uint8_t b[8];
        for (unsigned i = 0; i < 4; i++) {
            b[2 * i] = p.cb[at + i];
            b[2 * i + 1] = p.cr[at + i];
        }
        bytes = load(b);
    } else {
        bytes = load(p.luma + static_cast<std::ptrdiff_t>((r / 3 * 2 + r % 3 / 2) * 2 + line) * p.stride + x);
    }
    return swapped(bytes);
}

void VipUnits::unpack(h264::Picture& p, unsigned c, unsigned r, std::uint64_t bytes) {
    const unsigned line = c & 1;
    const unsigned x = c / 4 * 16 + (c & 2) * 4;
    bytes = swapped(bytes);
    if (r % 3 == 1) {
        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(r / 3 * 2 + line) * p.chroma_stride + x / 2;
        std::uint8_t b[8];
        store(b, bytes);
        for (unsigned i = 0; i < 4; i++) {
            p.cb[at + i] = b[2 * i];
            p.cr[at + i] = b[2 * i + 1];
        }
    } else {
        store(p.luma + static_cast<std::ptrdiff_t>((r / 3 * 2 + r % 3 / 2) * 2 + line) * p.stride + x, bytes);
    }
}

VipUnits::Frame& VipUnits::reference(const Entry& entry) {
    const std::uint32_t address = reg(kSpace) << 24 | (entry.picture & kAddressBits);
    Frame& f = frame(address);
    f.picture.long_term = entry.picture >> 31;
    if (&f == current_)  // the first field, for the second
        return f;
    const std::size_t line = std::size_t{f.width} * 4 * 8;
    const std::size_t rows = std::size_t{f.height} * kRows;
    const bool known = f.raw.size() == line * rows;
    f.raw.resize(line * rows);
    for (unsigned r = 0; r < rows; r++) {
        const std::uint32_t at = address + kOrigin + r * 8;
        const std::uint8_t* memory =
            bus_.ram(work_[at >> 29 & 1] + VipControl::linear(at), static_cast<unsigned>(line));
        if (!memory)
            throw std::invalid_argument("a reference picture is not in memory");
        std::uint8_t* kept = f.raw.data() + r * line;
        if (known && std::memcmp(kept, memory, line) == 0)
            continue;
        std::memcpy(kept, memory, line);
        for (unsigned c = 0; c < f.width * 4; c++)
            unpack(f.picture, c, r, load(kept + 8 * c));
    }
    return f;
}

void VipUnits::start_picture() {
    current_ = nullptr;
    filled_ = ~0u;
    decoder_.begin_picture();
}

// The slice's bytes, as far as the read stream has them. The unit takes what is there and asks for
// more at once; it begins when it has all.
void VipUnits::take_data() {
    const std::size_t wanted = (std::size_t{reg(kDataBits)} + 7) / 8;
    while (fresh_ && data_.size() < wanted) {
        if (!reg(kReady + half_))
            return;
        reg(kReady + half_) = 0;
        const std::size_t count = std::min<std::size_t>(kStreamHalf, wanted - data_.size());
        for (std::uint32_t i = 0; i < count; i++)
            data_.push_back(byte(half_ * kStreamHalf + i));
        if (data_.size() < wanted)
            raise_(kReadStreamInterrupt + half_);
        half_ ^= 1;
    }
    macroblock();
}

bool VipUnits::begin_slice() {
    const std::uint32_t parameters = reg(kParameters);
    const std::uint32_t slice = reg(kPosition);
    const std::uint32_t position = slice >> 17;
    h264::SliceSetup s;
    s.width = width();
    s.height = height();
    s.type = static_cast<h264::SliceType>(slice >> 15 & 3);
    s.field = slice >> 14 & 1;
    s.bottom = slice >> 13 & 1;
    s.mbaff = (parameters >> 30 & 1) && !s.field;
    s.first_macroblock = (position >> 8) * s.width + (position & 0xFF) / (s.mbaff ? 2 : 1);
    s.cabac = entropy_ == kStartCabac;
    s.transform_8x8 = parameters >> 6 & 1;
    s.constrained_intra = parameters >> 5 & 1;
    s.direct_8x8_inference = parameters >> 14 & 1;
    s.qp = static_cast<int>(reg(kQp) & 0x3F);
    s.cb_qp_offset = signed_bits(parameters >> 7, 5);
    s.cr_qp_offset = signed_bits(parameters, 5);
    if (reg(kScalingMatrix)) {
        for (unsigned kind = 0; kind < 2; kind++) {
            const std::uint32_t from = kScaling + kind * 0x70;
            for (unsigned i = 0; i < 48; i++)
                s.scaling4[kind * 3 + i / 16][i % 16] = byte(from + i);
            for (unsigned i = 0; i < 64; i++)
                s.scaling8[kind][i] = byte(from + 48 + i);
        }
    }
    s.direct_spatial = slice >> 12 & 1;
    s.references = {(slice >> 7 & 0x1F) + 1, (slice >> 2 & 0x1F) + 1};
    s.weighting = kWeighting[parameters >> 12 & 3];
    s.luma_denom = reg(kLumaDenominator);
    s.chroma_denom = reg(kChromaDenominator);
    for (unsigned list = 0; list < 2; list++) {
        for (unsigned i = 0; i < 32; i++) {
            const std::size_t at = vip_weight_index(list, i);
            const VipWeights w = vip_unpack_weights(weights_[at], weights_[at + 1]);
            for (unsigned c = 0; c < 3; c++) {
                s.weights[list][i][c] = {static_cast<std::int16_t>(w.weight[c]),
                                         static_cast<std::int16_t>(w.offset[c])};
            }
        }
    }
    s.disable_deblocking = reg(kFilterOff);
    s.alpha_offset = 2 * signed_bits(reg(kAlpha), 4);
    s.beta_offset = 2 * signed_bits(reg(kBeta), 4);

    if (!current_) {
        current_ = &frame(picture_address());
        current_->raw.clear();
        decoded_.assign(std::size_t{s.width} * s.height, false);
    }
    unfiltered_->resize(s.width, s.height);
    for (h264::Picture* p : {&current_->picture, &unfiltered_->picture}) {
        p->top_order = static_cast<std::int32_t>(reg(kTopOrder));
        p->bottom_order = static_cast<std::int32_t>(reg(kBottomOrder));
        p->long_term = false;
    }
    unfiltered_->picture.id = current_->picture.id;
    unfiltered_->picture.motion = current_->picture.motion;
    s.current = &unfiltered_->picture;
    for (int list = 0; list < h264::list_count(s.type); list++) {
        for (unsigned i = 0; i < s.references[list]; i++) {
            const Entry& e = lists_[list][i];
            Frame& f = reference(e);
            if (!s.field) {
                f.picture.top_order = static_cast<std::int32_t>(e.order);
                f.picture.bottom_order = static_cast<std::int32_t>(e.second_order);
            } else {
                (e.picture & kBottomEntry ? f.picture.bottom_order : f.picture.top_order) =
                    static_cast<std::int32_t>(e.order);
            }
            std::uint8_t structure = h264::kFrame;
            if (s.field) {
                structure = e.picture & kBottomEntry ? h264::kBottom : h264::kTop;
            }
            s.list[list][i] = {&f.picture, structure};
        }
    }

    h264::SliceData data{data_};
    if (s.cabac) {
        const VipCabacSlice cabac = vip_read_cabac_slice(data_);
        s.cabac_init_idc = cabac.cabac_init_idc;
        data.bytes = cabac.bytes;
    } else {
        data.first_bit = data_.empty() ? 9 : vip_cavlc_start(data_[0]);
        if (data.first_bit > 8)
            throw std::runtime_error("not CAVLC slice data of the bitstream unit");
    }
    decoder_.begin_slice(s, data);
    return true;
}

// One macroblock, decoded and with the filter's edges done as far as they can be.
void VipUnits::macroblock() {
    try {
        if (fresh_)
            begin_slice();
        fresh_ = false;
        const unsigned address = decoder_.next_address();
        const bool good = decoder_.macroblock();
        if (good) {
            decoder_.deblock_into(current_->picture);
            decoded_[address] = true;
            reg(kCount)++;
        }
        reg(kEntropyFault) = !good;
        reg(kRunning) = good && !decoder_.ended() && !decoder_.fault();
    } catch (const std::exception& e) {
        diag_.stop("vip", std::string("the picture units: ") + e.what());
    }
    entropy_ = 0;
}

// The macroblock, or the pair, `number` of the picture channel: how its 12 rows and 2 fields lie in a
// slot. Blocks of 12 rows follow each other: for a frame's macroblock its two fields, for a field's
// its upper and lower half; a pair has both macroblocks so.
VipUnits::Place VipUnits::place(unsigned x, unsigned y, bool pair_of_fields, unsigned block) const {
    if (field())
        return {4 * x + (reg(kPosition) >> 13 & 1), kRows * (2 * y + block)};
    if (pair_of_fields)
        return {4 * x + block / 2, kRows * (2 * y + block % 2)};
    return {4 * x + block % 2, kRows * ((mbaff() ? 2 * y : y) + block / 2)};
}

unsigned VipUnits::channel_rows() const { return current_->height / (field() || mbaff() ? 2 : 1); }

bool VipUnits::decoded(unsigned number) const {
    return mbaff() ? decoded_[2 * number] && decoded_[2 * number + 1] : decoded_[number];
}

// What the picture channel is at, into the slot the firmware will send it from.
void VipUnits::fill_slot() {
    const std::uint32_t offset = reg(kPicture + kAddress) - reg(kPicture + kBase);
    const std::uint32_t x = offset >> 19 >> 2;
    if (!current_ || !reg(kPicture + kStride) || (offset >> 19 & 3))
        return;
    const std::uint32_t y = (offset & 0x7'FFFF) / reg(kPicture + kStride);
    const std::uint32_t number = y * current_->width + x;
    if (x >= current_->width || y >= channel_rows() || !decoded(number))
        return;
    const std::uint32_t slot = reg(kSlot);
    const std::uint32_t at = kSlots + slot * kSlotSize + kSamples;
    const bool pair_of_fields = mbaff() && current_->motion[2 * y * current_->width + x].field;
    for (unsigned k = 0; k < (mbaff() ? 4 : 2) * kRows; k++) {
        const Place p = place(x, y, pair_of_fields, k / kRows);
        store(&ram_[at + 16 * k], pack(current_->picture, p.column, p.row + k % kRows));
        store(&ram_[at + 16 * k + 8], pack(current_->picture, p.column + 2, p.row + k % kRows));
    }
    filled_ = slot << 16 | number;
}

// The firmware sends macroblocks through views of the slot that are sorted by columns and have
// the rows above in front: those the filter has changed since they were sent.
void VipUnits::before_sending(std::uint32_t external, std::uint32_t local) {
    if (local < kViews || local >= kViewsEnd || !reg(kPicture + kStride))
        return;
    if (!current_) {
        current_ = &frame(picture_address());
        current_->raw.clear();
        decoded_.assign(std::size_t{current_->width} * current_->height, false);
    }
    const std::uint32_t offset = external - reg(kPicture + kBase);
    const std::uint32_t x = offset >> 19 >> 2;
    const std::uint32_t y = (offset & 0x7'FFFF) / reg(kPicture + kStride);
    if (x >= current_->width || y >= channel_rows()) {
        diag_.stop("vip", "a macroblock leaves for a place outside the picture");
        return;
    }
    const std::uint32_t slot = reg(kSlot);
    const std::uint32_t samples = kSlots + slot * kSlotSize + kSamples;
    const std::uint32_t number = y * current_->width + x;
    const auto coding = [this] {
        if (field())
            return kFields;
        return mbaff() ? kPairs : kFrames;
    }();
    const auto* const view =
        std::ranges::find_if(kSent, [&](const View& v) { return v.coding == coding && v.at == local; });
    if (view == std::end(kSent)) {
        diag_.stop("vip", "a macroblock leaves by a view that is not known");
        return;
    }
    if (filled_ != (slot << 16 | number)) {  // the firmware painted this one itself
        for (unsigned k = 0; k < (mbaff() ? 4 : 2) * kRows; k++) {
            const Place p = place(x, y, view->columns == 2, k / kRows);
            unpack(current_->picture, p.column, p.row + k % kRows, load(&ram_[samples + 16 * k]));
            unpack(current_->picture, p.column + 2, p.row + k % kRows, load(&ram_[samples + 16 * k + 8]));
        }
        decoded_[mbaff() ? 2 * number : number] = false;
        filled_ = slot << 16 | number;
    }
    const unsigned first = 4 * x + (field() ? reg(kPosition) >> 13 & 1 : view->first);
    const unsigned top = y * reg(kPicture + kStride) / 8;
    std::uint32_t at = local;
    for (unsigned n = 0; n < view->columns; n++) {
        for (int k = view->from; k < view->to; k++, at += 8) {
            if (y || k >= 0)
                store(&ram_[at], pack(current_->picture, first + n * (4 / view->columns), top + k));
        }
    }
}

}  // namespace vitaemu
