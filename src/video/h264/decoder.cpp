// The slice: each macroblock's neighbours, syntax, motion and samples, in that order. Nothing
// of the picture is written before a macroblock's syntax is known to be good.
#include <algorithm>
#include <bit>
#include <stdexcept>
#include <string>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

std::size_t last_one(const std::vector<std::uint8_t>& bytes) {
    for (std::size_t i = bytes.size(); i--;) {
        if (bytes[i])
            return i * 8 + 7 - static_cast<std::size_t>(std::countr_zero(bytes[i]));
    }
    return 0;
}

int intra_mode_of(const State& s, const MbInfo* m, int block) {
    if (!m || (s.set.constrained_intra && !(m->flags & kIntra)))
        return -1;
    return m->flags & kNxN ? m->modes[block] : 2;
}

// What the neighbours say, around the macroblock in the cache. A neighbour of the other kind
// (frame beside field) gives its vectors and indices in the current macroblock's units.
void surroundings(State& s) {
    Cache& c = s.cache;
    const MbInfo* b = s.top;
    for (int i = 0; i < 4; i++) {
        const Near a = s.left_of(i * 4, 16);
        const int block = (a.line / 4) * 4 + 3;
        c.nz[0][at(-1, i)] = a.mb ? a.mb->nz[block] : kNoBlock;
        c.nz[0][at(i, -1)] = b ? b->nz[12 + i] : kNoBlock;
        c.modes[at(-1, i)] = static_cast<std::int8_t>(intra_mode_of(s, a.mb, block));
        c.modes[at(i, -1)] = static_cast<std::int8_t>(intra_mode_of(s, b, 12 + i));
    }
    for (int plane = 1; plane < 3; plane++) {
        const int base = 16 + 4 * (plane - 1);
        for (int i = 0; i < 2; i++) {
            const Near a = s.left_of(i * 4, 8);
            c.nz[plane][at(-1, i)] = a.mb ? a.mb->nz[base + (a.line / 4) * 2 + 1] : kNoBlock;
            c.nz[plane][at(i, -1)] = b ? b->nz[base + 2 + i] : kNoBlock;
        }
    }
    if (s.set.type == SliceType::I)
        return;
    const auto take = [&](int list, int cell, const MbInfo* m, int block) {
        const int quarter = block / 8 * 2 + block % 4 / 2;
        int ref = m ? m->ref[list][quarter] : kNoPartition;
        int x = m ? m->mv[list][block][0] : 0;
        int y = m ? m->mv[list][block][1] : 0;
        int dx = m ? m->mvd[list][block][0] : 0;
        int dy = m ? m->mvd[list][block][1] : 0;
        const bool field = m && (m->flags & kFieldMb);
        c.refgt[list][cell] = ref > (field && !s.field_mb ? 1 : 0) && !(m->direct >> quarter & 1);
        if (m && field != s.field_mb) {
            if (s.field_mb) {
                y /= 2;  // toward zero
                dy >>= 1;
                ref = ref < 0 ? ref : ref * 2;
            } else {
                y *= 2;
                dy = std::min(dy * 2, 255);
                ref = ref < 0 ? ref : ref >> 1;
            }
        }
        c.ref[list][cell] = static_cast<std::int8_t>(ref);
        c.mv[list][cell][0] = static_cast<std::int16_t>(x);
        c.mv[list][cell][1] = static_cast<std::int16_t>(y);
        c.mvd[list][cell][0] = static_cast<std::uint8_t>(dx);
        c.mvd[list][cell][1] = static_cast<std::uint8_t>(dy);
    };
    for (int list = 0; list < 2; list++) {
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                const int cell = at(x, y);
                c.ref[list][cell] = kNoPartition;
                c.mv[list][cell][0] = c.mv[list][cell][1] = 0;
                c.mvd[list][cell][0] = c.mvd[list][cell][1] = 0;
                c.refgt[list][cell] = 0;
            }
            c.ref[list][at(4, y)] = kNoPartition;
        }
        for (int i = 0; i < 4; i++) {
            const Near a = s.left_of(i * 4, 16);
            take(list, at(-1, i), a.mb, (a.line / 4) * 4 + 3);
            take(list, at(i, -1), b, 12 + i);
        }
        // Above and left of a partition that begins at row 1 to 3 of the left edge.
        for (int i = 1; i < 4; i++) {
            const Near a = s.left_of(i * 4 - 1, 16);
            take(list, at(6, i - 1), a.mb, (a.line / 4) * 4 + 3);
        }
        take(list, at(4, -1), s.above(s.c), 12);
        const Near corner = s.corner(16);
        take(list, at(-1, -1), corner.mb, (corner.line / 4) * 4 + 3);
    }
}

void keep(State& s) {
    MbInfo& info = *s.mb_info;
    const Macroblock& mb = s.mb;
    const bool intra = info.flags & kIntra;
    for (int i = 0; i < 16; i++) {
        const int cell = at(i & 3, i >> 2);
        info.nz[i] = s.cache.nz[0][cell];
        info.modes[i] = s.cache.modes[cell];
        if (s.set.type != SliceType::I && !intra) {
            for (int list = 0; list < 2; list++) {
                info.mvd[list][i][0] = s.cache.mvd[list][cell][0];
                info.mvd[list][i][1] = s.cache.mvd[list][cell][1];
            }
        }
    }
    for (int plane = 1; plane < 3; plane++) {
        for (int i = 0; i < 4; i++)
            info.nz[16 + 4 * (plane - 1) + i] = s.cache.nz[plane][at(i & 1, i >> 1)];
    }
    info.qp = static_cast<std::uint8_t>(info.flags & kPcm ? 0 : s.qp);
    info.cbp = mb.cbp;
    info.coded = mb.dc_coded;
    info.chroma_mode = intra && !(info.flags & kPcm) ? mb.chroma_mode : 0;
    info.slice = s.number;

    MotionMb* motion = s.set.current->motion;
    if (!motion)
        return;
    // A field's macroblocks lie where the field macroblocks of a pair would.
    MotionMb& out = motion[s.set.field ? (s.mby * 2 + s.parity) * s.width + s.mbx : s.index];
    out.field = s.set.field ? 2 : s.field_mb;
    for (int i = 0; i < 16; i++) {
        const int quarter = i / 8 * 2 + i % 4 / 2;
        const int list = info.ref[0][quarter] >= 0 ? 0 : 1;
        out.mv[i][0] = intra ? 0 : info.mv[list][i][0];
        out.mv[i][1] = intra ? 0 : info.mv[list][i][1];
    }
    for (int q = 0; q < 4; q++) {
        const int list = info.ref[0][q] >= 0 ? 0 : 1;
        out.index[q] = intra ? -1 : info.ref[list][q];
        out.reference[q] = intra ? 0 : info.refid[list][q];
    }
}

void pcm(State& s) {
    const std::uint8_t* from = s.mb.pcm;
    for (int plane = 0; plane < 3; plane++) {
        const Plane& p = plane == 0 ? s.y : plane == 1 ? s.cb : s.cr;
        const int size = plane ? 8 : 16;
        for (int y = 0; y < size; y++, from += size) {
            std::memcpy(p.data + static_cast<std::ptrdiff_t>(s.mby * size + y) * p.stride + s.mbx * size, from,
                        static_cast<std::size_t>(size));
        }
    }
}

// The pair at (x, y) if this slice has decoded it; without pairs, the macroblock there.
Pair pair_at(const State& s, int x, int y) {
    Pair p;
    const int step = s.set.mbaff ? 2 : 1;
    if (x < 0 || y < 0 || x >= static_cast<int>(s.width) || y * step >= static_cast<int>(s.rows))
        return p;
    const MbInfo* m = &s.mbs[static_cast<std::size_t>(y * step) * s.width + static_cast<std::size_t>(x)];
    if (m->slice != s.number)
        return p;
    p.mb[0] = m;
    if (s.set.mbaff)
        p.mb[1] = m + s.width;
    return p;
}

// Makes macroblock `bottom` of the current pair the current one, a field macroblock or not.
void place(State& s, unsigned bottom, bool field) {
    const unsigned pair = s.set.mbaff ? s.address / 2 : s.address;
    const unsigned px = pair % s.width;
    const unsigned py = pair / s.width;
    const int x = static_cast<int>(px);
    const int y = static_cast<int>(py);
    s.bottom = bottom;
    s.field_mb = s.set.field || field;
    s.parity = s.set.field ? s.set.bottom : field ? bottom : 0;
    s.mbx = px;
    s.index = (s.set.mbaff ? py * 2 + bottom : py) * s.width + px;
    s.mby = s.set.mbaff && !field ? py * 2 + bottom : py;
    const Picture& p = *s.set.current;
    const bool one = s.field_mb;
    const auto view = [&](std::uint8_t* data, int stride) {
        return Plane{data + (one && s.parity ? stride : 0), one ? stride * 2 : stride};
    };
    s.y = view(p.luma, p.stride);
    s.cb = view(p.cb, p.chroma_stride);
    s.cr = view(p.cr, p.chroma_stride);
    s.a = pair_at(s, x - 1, y);
    s.b = pair_at(s, x, y - 1);
    s.c = pair_at(s, x + 1, y - 1);
    s.d = pair_at(s, x - 1, y - 1);
    s.mb_info = &s.mbs[s.index];
    s.mb_info->flags = static_cast<std::uint16_t>(s.field_mb ? kFieldMb : 0);
    s.left = s.left_of(0, 16).mb;
    s.top = s.above(s.b);
}

// Whether macroblocks may take their intra samples from their neighbours.
void intra_neighbours(State& s) {
    const auto usable = [&s](const MbInfo* m) { return m && (!s.set.constrained_intra || (m->flags & kIntra)); };
    if (s.set.mbaff && s.a.mb[0] && s.a.field() != s.field_mb) {
        const bool top = usable(s.a.mb[0]);
        const bool low = usable(s.a.mb[1]);
        s.use_left[0] = s.field_mb ? top : top && low;
        s.use_left[1] = s.field_mb ? low : top && low;
    } else {
        s.use_left[0] = s.use_left[1] = usable(s.left);
    }
    s.use_top = usable(s.top);
    s.use_top_left = usable(s.corner(16).mb);
    s.use_top_right = usable(s.above(s.c));
}

// An MBAFF pair that says nothing is a field pair if the one on its left is, else if the one
// above is.
bool inferred_field(State& s) {
    const unsigned pair = s.address / 2;
    const int x = static_cast<int>(pair % s.width);
    const int y = static_cast<int>(pair / s.width);
    const Pair a = pair_at(s, x - 1, y);
    const Pair b = pair_at(s, x, y - 1);
    return a.mb[0] ? a.field() : b.field();
}

// The top macroblock of an MBAFF pair is skipped: its pair is of the kind the bottom one says,
// read ahead, unless that is skipped too.
bool peek_field(State& s) {
    MbInfo& top = *s.mb_info;
    top.flags = static_cast<std::uint16_t>(kSkip | (s.field_mb ? kFieldMb : 0));
    top.slice = s.number;
    bool field = s.inferred_field;
    if (s.set.cabac) {
        const Cabac kept = s.cabac;
        place(s, 1, s.inferred_field);
        if (!cabac_skip_flag(s))
            field = cabac_field_flag(s);
        s.cabac = kept;
    } else if (s.skips == 1 && s.bits.position() < s.stop) {
        StreamBits ahead = s.bits;
        field = ahead.read(1);
    }
    top.slice = 0;
    return field;
}

// The next macroblock; true if the slice ends with it.
bool decode(State& s) {
    const bool mbaff = s.set.mbaff;
    const unsigned bottom = mbaff ? s.address & 1 : 0;
    if (mbaff && !bottom) {
        s.pair_field = s.inferred_field = inferred_field(s);
        s.top_skipped = false;
    }
    // A bottom macroblock's skip flag after a skipped top one is read as the pair was taken
    // to be before that flag.
    const bool field = mbaff && (bottom && s.top_skipped ? s.inferred_field : s.pair_field);
    const unsigned pair = mbaff ? s.address / 2 : s.address;
    s.mbs[(mbaff ? pair / s.width * 2 + bottom : pair / s.width) * s.width + pair % s.width] = MbInfo{};
    place(s, bottom, field);

    Macroblock& mb = s.mb;
    mb.skip = false;
    bool ends = false;
    if (s.set.type != SliceType::I) {
        if (s.set.cabac) {
            mb.skip = cabac_skip_flag(s);
        } else {
            if (s.skips < 0) {
                const std::uint32_t run = s.bits.ue();
                if (run > s.width * s.rows - s.address)
                    throw BrokenStream{};
                s.skips = static_cast<int>(run);
            }
            mb.skip = s.skips > 0;
        }
    }
    if (mbaff) {
        if (!mb.skip && (!bottom || s.top_skipped)) {
            s.pair_field = s.set.cabac ? cabac_field_flag(s) : s.bits.read(1) != 0;
            place(s, bottom, s.pair_field);
        } else if (mb.skip && !bottom) {
            const bool found = peek_field(s);
            s.top_skipped = true;
            s.pair_field = found;
            place(s, 0, found);
        } else if (mb.skip && s.field_mb != s.pair_field) {
            place(s, 1, s.pair_field);
        }
    }
    MbInfo& info = *s.mb_info;
    intra_neighbours(s);
    surroundings(s);

    if (mb.skip) {
        const bool b = s.set.type == SliceType::B;
        mb.kind = b ? Macroblock::kB : Macroblock::kP;
        mb.cbp = 0;
        mb.t8x8 = false;
        mb.dc_coded = 0;
        info.flags |= static_cast<std::uint16_t>(kSkip | (b ? kDirect16 : 0));
        info.direct = b ? 15 : 0;
        s.qp_changed = false;
        for (int i = 0; i < 16; i++)
            s.cache.nz[0][at(i & 3, i >> 2)] = 0;
        for (int i = 0; i < 4; i++)
            s.cache.nz[1][at(i & 1, i >> 1)] = s.cache.nz[2][at(i & 1, i >> 1)] = 0;
        if (!s.set.cabac)
            s.skips--;
    } else if (s.set.cabac) {
        parse_cabac(s);
    } else {
        parse_cavlc(s);
        s.skips = -1;
    }
    if (s.set.cabac) {
        ends = (!mbaff || bottom) && s.cabac.terminate();  // no flag between a pair's two
        if (s.cabac.position() > s.rbsp.size() * 8)
            throw BrokenStream{};
    } else {
        ends = s.skips <= 0 && s.bits.position() >= s.stop;
    }

    if (info.flags & kIntra) {
        for (auto& list : info.ref) {
            for (int q = 0; q < 4; q++)
                list[q] = kNoReference;
        }
    } else {
        predict_motion(s);
    }
    if (info.flags & kPcm) {
        pcm(s);
    } else if (info.flags & kIntra) {
        reconstruct_intra(s);
    } else {
        predict_inter(s);
        if (mb.cbp & 15)
            add_inter_residual(s);
        add_chroma_residual(s);
    }
    keep(s);
    return ends;
}

void require(bool good, const char* what) {
    if (!good)
        throw std::invalid_argument(std::string("H.264 slice: ") + what);
}

}  // namespace

Decoder::Decoder() : s_(std::make_unique<State>()) {}
Decoder::~Decoder() = default;
Decoder::Decoder(const Decoder& other) : s_(std::make_unique<State>(*other.s_)) { s_->cabac.rebase(s_->rbsp.data()); }
Decoder& Decoder::operator=(const Decoder& other) {
    *s_ = *other.s_;
    s_->cabac.rebase(s_->rbsp.data());
    return *this;
}

void Decoder::begin_picture() {
    s_->first_number = s_->number + 1;
    s_->done = true;
}

void Decoder::begin_slice(const SliceSetup& setup, const SliceData& data) {
    State& s = *s_;
    s.done = true;
    require(!(setup.field && setup.mbaff), "a field picture has no macroblock pairs");
    require(!(setup.field || setup.mbaff) || !(setup.height & 1), "an interlaced frame of an odd height");
    require(setup.width && setup.height && setup.width <= 1055 && setup.height <= 1055, "no such picture size");
    require(setup.current && setup.current->luma && setup.current->cb && setup.current->cr,
            "no picture to decode into");
    const unsigned rows = setup.field ? setup.height / 2 : setup.height;
    const unsigned first = setup.first_macroblock * (setup.mbaff ? 2 : 1);
    require(first < setup.width * rows, "the first macroblock is outside the picture");
    const unsigned most = setup.mbaff ? 16 : 32;
    require(setup.references[0] <= most && setup.references[1] <= most, "too many references");
    require(setup.qp >= 0 && setup.qp <= 51 && setup.cabac_init_idc <= 2, "QP or cabac_init_idc out of range");

    s.set = setup;
    s.number++;
    if (s.width != setup.width || s.mbs.size() != static_cast<std::size_t>(setup.width) * setup.height) {
        s.mbs.assign(static_cast<std::size_t>(setup.width) * setup.height, MbInfo{});
        s.first_number = s.number;
    }
    s.width = setup.width;
    s.height = setup.height;
    s.rows = rows;

    s.rbsp.clear();
    if (data.escaped) {
        unsigned zeros = 0;
        for (std::uint8_t b : data.bytes) {
            if (zeros >= 2 && b == 3) {
                zeros = 0;
                continue;
            }
            zeros = b ? 0 : zeros + 1;
            s.rbsp.push_back(b);
        }
    } else {
        s.rbsp.assign(data.bytes.begin(), data.bytes.end());
    }
    s.stop = last_one(s.rbsp);

    for (int list = 0; list < 2; list++) {
        for (unsigned i = 0; i < 32; i++) {
            Ref& r = s.refs[list][i];
            const Reference& ref = setup.list[list][i];
            r = {};
            if (i >= setup.references[list] || !ref.picture ||
                list >= (setup.type == SliceType::B   ? 2
                         : setup.type == SliceType::P ? 1
                                                      : 0))
                continue;
            const Picture& p = *ref.picture;
            const std::uint8_t structure = setup.field ? ref.structure : static_cast<std::uint8_t>(kFrame);
            require(structure == kTop || structure == kBottom || !setup.field, "a field's list names frames");
            r = {&p, structure, p.id * 4 + structure,
                 structure == kTop      ? p.top_order
                 : structure == kBottom ? p.bottom_order
                                        : std::min(p.top_order, p.bottom_order)};
        }
    }
    prepare_scales(s);
    if (setup.type == SliceType::B) {
        prepare_weights(s);
        prepare_direct(s);
    }

    s.qp = setup.qp;
    s.qp_changed = false;
    s.skips = -1;
    s.first_address = s.address = first;
    s.good = s.copied = 0;
    s.broken = false;
    s.done = false;
    if (setup.cabac) {
        s.cabac.contexts(setup.type == SliceType::I ? 0 : setup.cabac_init_idc + 1, setup.qp);
        s.cabac.start(s.rbsp.data(), s.rbsp.size(), (data.first_bit + 7) / 8);
    } else {
        s.bits = StreamBits(s.rbsp, false);
        if (data.first_bit > s.rbsp.size() * 8) {
            s.done = s.broken = true;
        } else {
            s.bits.skip(data.first_bit);
        }
    }
}

bool Decoder::macroblock() {
    State& s = *s_;
    if (s.done)
        return false;
    try {
        s.fetched = {};
        const bool ends = decode(s);
        s.address++;
        s.good++;
        if (ends) {
            s.done = true;
        } else if (s.address >= s.width * s.rows) {  // the data goes on, the picture does not
            s.done = s.broken = true;
        }
    } catch (const BrokenStream&) {
        *s.mb_info = MbInfo{};
        s.done = s.broken = true;
        return false;
    }
    return true;
}

SliceResult Decoder::decode_slice() {
    while (macroblock()) {
    }
    return {s_->good, s_->broken};
}

namespace {

// Where the macroblock of an address lies in the frame's (or the field's) grid.
void place_of(const State& s, unsigned address, unsigned& x, unsigned& y) {
    const unsigned pair = s.set.mbaff ? address / 2 : address;
    x = pair % s.width;
    y = s.set.mbaff ? pair / s.width * 2 + (address & 1) : pair / s.width;
}

// The planes of a picture as the slice sees it: of a field picture, its field.
void views(const State& s, const Picture& p, Plane (&planes)[3]) {
    const bool field = s.set.field;
    const auto view = [&](std::uint8_t* data, int stride) {
        return Plane{data + (field && s.set.bottom ? stride : 0), field ? stride * 2 : stride};
    };
    planes[0] = view(p.luma, p.stride);
    planes[1] = view(p.cb, p.chroma_stride);
    planes[2] = view(p.cr, p.chroma_stride);
}

}  // namespace

void Decoder::deblock() {
    State& s = *s_;
    if (s.set.disable_deblocking == 1)
        return;
    const SliceInfo slice{static_cast<std::uint8_t>(s.set.disable_deblocking), s.set.alpha_offset, s.set.beta_offset};
    Plane planes[3];
    views(s, *s.set.current, planes);
    for (unsigned a = s.first_address; a < s.first_address + s.good; a++) {
        unsigned x;
        unsigned y;
        place_of(s, a, x, y);
        deblock_macroblock(s, planes, x, y, slice);
    }
}

void Decoder::deblock_into(Picture& out) {
    State& s = *s_;
    const SliceInfo slice{static_cast<std::uint8_t>(s.set.disable_deblocking), s.set.alpha_offset, s.set.beta_offset};
    Plane from[3];
    Plane to[3];
    views(s, *s.set.current, from);
    views(s, out, to);
    for (; s.copied < s.good; s.copied++) {
        unsigned x;
        unsigned y;
        place_of(s, s.first_address + s.copied, x, y);
        // A field macroblock of a pair has every other row of the pair's.
        const bool field = s.set.mbaff && (s.mbs[y * s.width + x].flags & kFieldMb);
        for (int plane = 0; plane < 3; plane++) {
            const std::size_t size = plane ? 8 : 16;
            std::size_t row = (field ? (y & ~1u) : y) * size + (field ? y & 1 : 0);
            for (std::size_t i = 0; i < size; i++, row += field ? 2 : 1) {
                std::memcpy(to[plane].data + row * to[plane].stride + x * size,
                            from[plane].data + row * from[plane].stride + x * size, size);
            }
        }
        if (slice.disable != 1)
            deblock_macroblock(s, to, x, y, slice);
    }
}

unsigned Decoder::decoded() const { return s_->good; }
bool Decoder::ended() const { return s_->done && !s_->broken; }
bool Decoder::fault() const { return s_->broken; }
unsigned Decoder::next_address() const { return s_->address; }
int Decoder::qp() const { return s_->qp; }
Decoder::Fetched Decoder::fetched() const { return s_->fetched; }
std::size_t Decoder::bit_position() const { return s_->set.cabac ? s_->cabac.position() : s_->bits.position(); }

void Decoder::set_data(std::span<const std::uint8_t> bytes) {
    State& s = *s_;
    const std::size_t position = bit_position();
    s.rbsp.assign(bytes.begin(), bytes.end());
    s.stop = last_one(s.rbsp);
    if (s.set.cabac) {
        s.cabac.move(s.rbsp.data(), s.rbsp.size());
    } else {
        s.bits = StreamBits(s.rbsp, false);
        s.bits.skip(std::min(position, s.rbsp.size() * 8));
    }
}

}  // namespace vitaemu::h264
