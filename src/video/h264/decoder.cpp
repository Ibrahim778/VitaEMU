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
    for (std::size_t i = bytes.size(); i--;)
        if (bytes[i])
            return i * 8 + 7 - static_cast<std::size_t>(std::countr_zero(bytes[i]));
    return 0;
}

int intra_mode_of(const State& s, const MbInfo* m, int block) {
    if (!m || (s.set.constrained_intra && !(m->flags & kIntra)))
        return -1;
    return m->flags & kNxN ? m->modes[block] : 2;
}

// What the neighbours say, around the macroblock in the cache.
void surroundings(State& s) {
    Cache& c = s.cache;
    const MbInfo *a = s.left, *b = s.top;
    for (int i = 0; i < 4; i++) {
        c.nz[0][at(-1, i)] = a ? a->nz[i * 4 + 3] : kNoBlock;
        c.nz[0][at(i, -1)] = b ? b->nz[12 + i] : kNoBlock;
        c.modes[at(-1, i)] = static_cast<std::int8_t>(intra_mode_of(s, a, i * 4 + 3));
        c.modes[at(i, -1)] = static_cast<std::int8_t>(intra_mode_of(s, b, 12 + i));
    }
    for (int plane = 1; plane < 3; plane++) {
        const int base = 16 + 4 * (plane - 1);
        for (int i = 0; i < 2; i++) {
            c.nz[plane][at(-1, i)] = a ? a->nz[base + i * 2 + 1] : kNoBlock;
            c.nz[plane][at(i, -1)] = b ? b->nz[base + 2 + i] : kNoBlock;
        }
    }
    if (s.set.type == SliceType::I)
        return;
    const auto take = [&c](int list, int cell, const MbInfo* m, int block) {
        const int quarter = block / 8 * 2 + block % 4 / 2;
        const int ref = m ? m->ref[list][quarter] : kNoPartition;
        c.ref[list][cell] = static_cast<std::int8_t>(ref);
        c.mv[list][cell][0] = m ? m->mv[list][block][0] : 0;
        c.mv[list][cell][1] = m ? m->mv[list][block][1] : 0;
        c.mvd[list][cell][0] = m ? m->mvd[list][block][0] : 0;
        c.mvd[list][cell][1] = m ? m->mvd[list][block][1] : 0;
        c.refgt[list][cell] = ref > 0 && !(m->direct >> quarter & 1);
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
            take(list, at(-1, i), a, i * 4 + 3);
            take(list, at(i, -1), b, 12 + i);
        }
        take(list, at(4, -1), s.top_right, 12);
        take(list, at(-1, -1), s.top_left, 15);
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
    for (int plane = 1; plane < 3; plane++)
        for (int i = 0; i < 4; i++)
            info.nz[16 + 4 * (plane - 1) + i] = s.cache.nz[plane][at(i & 1, i >> 1)];
    info.qp = static_cast<std::uint8_t>(info.flags & kPcm ? 0 : s.qp);
    info.cbp = mb.cbp;
    info.coded = mb.dc_coded;
    info.chroma_mode = intra && !(info.flags & kPcm) ? mb.chroma_mode : 0;
    info.slice = s.number;

    MotionMb* motion = s.set.current->motion;
    if (!motion)
        return;
    MotionMb& out = motion[s.mb_index()];
    out.field = 0;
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
        for (int y = 0; y < size; y++, from += size)
            std::memcpy(p.data + static_cast<std::ptrdiff_t>(s.mby * size + y) * p.stride + s.mbx * size, from,
                        static_cast<std::size_t>(size));
    }
}

// The next macroblock; true if the slice ends with it.
bool decode(State& s) {
    s.mbx = s.address % s.width;
    s.mby = s.address / s.width;
    const int x = static_cast<int>(s.mbx), y = static_cast<int>(s.mby);
    s.left = s.available(x - 1, y);
    s.top = s.available(x, y - 1);
    s.top_right = s.available(x + 1, y - 1);
    s.top_left = s.available(x - 1, y - 1);
    s.mb_info = &s.mbs[s.mb_index()];
    MbInfo& info = *s.mb_info;
    info = MbInfo{};
    const auto usable = [&s](const MbInfo* m) { return m && (!s.set.constrained_intra || (m->flags & kIntra)); };
    s.use_left = usable(s.left);
    s.use_top = usable(s.top);
    s.use_top_left = usable(s.top_left);
    s.use_top_right = usable(s.top_right);
    surroundings(s);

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
    if (mb.skip) {
        const bool b = s.set.type == SliceType::B;
        mb.kind = b ? Macroblock::kB : Macroblock::kP;
        mb.cbp = 0;
        mb.t8x8 = false;
        mb.dc_coded = 0;
        info.flags = static_cast<std::uint16_t>(kSkip | (b ? kDirect16 : 0));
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
        ends = s.cabac.terminate();
        if (s.cabac.position() > s.rbsp.size() * 8)
            throw BrokenStream{};
    } else {
        ends = s.skips <= 0 && s.bits.position() >= s.stop;
    }

    if (info.flags & kIntra) {
        for (int list = 0; list < 2; list++)
            for (int q = 0; q < 4; q++)
                info.ref[list][q] = kNoReference;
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
    require(!setup.field, "field pictures are not decoded yet");
    require(!setup.mbaff, "macroblock adaptive frame and field coding is not decoded yet");
    // The starting states of the 8x8 residual's contexts for this cabac_init_idc disagree with
    // Windows' decoder and have not been worked out: no picture rather than a wrong one.
    require(!(setup.cabac && setup.transform_8x8 && setup.type != SliceType::I && setup.cabac_init_idc == 1),
            "cabac_init_idc 1 with the 8x8 transform is not decoded yet");
    require(setup.width && setup.height && setup.width <= 1055 && setup.height <= 1055, "no such picture size");
    require(setup.current && setup.current->luma && setup.current->cb && setup.current->cr, "no picture to decode into");
    require(setup.first_macroblock < setup.width * setup.height, "the first macroblock is outside the picture");
    require(setup.references[0] <= 32 && setup.references[1] <= 32, "too many references");
    require(setup.qp >= 0 && setup.qp <= 51 && setup.cabac_init_idc <= 2, "QP or cabac_init_idc out of range");

    s.set = setup;
    s.number++;
    if (s.width != setup.width || s.mbs.size() != static_cast<std::size_t>(setup.width) * setup.height) {
        s.mbs.assign(static_cast<std::size_t>(setup.width) * setup.height, MbInfo{});
        s.first_number = s.number;
    }
    s.width = setup.width;
    s.rows = setup.height;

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

    Picture& current = *setup.current;
    s.y = {current.luma, current.stride};
    s.cb = {current.cb, current.chroma_stride};
    s.cr = {current.cr, current.chroma_stride};
    for (int list = 0; list < 2; list++)
        for (unsigned i = 0; i < 32; i++) {
            RefPlanes& r = s.refs[list][i];
            const Reference& ref = setup.list[list][i];
            r = {};
            if (i >= setup.references[list] || !ref.picture ||
                list >= (setup.type == SliceType::B ? 2 : setup.type == SliceType::P ? 1 : 0))
                continue;
            const Picture& p = *ref.picture;
            r = {&p, {p.luma, p.stride}, {p.cb, p.chroma_stride}, {p.cr, p.chroma_stride}, p.id * 4 + kFrame,
                 std::min(p.top_order, p.bottom_order)};
        }
    prepare_scales(s);
    if (setup.type == SliceType::B) {
        prepare_weights(s);
        prepare_direct(s);
    }

    s.qp = setup.qp;
    s.qp_changed = false;
    s.skips = -1;
    s.first_address = s.address = setup.first_macroblock;
    s.good = s.copied = 0;
    s.broken = false;
    s.done = false;
    if (setup.cabac) {
        s.cabac.contexts(setup.type == SliceType::I ? 0 : setup.cabac_init_idc + 1, setup.qp);
        s.cabac.start(s.rbsp.data(), s.rbsp.size(), (data.first_bit + 7) / 8);
    } else {
        s.bits = StreamBits(s.rbsp, false);
        if (data.first_bit > s.rbsp.size() * 8)
            s.done = s.broken = true;
        else
            s.bits.skip(data.first_bit);
    }
}

bool Decoder::macroblock() {
    State& s = *s_;
    if (s.done)
        return false;
    try {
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

void Decoder::deblock() {
    State& s = *s_;
    if (s.set.disable_deblocking == 1)
        return;
    const SliceInfo slice{static_cast<std::uint8_t>(s.set.disable_deblocking), s.set.alpha_offset, s.set.beta_offset};
    const Plane planes[3] = {s.y, s.cb, s.cr};
    for (unsigned a = s.first_address; a < s.first_address + s.good; a++)
        deblock_macroblock(s, planes, a % s.width, a / s.width, slice);
}

void Decoder::deblock_into(Picture& out) {
    State& s = *s_;
    const SliceInfo slice{static_cast<std::uint8_t>(s.set.disable_deblocking), s.set.alpha_offset, s.set.beta_offset};
    const Plane from[3] = {s.y, s.cb, s.cr};
    const Plane to[3] = {{out.luma, out.stride}, {out.cb, out.chroma_stride}, {out.cr, out.chroma_stride}};
    for (; s.copied < s.good; s.copied++) {
        const unsigned a = s.first_address + s.copied, x = a % s.width, y = a / s.width;
        for (int plane = 0; plane < 3; plane++) {
            const std::size_t size = plane ? 8 : 16;
            for (std::size_t row = y * size; row < (y + 1) * size; row++)
                std::memcpy(to[plane].data + row * to[plane].stride + x * size,
                            from[plane].data + row * from[plane].stride + x * size, size);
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
