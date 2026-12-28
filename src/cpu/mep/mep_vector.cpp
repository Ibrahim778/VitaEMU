#include "cpu/mep/mep_vector.h"

#include <bit>
#include <stdexcept>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace vitaemu {
using x64::rax, x64::rcx, x64::rdx;
using x64::Xmm, x64::If, x64::Alu, x64::Shift;
using x64::xmm0;

namespace {
// The PC's instructions, all with the prefix 66.
enum : std::uint32_t {
    paddb = 0x0FFC,
    paddw = 0x0FFD,
    paddd = 0x0FFE,
    paddq = 0x0FD4,
    psubb = 0x0FF8,
    psubw = 0x0FF9,
    psubd = 0x0FFA,
    psubq = 0x0FFB,
    paddsw = 0x0FED,
    psubsw = 0x0FE9,
    psubusb = 0x0FD8,
    pand = 0x0FDB,
    pandn = 0x0FDF,
    por = 0x0FEB,
    pxor = 0x0FEF,
    pavgb = 0x0FE0,
    pavgw = 0x0FE3,
    phaddw = 0x0F3801,
    phaddd = 0x0F3802,
    pmaddubsw = 0x0F3804,
    pmaxub = 0x0FDE,
    pminub = 0x0FDA,
    pmaxsw = 0x0FEE,
    pminsw = 0x0FEA,
    pmaxsb = 0x0F383C,
    pminsb = 0x0F3838,
    pmaxud = 0x0F383F,
    pminud = 0x0F383B,
    pmaxsd = 0x0F383D,
    pminsd = 0x0F3839,
    pcmpeqb = 0x0F74,
    pcmpeqw = 0x0F75,
    pcmpeqd = 0x0F76,
    pcmpeqq = 0x0F3829,
    pcmpgtb = 0x0F64,
    pcmpgtw = 0x0F65,
    pcmpgtd = 0x0F66,
    punpcklbw = 0x0F60,
    punpcklwd = 0x0F61,
    punpckldq = 0x0F62,
    punpcklqdq = 0x0F6C,
    punpckhwd = 0x0F69,
    packsswb = 0x0F63,
    packuswb = 0x0F67,
    packssdw = 0x0F6B,
    packusdw = 0x0F382B,
    pshufb = 0x0F3800,
    pshufd = 0x0F70,
    pabsb = 0x0F381C,
    pabsw = 0x0F381D,
    pabsd = 0x0F381E,
    pmovsxbw = 0x0F3820,
    pmovsxwd = 0x0F3823,
    pmovsxdq = 0x0F3825,
    pmovzxbw = 0x0F3830,
    pmovzxwd = 0x0F3833,
    pmullw = 0x0FD5,
    pmulhw = 0x0FE5,
    pmulld = 0x0F3840,
    pmuldq = 0x0F3828,
    pmuludq = 0x0FF4,
    psrlw = 0x0FD1,
    psrld = 0x0FD2,
    psrlq = 0x0FD3,
    psraw = 0x0FE1,
    psrad = 0x0FE2,
    psllw = 0x0FF1,
    pslld = 0x0FF2,
    psllq = 0x0FF3,
};
// Shifts by a number: the group, and which of it.
constexpr std::uint8_t kWords = 0x71, kDoubles = 0x72, kQuads = 0x73;
constexpr unsigned kRight = 2, kRightSigned = 4, kLeft = 6, kBytesRight = 3;

// What widens a register for an operation of this type: bytes without or with a sign, or halfwords.
constexpr std::uint32_t widening(unsigned type) {
    if (type == 0)
        return pmovzxbw;
    return type == 1 ? pmovsxbw : pmovsxwd;
}
// The one of the three that a shift's kind takes: 0 right, 1 right signed, 2 left.
template <class T>
constexpr T by_kind(unsigned kind, T right, T right_signed, T left) {
    if (kind == 0)
        return right;
    return kind == 1 ? right_signed : left;
}
}  // namespace

bool VectorWriter::possible() {
#ifdef _MSC_VER
    static const bool there = [] {
        int r[4];
        __cpuid(r, 1);
        return (r[2] >> 9 & 1) && (r[2] >> 19 & 1);  // SSSE3 and SSE4.1
    }();
    return there;
#elif defined(__aarch64__)
    return true;
#else
    return false;
#endif
}

Xmm VectorWriter::fresh() {
    const auto n = static_cast<unsigned>(std::countr_one(busy_));
    if (n >= 16)
        throw std::logic_error("VectorWriter: out of registers");
    busy_ |= static_cast<std::uint16_t>(1u << n);
    return static_cast<Xmm>(n);
}
void VectorWriter::only(std::initializer_list<Xmm> needed) {
    busy_ = 0;
    for (unsigned n = 0; n < waiting_count_; n++)
        busy_ |= static_cast<std::uint16_t>(1u << waiting_[n].value);
    for (Xmm x : needed)
        busy_ |= static_cast<std::uint16_t>(1u << x);
}
Xmm VectorWriter::copy(Xmm x) {
    const Xmm r = fresh();
    e_.copy(r, x);
    return r;
}
Xmm VectorWriter::read(unsigned n) {
    const Xmm r = fresh();
    e_.load64(r, reg(n));
    return r;
}
Xmm VectorWriter::zero() {
    const Xmm r = fresh();
    op(pxor, r, r);
    return r;
}
Xmm VectorWriter::ones() {
    const Xmm r = fresh();
    op(pcmpeqd, r, r);
    return r;
}
Xmm VectorWriter::every(std::uint32_t v) {
    const Xmm r = fresh();
    e_.mov(rax, v);
    e_.mov(r, rax);
    op(pshufd, r, r, 0);
    return r;
}
Xmm VectorWriter::constant(std::uint64_t v) {
    const Xmm r = fresh();
    e_.mov64(rax, v);
    e_.mov64(r, rax);
    return r;
}
Xmm VectorWriter::wide(std::uint32_t code, Xmm x, bool upper) {
    const Xmm r = fresh();
    if (upper) {
        op(pshufd, r, x, 0x55 | 0xF0);  // the second word first
        op(code, r, r);
    } else {
        op(code, r, x);
    }
    return r;
}
void VectorWriter::choose(Xmm to, Xmm other, Xmm mask) {
    // to ^ ((to ^ other) & mask)
    const Xmm t = copy(to);
    op(pxor, t, other);
    op(pand, t, mask);
    op(pxor, to, t);
}

bool VectorWriter::changes_flags() const {
    for (unsigned n = 0; n < waiting_count_; n++) {
        if (waiting_[n].what == What::Control && waiting_[n].number == Ivc2::kCc)
            return true;
    }
    return false;
}

void VectorWriter::commit() {
    for (unsigned n = 0; n < waiting_count_; n++) {
        const Waiting& w = waiting_[n];
        switch (w.what) {
        case What::Register: e_.store64(reg(w.number), w.value); break;
        case What::Control: e_.vector(0x66, 0x0F7E, w.value, control(w.number)); break;  // movd
        case What::Add:
            e_.mov(rax, w.value);
            e_.alu(Alu::Or, control(w.number), rax);
            break;
        case What::Four: e_.store128(control(w.number), w.value); break;
        }
    }
    forget();
}

// ---- accumulators

Xmm VectorWriter::acc(unsigned four) {
    const Xmm r = fresh();
    e_.load128(r, control(acc() + 4 * four));
    return r;
}

void VectorWriter::overflowed(unsigned four, Xmm mask) {
    e_.signs32(rax, mask);
    if (four)
        e_.shift(Shift::Shl, rax, 4);
    const Xmm bits = fresh();
    e_.mov(bits, rax);
    wait(What::Add, first_ ? Ivc2::kCofa0 : Ivc2::kCofa1, bits);
}

void VectorWriter::put(unsigned four, Xmm v, bool accumulate) {
    if (accumulate) {
        // Overflow: the sum's sign is neither's.
        const Xmm before = acc(four);
        const Xmm sum = copy(before);
        op(paddd, sum, v);
        op(pxor, before, sum);
        op(pxor, v, sum);
        op(pand, before, v);
        overflowed(four, before);
        v = sum;
    }
    wait(What::Four, acc() + 4 * four, v);
}

void VectorWriter::put_words(unsigned type, Xmm words, bool with_sign, bool accumulate) {
    const std::uint32_t code = with_sign ? pmovsxwd : pmovzxwd;
    if (type >= 2) {
        put(type == 2 ? 1 : 0, wide(code, words, false), accumulate);
        return;
    }
    const Xmm low = wide(code, words, false);
    const Xmm high = fresh();
    op(pshufd, high, words, 0xEE);
    op(code, high, high);
    only({low, high});
    put(0, low, accumulate);
    only({high});
    put(1, high, accumulate);
}

// Elements times a number, or the halfwords of q as they are.
bool VectorWriter::scaled(unsigned type, Xmm q, std::int32_t by, bool accumulate) {
    if (type < 2) {
        const Xmm words = wide(type ? pmovsxbw : pmovzxbw, q, false);
        if (by != 1)
            op(pmullw, words, every(static_cast<std::uint32_t>(by & 0xFFFF) * 0x10001u));  // 255 * -128 still fits
        put_words(type, words, true, accumulate);
        return true;
    }
    const Xmm words = wide(pmovsxwd, q, false);
    if (by != 1)
        op(pmulld, words, every(static_cast<std::uint32_t>(by)));
    put(type == 2 ? 1 : 0, words, accumulate);
    return true;
}

bool VectorWriter::into_accumulators(unsigned which, unsigned qn, unsigned pn) {
    if (which < 0x18) {
        const unsigned type = which & 3;
        const unsigned kind = which >> 3;
        const bool bytes = type < 2;
        const std::uint32_t widen = widening(type);
        const Xmm q = wide(widen, read(qn), false);
        const Xmm p = wide(widen, read(pn), false);
        std::uint32_t code = bytes ? psubw : psubd;
        if (kind == 0)
            code = bytes ? paddw : paddd;
        op(code, q, p);
        if (kind == 2)
            op(bytes ? pabsw : pabsd, q, q);
        if (bytes) {
            put_words(type, q, true, which & 4);
        } else {
            put(type == 2 ? 1 : 0, q, which & 4);
        }
        return true;
    }
    if (which == 0x1B) {
        wait(What::Four, acc() + 4, wide(pmovsxwd, read(qn), false));
        wait(What::Four, acc(), wide(pmovsxwd, read(pn), false));
        return true;
    }
    if (which == 0x1C || which == 0x1D) {
        const Xmm both = read(pn);
        op(punpcklqdq, both, read(qn));
        wait(What::Four, acc() + (which == 0x1C ? 4 : 0), both);
        return true;
    }
    return false;
}

bool VectorWriter::from_accumulators(unsigned qn, unsigned p, unsigned o) {
    if (p >= 0x18) {
        const unsigned kind = p & 3;  // 0 right, 1 right signed, 2 left
        const std::uint32_t code = by_kind(kind, psrld, psrad, pslld);
        const unsigned number = by_kind(kind, kRight, kRightSigned, kLeft);
        const Xmm low = acc(0u);
        const Xmm high = acc(1u);
        if (p < 0x1B) {
            const Xmm by = read(qn);
            op(pand, by, constant(31));
            op(code, low, by);
            op(code, high, by);
        } else {
            e_.vector_shift(kDoubles, number, low, static_cast<std::uint8_t>(o));
            e_.vector_shift(kDoubles, number, high, static_cast<std::uint8_t>(o));
        }
        wait(What::Four, acc(), low);
        wait(What::Four, acc() + 4, high);
        return true;
    }
    const auto pair = [&](unsigned at) {
        const Xmm r = fresh();
        e_.load64(r, control(acc() + at));
        result(o, r);
        return true;
    };
    switch (p) {
    case 0x01: {
        const Xmm low = acc(0u);
        const Xmm high = acc(1u);
        const Xmm mask = every(0xFF);
        op(pand, low, mask);
        op(pand, high, mask);
        op(packssdw, low, high);
        op(packuswb, low, low);
        result(o, low);
        return true;
    }
    case 0x02:
    case 0x03: {
        const Xmm four = acc(p == 2 ? 1u : 0u);
        e_.vector_shift(kDoubles, kLeft, four, 16);
        e_.vector_shift(kDoubles, kRightSigned, four, 16);
        op(packssdw, four, four);
        result(o, four);
        return true;
    }
    case 0x04: return pair(6);
    case 0x05: return pair(4);
    case 0x06: return pair(2);
    case 0x07: return pair(0);
    case 0x08:
    case 0x09: {
        const Xmm low = acc(0u);
        op(packssdw, low, acc(1u));
        op(p == 8 ? packuswb : packsswb, low, low);
        result(o, low);
        return true;
    }
    case 0x0A:
    case 0x0B: {
        const Xmm four = acc(p == 0x0A ? 1u : 0u);
        op(packssdw, four, four);
        result(o, four);
        return true;
    }
    case 0x0C:
    case 0x0D: {
        const unsigned base = acc() + (p == 0x0C ? 4 : 0);
        Xmm words[2];
        for (unsigned i = 0; i < 2; i++) {
            e_.load64(rax, control(base + 2 * i));
            e_.sign32(rcx, rax);
            e_.mov64(rdx, rax);
            e_.shift64(Shift::Sar, rdx, 63);
            e_.alu(Alu::Xor, rdx, 0x7FFFFFFFu);
            e_.alu64(Alu::Cmp, rcx, rax);
            e_.move_if(If::NotEqual, rcx, rdx);
            words[i] = fresh();
            e_.mov(words[i], rcx);
        }
        op(punpckldq, words[0], words[1]);
        result(o, words[0]);
        return true;
    }
    case 0x0E:
    case 0x0F: {
        const Xmm four = acc(p == 0x0E ? 1u : 0u);
        op(pshufd, four, four, 0x0D);
        result(o, four);
        return true;
    }
    case 0x10:
    case 0x11:
    case 0x12: {
        const unsigned mine = acc();
        const unsigned other = first_ ? Ivc2::kAcc1 : Ivc2::kAcc0;
        Xmm here[2];
        Xmm there[2];
        for (unsigned i = 0; i < 2; i++) {
            there[i] = fresh();
            e_.load128(there[i], control(other + 4 * i));
            if (p != 0x11)
                here[i] = acc(i);
            if (p == 0x10)
                op(paddd, there[i], here[i]);
        }
        for (unsigned i = 0; i < 2; i++) {
            wait(What::Four, mine + 4 * i, there[i]);
            if (p == 0x12)
                wait(What::Four, other + 4 * i, here[i]);
        }
        return true;
    }
    default: return false;
    }
}

bool VectorWriter::products(unsigned kind, unsigned which, unsigned qn, unsigned pn) {
    const unsigned type = which & 3;
    const Xmm q = read(qn);
    const Xmm p = read(pn);
    // Two of halfwords each to four words.
    const auto halfwords = [&] {
        const Xmm high = copy(q);
        op(pmulhw, high, p);
        op(pmullw, q, p);
        op(punpcklwd, q, high);
        return q;
    };
    const auto twice = [&](Xmm v) {  // limited: only the lowest number times itself does not fit
        op(paddd, v, v);
        const Xmm lowest = every(0x80000000);
        op(pcmpeqd, lowest, v);
        op(paddd, v, lowest);
    };
    if (which < 0x0C || !(which & 4)) {
        if (kind == 2) {
            if (which != 0x0A && which != 0x0B)
                return false;
            const Xmm v = halfwords();
            twice(v);
            put(type == 2 ? 1 : 0, v, false);
            return true;
        }
        if (kind == 3) {
            if ((which & 0x16) != 0x12)
                return false;
            const unsigned four = type == 2 ? 1 : 0;
            const Xmm v = halfwords();
            twice(v);
            const bool subtract = which & 8;
            const Xmm before = acc(four);
            const Xmm after = copy(before);
            op(subtract ? psubd : paddd, after, v);
            // Over: the new sign is not the old one, which v moved away from.
            op(pxor, v, subtract ? before : after);
            const Xmm over = copy(before);
            op(pxor, over, after);
            op(pand, over, v);
            e_.vector_shift(kDoubles, kRightSigned, over, 31);
            e_.vector_shift(kDoubles, kRightSigned, before, 31);
            op(pxor, before, every(0x7FFFFFFF));
            choose(after, before, over);
            overflowed(four, over);
            wait(What::Four, acc() + 4 * four, after);
            return true;
        }
        if (kind != 0)
            return false;
        const bool square = which < 8;
        const bool accumulate = which & 0x14;
        const bool negative = which >= 0x18;
        if (type >= 2) {
            if (square)
                return false;
            Xmm v = halfwords();
            if (negative) {
                const Xmm n = zero();
                op(psubd, n, v);
                v = n;
            }
            put(type == 2 ? 1 : 0, v, accumulate);
            return true;
        }
        if (negative)
            return false;
        const std::uint32_t widen = type ? pmovsxbw : pmovzxbw;
        const Xmm a = wide(widen, q, false);
        const Xmm b = wide(widen, p, false);
        if (square) {
            op(psubw, a, b);
            op(pabsw, a, a);  // up to 255: its square needs all 16 bits
        }
        op(pmullw, a, square ? a : b);
        put_words(type, a, !square && type, accumulate);
        return true;
    }
    // Two products of 64 bits.
    const unsigned what = which >> 3;
    const unsigned four = which & 1 ? 0 : 1;
    const bool with_sign = which & 2;
    if (kind != 0 && !(with_sign && kind <= 3 && (kind == 2) == (what == 1)))
        return false;
    op(pshufd, q, q, 0x50);
    op(pshufd, p, p, 0x50);
    op(with_sign ? pmuldq : pmuludq, q, p);
    Xmm over = Xmm::xmm0;
    bool may_be_over = false;
    if (kind >= 2) {
        op(paddq, q, q);
        over = constant(0x80000000'00000000);
        op(punpcklqdq, over, over);
        op(pcmpeqq, over, q);
        op(paddq, q, over);
        may_be_over = true;
    }
    if (what != 1) {
        const Xmm before = acc(four);
        const Xmm after = copy(before);
        op(what == 2 ? paddq : psubq, after, q);
        if (with_sign) {
            op(pxor, q, what == 2 ? after : before);
            const Xmm crossed = copy(before);
            op(pxor, crossed, after);
            op(pand, crossed, q);
            op(pshufd, crossed, crossed, 0xF5);
            e_.vector_shift(kDoubles, kRightSigned, crossed, 31);
            if (kind != 0) {
                op(pshufd, before, before, 0xF5);
                e_.vector_shift(kDoubles, kRightSigned, before, 31);
                const Xmm most = ones();
                e_.vector_shift(kQuads, kRight, most, 1);
                op(pxor, before, most);
                choose(after, before, crossed);
            }
            if (may_be_over) {
                op(por, over, crossed);
            } else {
                over = crossed;
            }
            may_be_over = true;
        }
        op(pshufd, q, after, 0xE4);
    }
    if (may_be_over)
        overflowed(four, over);
    wait(What::Four, acc() + 4 * four, q);
    return true;
}

// ---- registers

// The upper 64 bits of q and p after it, moved up by whole bytes.
Xmm VectorWriter::funnel_by(unsigned q, unsigned p, unsigned c) {
    e_.load(rcx, control(c));
    e_.shift(Shift::Shl, rcx, 3);
    e_.load64(rax, reg(q));
    e_.load64(rdx, reg(p));
    e_.shift_in_cl(rax, rdx);
    const Xmm r = fresh();
    e_.mov64(r, rax);
    return r;
}

Xmm VectorWriter::flag_mask() {
    const Xmm flags = fresh();
    const Xmm bit = constant(0x80402010'08040201);
    e_.vector(0x66, 0x0F6E, flags, control(Ivc2::kCc));
    op(pshufb, flags, zero());
    op(pand, flags, bit);
    op(pcmpeqb, flags, bit);
    return flags;
}

void VectorWriter::bits_of(Xmm mask, bool inverted) {
    e_.signs(rax, mask);
    if (inverted)
        e_.invert(rax);
    e_.zero8(rax, rax);
}

void VectorWriter::limited(Xmm mask, bool inverted) {
    bits_of(mask, inverted);
    const Xmm bits = fresh();
    e_.mov(bits, rax);
    wait(What::Add, first_ ? Ivc2::kCofr0 : Ivc2::kCofr1, bits);
}

// eax = the bits of a comparison.
bool VectorWriter::compare(unsigned which, unsigned qn, unsigned pn) {
    const Xmm q = read(qn);
    const Xmm p = read(pn);
    if (which == 0) {  // neither is zero
        const Xmm none = zero();
        op(pcmpeqb, q, none);
        op(pcmpeqb, p, none);
        op(por, q, p);
        bits_of(q, true);
        return true;
    }
    const unsigned type = which & 7;
    const unsigned kind = which >> 3;
    if (kind >= 2 && (type == 0 || type == 4)) {
        // The larger one is q: not smaller. Or p: not larger.
        const Xmm larger = copy(q);
        op(type ? pmaxud : pmaxub, larger, p);
        op(type ? pcmpeqd : pcmpeqb, larger, kind == 3 ? q : p);
        bits_of(larger, kind == 2);
        return true;
    }
    if (type != 1 && type != 3 && type != 5)
        return false;
    std::uint32_t equal = pcmpeqd;
    std::uint32_t above = pcmpgtd;
    if (type == 1) {
        equal = pcmpeqb;
        above = pcmpgtb;
    } else if (type == 3) {
        equal = pcmpeqw;
        above = pcmpgtw;
    }
    switch (kind) {
    case 0:
    case 1:
        op(equal, q, p);
        bits_of(q, kind == 1);
        return true;
    case 2:
        op(above, q, p);
        bits_of(q, false);
        return true;
    default:
        op(above, p, q);
        bits_of(p, true);
        return true;
    }
}

bool VectorWriter::one_operand(unsigned which, unsigned qn, unsigned o) {
    const Xmm q = read(qn);
    const auto both = [&](std::uint8_t group, unsigned back, std::uint8_t by) {
        e_.vector_shift(group, kLeft, q, by);
        e_.vector_shift(group, back, q, by);
    };
    Xmm r = q;
    switch (which) {
    case 0x00: break;
    case 0x01: op(pabsb, q, q); break;
    case 0x02: op(pabsw, q, q); break;
    case 0x03: op(pabsd, q, q); break;
    case 0x08: op(pmaddubsw, q, every(0x01010101)); break;
    case 0x09:
        r = every(0x01010101);
        op(pmaddubsw, r, q);
        break;
    case 0x0A: op(phaddw, q, zero()); break;
    case 0x0B: op(phaddd, q, zero()); break;
    case 0x0D: op(pshufb, q, zero()); break;
    case 0x0E: e_.vector(0xF2, pshufd, q, q, 0); break;  // pshuflw
    case 0x0F: op(pshufd, q, q, 0); break;
    case 0x10:
    case 0x14: r = wide(pmovzxbw, q, which < 0x14); break;
    case 0x11:
    case 0x15: r = wide(pmovsxbw, q, which < 0x14); break;
    case 0x12:
    case 0x16: r = wide(pmovzxwd, q, which < 0x14); break;
    case 0x13:
    case 0x17: r = wide(pmovsxwd, q, which < 0x14); break;
    case 0x18: both(kWords, kRight, 8); break;
    case 0x19: both(kWords, kRightSigned, 8); break;
    case 0x1A: both(kQuads, kRight, 32); break;
    case 0x1B: op(pmovsxdq, q, q); break;
    case 0x1C: both(kDoubles, kRight, 24); break;
    case 0x1D: both(kDoubles, kRightSigned, 24); break;
    case 0x1E: both(kDoubles, kRight, 16); break;
    case 0x1F: both(kDoubles, kRightSigned, 16); break;
    default: return false;  // the counts of bits (4 to 7) are for the interpreter's function
    }
    result(o, r);
    return true;
}

// Bytes, halfwords, words or the whole; kind: 0 right, 1 right signed, 2 left.
bool VectorWriter::shift(unsigned kind, unsigned type, Xmm q, unsigned by, unsigned o) {
    const unsigned how = by_kind(kind, kRight, kRightSigned, kLeft);
    const auto n = static_cast<std::uint8_t>(by);
    if (type == 0) {
        e_.vector_shift(kWords, kind == 2 ? kLeft : kRight, q, n);
        op(pand, q, every((kind == 2 ? 0xFFu << by & 0xFF : 0xFFu >> by) * 0x01010101u));
        if (kind == 1) {
            const Xmm sign = every((0x80u >> by) * 0x01010101u);
            op(pxor, q, sign);
            op(psubb, q, sign);
        }
    } else if (type == 3 && kind == 1) {
        e_.mov64(rax, q);
        e_.shift64(Shift::Sar, rax, by);
        e_.mov64(q, rax);
    } else {
        std::uint8_t elements = kQuads;
        if (type == 1) {
            elements = kWords;
        } else if (type == 2) {
            elements = kDoubles;
        }
        e_.vector_shift(elements, how, q, n);
    }
    result(o, q);
    return true;
}

// The same by as much as p says.
bool VectorWriter::shift_by(unsigned kind, unsigned type, unsigned qn, unsigned pn, unsigned o) {
    if (type == 3 && kind == 1) {
        e_.load64(rax, reg(qn));
        e_.load(rcx, reg(pn));
        e_.shift64_cl(Shift::Sar, rax);
        const Xmm r = fresh();
        e_.mov64(r, rax);
        result(o, r);
        return true;
    }
    static constexpr std::uint32_t kCodes[3][4] = {
        {psrlw, psrlw, psrld, psrlq}, {psraw, psraw, psrad, 0}, {psllw, psllw, pslld, psllq}};
    Xmm q = read(qn);
    const Xmm by = read(pn);
    op(pand, by, constant((8u << type) - 1));
    if (type == 0)
        q = wide(kind == 1 ? pmovsxbw : pmovzxbw, q, false);
    op(kCodes[kind][type], q, by);
    if (type == 0) {
        if (kind == 2)
            op(pand, q, every(0x00FF00FF));
        op(kind == 1 ? packsswb : packuswb, q, q);
    }
    result(o, q);
    return true;
}

// Halfwords or words moved left, limited where moving them back does not give what they were.
void VectorWriter::shift_limited(unsigned type, Xmm q, Xmm shifted, Xmm back, unsigned o) {
    op(type == 1 ? pcmpeqw : pcmpeqd, back, q);
    limited(back, true);
    e_.vector_shift(type == 1 ? kWords : kDoubles, kRightSigned, q, 31);  // the end on its side
    op(pxor, q, every(type == 1 ? 0x7FFF7FFF : 0x7FFFFFFF));
    choose(q, shifted, back);
    result(o, q);
}

bool VectorWriter::three_operands(unsigned which, unsigned qn, unsigned pn, unsigned o) {
    if (which >= 0x40 && which <= 0x56) {
        if (which & 1)
            return false;  // each by an amount of its own: the interpreter's function
        return shift_by((which >> 3) - 8, which >> 1 & 3, qn, pn, o);
    }
    const Xmm q = read(qn);
    const Xmm p = read(pn);
    Xmm r = q;
    // Numbers with a sign as ones without, for what the PC has only for those.
    const auto turned = [&](std::uint32_t code, std::uint32_t sign) {
        const Xmm s = every(sign);
        op(pxor, q, s);
        op(pxor, p, s);
        op(code, q, p);
        op(pxor, q, s);
    };
    // Rounded down: what both have, and half of what one has.
    const auto half = [&](unsigned group, std::uint32_t add) {
        r = copy(q);
        op(pand, r, p);
        op(pxor, q, p);
        e_.vector_shift(static_cast<std::uint8_t>(group), kRightSigned, q, 1);
        op(add, r, q);
    };
    const auto distance = [&](std::uint32_t larger, std::uint32_t smaller, std::uint32_t less) {
        r = copy(q);
        op(larger, r, p);
        op(smaller, q, p);
        op(less, r, q);
    };
    // Sum or difference of words, limited.
    const auto words = [&](bool subtract) {
        r = copy(q);
        op(subtract ? psubd : paddd, r, p);
        op(pxor, p, subtract ? q : r);
        const Xmm over = copy(q);
        op(pxor, over, r);
        op(pand, over, p);
        e_.vector_shift(kDoubles, kRightSigned, over, 31);
        e_.vector_shift(kDoubles, kRightSigned, q, 31);
        op(pxor, q, every(0x7FFFFFFF));
        choose(r, q, over);
        limited(over, false);
    };
    const auto halfwords = [&](std::uint32_t limits, std::uint32_t plain) {
        r = copy(q);
        op(limits, r, p);
        op(plain, q, p);
        op(pcmpeqw, q, r);
        limited(q, true);
    };
    switch (which) {
    case 0x03: op(paddq, q, p); break;
    case 0x04: op(psubb, q, p); break;
    case 0x05: op(psubw, q, p); break;
    case 0x06: op(psubd, q, p); break;
    case 0x07: op(psubq, q, p); break;
    case 0x0A: halfwords(paddsw, paddw); break;
    case 0x0B: words(false); break;
    case 0x0E: halfwords(psubsw, psubw); break;
    case 0x0F: words(true); break;
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13:
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17: {
        const std::uint32_t code = which & 1 ? pmovsxbw : pmovzxbw;
        r = wide(code, q, !(which & 2));
        op(which & 4 ? psubw : paddw, r, wide(code, p, !(which & 2)));
        break;
    }
    case 0x18: op(pavgb, q, p); break;
    case 0x19: turned(pavgb, 0x80808080); break;
    case 0x1A: turned(pavgw, 0x80008000); break;
    case 0x1B:  // rounded up: what either has, less half of what one has
        r = copy(q);
        op(por, r, p);
        op(pxor, q, p);
        e_.vector_shift(kDoubles, kRightSigned, q, 1);
        op(psubd, r, q);
        break;
    case 0x1C:
    case 0x1D: {
        const Xmm sign = which & 1 ? every(0x80808080) : xmm0;
        if (which & 1) {
            op(pxor, q, sign);
            op(pxor, p, sign);
        }
        r = copy(q);
        op(pavgb, r, p);
        op(pxor, q, p);
        op(pand, q, every(0x01010101));
        op(psubb, r, q);
        if (which & 1)
            op(pxor, r, sign);
        break;
    }
    case 0x1E: half(kWords, paddw); break;
    case 0x1F: half(kDoubles, paddd); break;
    case 0x20: distance(pmaxub, pminub, psubb); break;
    case 0x21: distance(pmaxsb, pminsb, psubb); break;
    case 0x22: distance(pmaxsw, pminsw, psubw); break;
    case 0x24: op(pand, q, p); break;
    case 0x25: op(por, q, p); break;
    case 0x26:
        op(por, q, p);
        op(pxor, q, ones());
        break;
    case 0x27: op(pxor, q, p); break;
    case 0x28:
    case 0x29:
    case 0x2A:
    case 0x2B: {
        // The digits as bytes, the lowest first.
        const Xmm pick = fresh();
        const Xmm mask = every(0x0F0F0F0F);
        e_.vector(0x66, 0x0F6E, pick, control(Ivc2::kShuffle0 + (which & 3)));
        const Xmm high = copy(pick);
        e_.vector_shift(kWords, kRight, high, 4);
        op(punpcklbw, pick, high);
        op(pand, pick, mask);
        op(punpcklqdq, p, q);
        op(pshufb, p, pick);
        r = p;
        break;
    }
    case 0x2C:
    case 0x2D:
    case 0x2F:
        op(punpcklqdq, p, q);
        {
            std::uint32_t pack = packssdw;
            if (which == 0x2C) {
                pack = packuswb;
            } else if (which == 0x2D) {
                pack = packsswb;
            }
            op(pack, p, p);
        }
        r = p;
        break;
    case 0x30: op(pmaxub, q, p); break;
    case 0x31: op(pmaxsb, q, p); break;
    case 0x33: op(pmaxsw, q, p); break;
    case 0x34: op(pmaxud, q, p); break;
    case 0x35: op(pmaxsd, q, p); break;
    case 0x38: op(pminub, q, p); break;
    case 0x39: op(pminsb, q, p); break;
    case 0x3B: op(pminsw, q, p); break;
    case 0x3C: op(pminud, q, p); break;
    case 0x3D: op(pminsd, q, p); break;
    case 0x5A:
    case 0x5C: {
        const unsigned type = which == 0x5A ? 1 : 2;
        op(pand, p, constant((8u << type) - 1));
        const Xmm shifted = copy(q);
        op(type == 1 ? psllw : pslld, shifted, p);
        const Xmm back = copy(shifted);
        op(type == 1 ? psraw : psrad, back, p);
        shift_limited(type, q, shifted, back, o);
        return true;
    }
    default: return false;
    }
    result(o, r);
    return true;
}

bool VectorWriter::with_immediate(unsigned which, unsigned qn, unsigned imm, unsigned o) {
    const unsigned type = which & 3;
    const unsigned by = imm & ((8u << type) - 1);
    if (which < 0x0C)
        return shift(which >> 2, type, read(qn), by, o);
    if (which == 0x0D || which == 0x0E) {
        const std::uint8_t group = type == 1 ? kWords : kDoubles;
        const Xmm q = read(qn);
        const Xmm shifted = copy(q);
        e_.vector_shift(group, kLeft, shifted, static_cast<std::uint8_t>(by));
        const Xmm back = copy(shifted);
        e_.vector_shift(group, kRightSigned, back, static_cast<std::uint8_t>(by));
        shift_limited(type, q, shifted, back, o);
        return true;
    }
    if (which == 0x10 || which == 0x11) {
        const unsigned bits = imm & 31;
        const std::uint32_t top = bits ? (1u << (which & 1 ? bits - 1 : bits)) - 1 : 0;
        const std::uint32_t bottom = which & 1 && bits ? ~top : 0;
        const Xmm q = read(qn);
        op(pminsd, q, every(top));
        op(pmaxsd, q, bottom ? every(bottom) : zero());
        result(o, q);
        return true;
    }
    return false;  // the whole register between two ends: the interpreter's function
}

bool VectorWriter::work_out(Ivc2::Slot slot, std::uint32_t insn) {
    const unsigned imm = insn >> 20;
    const unsigned code = insn >> 15 & 31;
    const unsigned qn = insn >> 10 & 31;
    const unsigned pn = insn >> 5 & 31;
    const unsigned o = insn & 31;
    const auto simm = static_cast<std::int8_t>(imm);
    // What no slot has is not for here. Whether it has it does not depend on the numbers.
    static const std::uint32_t nothing[16] = {};
    Ivc2::Writes out;
    if (((insn >> 8 & 0xFEF) == 0xF00 && slot == Ivc2::Slot::P0) || !Ivc2{}.work_out(slot, insn, nothing, out))
        return false;
    if (insn == 0)
        return true;
    first_ = slot != Ivc2::Slot::P1;
    only({});
    const auto two = [&](std::uint32_t what) {
        const Xmm q = read(qn);
        op(what, q, read(pn));
        result(o, q);
        return true;
    };
    const auto in_turn = [&](std::uint32_t what, bool upper) {
        const Xmm p = read(pn);
        op(what, p, read(qn));
        if (upper)
            op(pshufd, p, p, 0xEE);
        result(o, p);
        return true;
    };
    const auto flags_from_eax = [&] {
        const Xmm r = fresh();
        e_.mov(r, rax);
        wait(What::Control, Ivc2::kCc, r);
        return true;
    };
    switch (code) {
    case 0x01: return two(paddb);
    case 0x02: return two(paddw);
    case 0x03: return two(paddd);
    case 0x04: {
        const Xmm p = read(pn);
        const Xmm q = read(qn);
        choose(p, q, flag_mask());
        result(o, p);
        return true;
    }
    case 0x05: return in_turn(punpcklbw, true);
    case 0x06: return in_turn(punpcklwd, true);
    case 0x07: return in_turn(punpckldq, true);
    case 0x09: return in_turn(punpcklbw, false);
    case 0x0A: return in_turn(punpcklwd, false);
    case 0x0B: return in_turn(punpckldq, false);
    case 0x08: {
        const Xmm p = read(pn);
        op(punpcklqdq, p, read(qn));
        e_.vector_shift(kQuads, kBytesRight, p, static_cast<std::uint8_t>(8 - (imm & 7)));
        result(o, p);
        return true;
    }
    case 0x0C: result(o, funnel_by(qn, pn, Ivc2::kCsar0)); return true;
    case 0x0D: result(o, funnel_by(qn, pn, Ivc2::kCsar1)); return true;
    case 0x10:
        if (pn == 0x0C) {
            const Xmm q = read(qn);
            op(psubb, q, flag_mask());
            result(qn, q);
            return true;
        }
        return one_operand(pn, qn, o);
    case 0x11: {
        const unsigned n = pn & 15;
        const Xmm r = fresh();
        if (pn & 16) {
            e_.load(rax, reg(qn));
            if (n < Ivc2::kShuffle0 || n >= Ivc2::kShuffle0 + 4)
                e_.alu(Alu::And, rax, n == Ivc2::kCc ? 0xFFu : 7u);
            e_.mov(r, rax);
            wait(What::Control, n, r);
        } else {
            e_.vector(0x66, 0x0F6E, r, control(n));
            result(o, r);
        }
        return true;
    }
    case 0x12: return compare(o, qn, pn) && flags_from_eax();
    case 0x13:
        if (!compare(o, qn, pn))
            return false;
        e_.alu(imm ? Alu::Or : Alu::And, rax, control(Ivc2::kCc));
        return flags_from_eax();
    case 0x14: return three_operands(imm, qn, pn, o);
    case 0x15: return with_immediate(pn, qn, imm, o);
    case 0x16:
    case 0x17: result(static_cast<unsigned>(out.reg), out.value ? constant(out.value) : zero()); return true;
    case 0x18: return into_accumulators(o, qn, pn);
    case 0x19: return from_accumulators(qn, pn, o);
    case 0x1C:
    case 0x1D: {
        const Xmm p = read(pn);
        op(punpcklqdq, p, read(qn));
        e_.vector_shift(kQuads, kBytesRight, p, static_cast<std::uint8_t>(8 - (o & 7)));
        return scaled(o >> 3, p, simm, code == 0x1D);
    }
    case 0x1E: return products(imm, o, qn, pn);
    case 0x1F: {
        if (o < 0x10)
            return scaled(o & 3, funnel_by(qn, pn, o & 8 ? Ivc2::kCsar1 : Ivc2::kCsar0), first_ ? 1 : simm, o & 4);
        const unsigned type = o & 3;
        const std::uint32_t widen = widening(type);
        const Xmm q = wide(widen, read(qn), false);
        op(type < 2 ? paddw : paddd, q, wide(widen, read(pn), false));
        const Xmm by = every(static_cast<std::uint32_t>(std::int32_t{simm}));
        if (type >= 2) {
            op(pmulld, q, by);
            put(type == 2 ? 1 : 0, q, o & 4);
            return true;
        }
        const Xmm low = wide(pmovsxwd, q, false);
        const Xmm high = fresh();
        op(pshufd, high, q, 0xEE);
        op(pmovsxwd, high, high);
        op(pmulld, low, by);
        op(pmulld, high, by);
        only({low, high});
        put(0, low, o & 4);
        only({high});
        put(1, high, o & 4);
        return true;
    }
    default: return false;
    }
}

}  // namespace vitaemu
