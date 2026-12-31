#include "hw/gpu/event_translator.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "cpu/jit/stubs.h"

namespace vitaemu {

using x64::r8, x64::r9, x64::r10, x64::r11, x64::r12, x64::r13, x64::r14, x64::r15;
using x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rsi, x64::rdi;
using x64::Reg, x64::If, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::size_t kRoom = 4u << 20;
constexpr unsigned kMostInsns = 64;
constexpr std::uint32_t kPage = GpuView::kPage;
constexpr std::uint32_t kPlace = 64 + 22, kPipe = 64 + 17, kCore = 64 + 45;  // as in event_core.cpp
// Where things are while translated code runs. rbx is the task.
constexpr Reg kLeft = r15, kOwner = r14, kPrimary = r12, kShared = r13;

std::uint32_t field(std::uint32_t v, unsigned top, unsigned bottom) {
    return v >> bottom & ((2u << (top - bottom)) - 1);
}
}  // namespace

// Writes one block.
class EventWriter {
public:
    using Out = EventTranslator::Out;
    EventWriter(EventTranslator& owner, std::uint32_t name, std::uint32_t base)
        : owner_(owner),
          e_(owner.at_, owner.memory_.end()),
          first_(name & ((1u << EventTranslator::kAtBits) - 1)),
          bank_(name - first_),
          base_(base) {}

    // nullptr: its first instruction is one for the interpreter
    const std::uint8_t* write(const std::uint8_t* code, EventTranslator::Block& block);
    std::uint8_t* end() const { return e_.here(); }

private:
    using Task = EventCore::Task;
    using Label = Emitter::Label;
    struct Operand {
        enum Kind { Temporary, Primary, Shared, Number, Pipe } kind;
        std::uint32_t n;
        int index = -1;  // of the index register that is added
    };
    using Maybe = std::optional<Operand>;

    static Mem of_task(const void* member) {
        return {rbx,
                static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&model()))};
    }
    static const Task& model() {
        static const Task task{};
        return task;
    }
    template <class Member>
    Mem of_owner(const Member& member) const {
        return {kOwner, static_cast<std::int32_t>(reinterpret_cast<const char*>(&member) -
                                                  reinterpret_cast<const char*>(&owner_))};
    }

    // ---- what an instruction's fields say
    std::uint32_t h(unsigned top, unsigned bottom) const { return field(high_, top, bottom); }
    std::uint32_t l(unsigned top, unsigned bottom) const { return field(low_, top, bottom); }
    bool bit(unsigned n) const { return high_ >> n & 1; }
    bool only(std::uint32_t known, std::uint32_t known_low = ~0u) const {
        return !(high_ & ~known) && !(low_ & ~known_low);
    }
    static Maybe bank_of(std::uint32_t bank, std::uint32_t n, int index = -1) {
        switch (bank) {
        case 0: return Operand{Operand::Temporary, n, index};
        case 1: return {};  // an output register: there are none
        case 2: return Operand{Operand::Primary, n, index};
        default: return Operand{Operand::Shared, n, index};
        }
    }
    static Maybe source(bool extended, std::uint32_t bank, std::uint32_t n) {
        if (!extended)
            return bank_of(bank, n);
        if (bank == 2)
            return Operand{Operand::Number, n};
        if (bank != 1)
            return bank_of(n >> 5 & 3, n & 31, bank == 0 ? 0 : 1);
        if (n == kPipe)
            return Operand{Operand::Pipe, 0};
        return n == kPlace || n == kCore ? Maybe{Operand{Operand::Number, 0}} : Maybe{};
    }
    Maybe first(bool extended) const {
        if (extended)
            return bit(2) ? Maybe{Operand{Operand::Shared, l(20, 14)}} : Maybe{};
        return Operand{bit(2) ? Operand::Primary : Operand::Temporary, l(20, 14)};
    }
    Maybe second() const { return source(bit(17), l(31, 30), l(13, 7)); }
    Maybe third() const { return source(bit(16), l(29, 28), l(6, 0)); }

    // ---- registers. r11 is changed.
    static Reg base_of(Operand::Kind kind) {
        switch (kind) {
        case Operand::Primary: return kPrimary;
        case Operand::Shared: return kShared;
        default: return rbx;
        }
    }
    Mem place(const Operand& o, int more = 0) {
        const Reg base = base_of(o.kind);
        const std::int32_t from = o.kind == Operand::Temporary ? of_task(&model().temporary).disp : 0;
        if (o.index < 0 && !more)
            return {base, from + static_cast<std::int32_t>(4 * (o.n & 127))};
        if (more) {  // so many times the step of the third source
            e_.load8s(r11, of_task(&model().step[3]));
            e_.mov(r10, static_cast<std::uint32_t>(more));
            e_.imul(r11, r10);
            if (o.index >= 0)
                e_.alu(Alu::Add, r11, of_task(&model().index[static_cast<unsigned>(o.index)]));
        } else {
            e_.load(r11, of_task(&model().index[static_cast<unsigned>(o.index)]));
        }
        e_.alu(Alu::Add, r11, o.n);
        e_.alu(Alu::And, r11, 127u);
        return {base, from, r11, 2};
    }
    void get(Reg to, const Operand& o, int more = 0) {
        if (o.kind == Operand::Number) {
            e_.mov(to, o.n);
        } else if (o.kind == Operand::Pipe) {
            e_.load(to, of_task(&model().pipe));
        } else {
            e_.load(to, place(o, more));
        }
    }
    // Where a result goes. False: nowhere that is known
    bool put(Reg from) {
        const std::uint32_t bank = h(1, 0);
        const std::uint32_t n = l(27, 21);
        if (bit(19) && bank == 2) {
            for (unsigned k = 0; k < 2; k++) {
                if (n >> k & 1)
                    e_.store(of_task(&model().index[k]), from);
            }
            return (n & 3) != 0;
        }
        if (bit(19) ? bank != 0 : bank == 1)
            return false;
        const auto target = [&]() -> Operand {
            if (bit(19))
                return {Operand::Shared, n};
            if (bank == 3)
                return *bank_of(n >> 5 & 3, n & 31, 0);
            return {bank ? Operand::Primary : Operand::Temporary, n};
        };
        e_.store(place(target()), from);
        return true;
    }
    bool can_put() const {
        const std::uint32_t bank = h(1, 0);
        const std::uint32_t n = l(27, 21);
        return bit(19) || bank != 3 || (n >> 5 & 3) != 1;
    }

    // ---- control
    Label& label() { return labels_.emplace_back(); }
    void later(std::function<void()> what) { stubs_.add(std::move(what)); }
    void count(unsigned done) {
        if (done)
            e_.alu(Alu::Sub, kLeft, done);
    }
    void leave(Out why, unsigned done, std::uint32_t at) {
        count(done);
        e_.store(of_task(&model().at), at);
        e_.keep(rax, static_cast<std::uint32_t>(why));
        e_.jump_to(owner_.memory_.leave());
    }
    void go_to(std::uint32_t at, unsigned done) {
        count(done);
        if (at == first_) {
            e_.jump_to(entry_);
            return;
        }
        std::uint8_t* const jump = e_.jump_next();
        e_.address(rcx, jump);
        e_.store64(of_owner(owner_.link_), rcx);
        leave(Out::Linked, 0, at);
    }
    void go_to_eax(unsigned done) {
        count(done);
        Label& far = label();
        e_.test(rax, ~0u << EventTranslator::kAtBits);
        e_.jump(If::NotEqual, far);
        if (bank_)
            e_.alu(Alu::Or, rax, bank_);
        e_.jump_to(owner_.indirect_);
        later([this, &far] {
            e_.bind(far);
            e_.store(of_task(&model().at), rax);
            e_.keep(rax, static_cast<std::uint32_t>(Out::Next));
            e_.jump_to(owner_.memory_.leave());
        });
    }
    // Something about this instruction is for the interpreter after all: nothing of it has been done.
    Label& odd() {
        Label& l = label();
        later([this, &l, done = done_] {
            e_.bind(l);
            leave(Out::One, done, first_ + done);
        });
        return l;
    }
    // Goes to `out` unless the predicate lets it be done. False: none that is known
    bool unless(std::uint32_t how, Label& out, unsigned plain = 4) {
        if (how == 7)
            return false;
        if (!how)
            return true;
        const bool is = how <= plain;
        e_.load8(rax, of_task(&model().predicate[how - (is ? 1 : plain + 1)]));
        e_.test(rax, rax);
        e_.jump(is ? If::Equal : If::NotEqual, out);
        return true;
    }
    // A function of EventTranslator's, whose arguments from the third on are in place
    void call(const void* function) {
        e_.store(of_task(&model().at), first_ + done_ + 1);
        e_.mov64(rcx, kOwner);
        e_.lea(rdx, Mem{kLeft, -static_cast<std::int32_t>(done_)});
        e_.call(function);
    }
    void call_step() {
        e_.store(of_task(&model().at), first_ + done_);
        e_.mov64(rcx, kOwner);
        e_.lea(rdx, Mem{kLeft, -static_cast<std::int32_t>(done_)});
        e_.mov64(r8, rbx);
        e_.call(reinterpret_cast<const void*>(&EventTranslator::step));
    }

    // ---- instructions. False: one for the interpreter, whatever has been written of it
    bool one(Label& skip);
    bool bits(std::uint32_t group, Label& skip);
    bool test(Label& skip);
    bool product_of_halves(Label& skip);
    bool product(Label& skip);
    bool both_halves(Label& skip);
    bool memory(bool stores, Label& skip);
    bool control(Label& skip);
    bool special(Label& skip);
    void shift(Shift how, bool turns);

    EventTranslator& owner_;
    Emitter e_;
    std::uint32_t first_, bank_, base_;
    const std::uint8_t* entry_ = nullptr;
    std::uint32_t high_ = 0, low_ = 0;
    unsigned done_ = 0;
    bool finished_ = false;  // it always goes elsewhere
    bool changed_ = false;   // memory may be another one now: the next block looks
    std::deque<Label> labels_;
    Stubs stubs_;
};

const std::uint8_t* EventWriter::write(const std::uint8_t* code, EventTranslator::Block& block) {
    e_.align(16);
    entry_ = e_.here();
    Label& too_short = label();
    Label& look = label();
    Label& good = label();
    std::uint8_t* const size = e_.compare_later(kLeft);
    e_.jump(If::Less, too_short);
    e_.address(rcx, &block.checked);
    e_.load64(rax, Mem{rcx});
    e_.alu64(Alu::Cmp, rax, of_owner(owner_.epoch_));
    e_.jump(If::NotEqual, look);
    e_.bind(good);
    for (const std::uint32_t here = block.address;
         done_ < kMostInsns && !finished_ && !changed_ && ((here + 8 * done_) ^ here) < kPage; done_++) {
        std::uint64_t both;
        std::memcpy(&both, code + 8 * done_, sizeof both);
        low_ = static_cast<std::uint32_t>(both);
        high_ = static_cast<std::uint32_t>(both >> 32);
        const Emitter before = e_;
        const std::size_t stubs = stubs_.size();
        Label& skip = label();
        if (!one(skip)) {
            e_ = before;
            stubs_.shrink(stubs);
            finished_ = changed_ = false;
            break;
        }
        e_.bind(skip);
        block.words.push_back(both);
    }
    if (!done_)
        return nullptr;
    // NOLINTNEXTLINE(readability-static-accessed-through-instance): on ARM64 it takes the writer
    e_.set_number(size, done_);
    if (!finished_)
        go_to(first_ + done_, done_);
    stubs_.write();
    e_.bind(look);
    e_.mov64(rcx, kOwner);
    e_.address(rdx, &block);
    e_.call(reinterpret_cast<const void*>(&EventTranslator::check));
    e_.test(rax, rax);
    e_.jump(If::NotEqual, good);
    leave(Out::Stale, 0, first_);
    e_.bind(too_short);
    leave(Out::Short, 0, first_);
    return entry_;
}

bool EventWriter::one(Label& skip) {
    switch (const std::uint32_t group = high_ >> 27) {
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x0D: return bits(group, skip);
    case 0x09: return test(skip);
    case 0x15: return product_of_halves(skip);
    case 0x1A: return product(skip);
    case 0x14: return both_halves(skip);
    case 0x1D:
    case 0x1E: return memory(group == 0x1E, skip);
    case 0x1F: return h(21, 20) == 2 ? special(skip) : control(skip);
    default: return false;
    }
}

// eax by ecx. What is moved by more than 31 is gone, or all sign.
void EventWriter::shift(Shift how, bool turns) {
    if (how == Shift::Sar) {
        e_.keep(rdx, 31);
        e_.alu(Alu::Cmp, rcx, 31u);
        e_.move_if(If::Above, rcx, rdx);
    }
    e_.shift_cl(how, rax);
    if (how != Shift::Sar && !turns) {
        e_.keep(rdx, 0);
        e_.alu(Alu::Cmp, rcx, 31u);
        e_.move_if(If::Above, rax, rdx);
    }
}

bool EventWriter::bits(std::uint32_t group, Label& skip) {
    const Maybe a = second();
    Maybe b;
    if (bit(16) && l(29, 28) == 2) {
        b = Operand{Operand::Number, std::rotl(l(6, 0) | l(20, 14) << 7 | h(5, 4) << 14, static_cast<int>(h(10, 6)))};
    } else if (!h(10, 4) && !l(20, 14)) {
        b = third();
    }
    if (!only(0x7F4F'0FFB) || bit(18) || !a || !b || !can_put() || (group == 0x0B && bit(3)) ||
        !unless(h(26, 24), skip))
        return false;
    get(rax, *a);
    get(rcx, *b);
    if (bit(11))
        e_.invert(rcx);
    switch (group) {
    case 0x0A: e_.alu(bit(3) ? Alu::Or : Alu::And, rax, rcx); break;
    case 0x0B: e_.alu(Alu::Xor, rax, rcx); break;
    case 0x0C: bit(3) ? shift(Shift::Rol, true) : shift(Shift::Shl, false); break;
    default: shift(bit(3) ? Shift::Sar : Shift::Shr, false); break;
    }
    return put(rax);
}

bool EventWriter::test(Label& skip) {
    const Maybe a = second();
    const Maybe b = third();
    const std::uint32_t unit = l(19, 18);
    const std::uint32_t what = l(17, 14);
    const std::uint32_t zero = h(9, 8);
    const std::uint32_t sign = h(11, 10);
    const bool whole = unit == 3 && what <= 4;
    const bool halves = unit == 1 && (what == 7 || what == 10);
    const bool difference = unit == 1 && what == 14 && !sign;
    const bool keeps = low_ >> 20 & 1;
    if (!only(0x4F4B'0F8F) || !a || !b || !(whole || halves || difference) || !bit(7) || zero == 3 || sign == 3 ||
        (keeps && !can_put()) || !unless(h(26, 24), skip))
        return false;
    get(rax, *a);
    get(rcx, *b);
    Reg seen = rax;
    if (whole) {
        switch (what) {
        case 0: e_.alu(Alu::And, rax, rcx); break;
        case 1: e_.alu(Alu::Or, rax, rcx); break;
        case 2: e_.alu(Alu::Xor, rax, rcx); break;
        default: shift(what == 3 ? Shift::Shl : Shift::Shr, false); break;
        }
    } else if (difference) {
        e_.alu(Alu::Sub, rax, rcx);
    } else {  // each half by itself, and the lower one is looked at: that difference is exact
        seen = r8;
        what == 7 ? e_.sign16(r8, rax) : e_.zero16(r8, rax);
        what == 7 ? e_.sign16(rdx, rcx) : e_.zero16(rdx, rcx);
        e_.alu(Alu::Sub, r8, rdx);
        if (keeps) {
            e_.zero16(r9, r8);
            e_.alu(Alu::And, rax, 0xFFFF'0000u);
            e_.alu(Alu::And, rcx, 0xFFFF'0000u);
            e_.alu(Alu::Sub, rax, rcx);
            e_.alu(Alu::Or, rax, r9);
        }
    }
    const Mem to = of_task(&model().predicate[h(3, 2)]);
    if (!zero && !sign) {
        e_.store8(to, std::uint8_t{1});
    } else {
        e_.test(seen, seen);
        if (zero)
            e_.set(zero == 1 ? If::Equal : If::NotEqual, rcx);
        if (sign)
            e_.set(sign == 1 ? If::Sign : If::NoSign, rdx);
        if (zero && sign)
            e_.alu(Alu::And, rcx, rdx);
        e_.store8(to, zero ? rcx : rdx);
    }
    return !keeps || put(rax);
}

// A half by a half, and a sum; whether they have a sign, numbers of seven bits too.
bool EventWriter::product_of_halves(Label& skip) {
    const Maybe a = first(false);
    const Maybe b = second();
    const Maybe c = third();
    if (!only(0xAF6F'0887) || bit(18) || !a || !b || !c || !can_put() || !unless(h(26, 25), skip, 2))
        return false;
    const auto take = [&](Reg to, Operand o, unsigned down) {
        if (bit(11) && o.kind == Operand::Number)
            o.n = (o.n ^ 0x40) - 0x40;
        get(to, o);
        e_.shift(Shift::Shr, to, down);
    };
    take(rax, *a, bit(24) ? 16 : 0);
    take(rcx, *b, bit(21) ? 16 : 0);
    bit(11) ? e_.sign16(rax, rax) : e_.zero16(rax, rax);
    bit(11) ? e_.sign16(rcx, rcx) : e_.zero16(rcx, rcx);
    e_.imul(rax, rcx);
    take(rcx, *c, 0);
    e_.alu(Alu::Add, rax, rcx);
    return put(rax);
}

// 32 bits by 32 bits, in two steps.
bool EventWriter::product(Label& skip) {
    const Maybe a = first(bit(15));
    const Maybe b = second();
    const Maybe c = third();
    if (!only(0xD75F'8387) || bit(18) || !a || !b || !c || !can_put() || !unless(h(26, 24), skip))
        return false;
    get(rax, *a);
    get(rcx, *b);
    if (bit(20)) {
        e_.shift(Shift::Shr, rax, 16);
    } else {
        e_.zero16(rax, rax);
    }
    e_.imul(rax, rcx);
    if (bit(20))
        e_.shift(Shift::Shl, rax, 16);
    if (bit(8))
        e_.neg(rax);
    get(rcx, *c);
    e_.alu(bit(7) ? Alu::Sub : Alu::Add, rax, rcx);
    return put(rax);
}

bool EventWriter::both_halves(Label& skip) {
    const Maybe a = first(false);
    const Maybe b = second();
    const Maybe c = third();
    if (!only(0xA66F'7947) || bit(18) || !a || !b || !c || !can_put())
        return false;
    if (h(14, 12)) {  // for several registers
        if (h(1, 0) == 1 && !bit(19))
            return false;
        call_step();
        return true;
    }
    if (!unless(h(26, 25), skip, 2))
        return false;
    get(r8, *a);
    get(r9, *b);
    get(rdx, *c);
    if (bit(6))
        e_.alu(Alu::And, r9, 0x00FF'00FFu);
    if (bit(8))
        e_.alu(Alu::And, rdx, 0x00FF'00FFu);
    // Of the upper halves only 16 bits count, and what the lower ones carry must not reach them
    e_.mov(rax, r8);
    e_.imul(rax, r9);
    e_.alu(bit(21) ? Alu::Sub : Alu::Add, rax, rdx);
    e_.zero16(rax, rax);
    for (const Reg r : {r8, r9, rdx})
        e_.shift(Shift::Shr, r, 16);
    e_.imul(r8, r9);
    e_.alu(bit(21) ? Alu::Sub : Alu::Add, r8, rdx);
    e_.shift(Shift::Shl, r8, 16);
    e_.alu(Alu::Or, rax, r8);
    return put(rax);
}

// Words, or halves or bytes, of memory: see EventCore::step. esi: where, edi: where the address moves on to.
bool EventWriter::memory(bool stores, Label& skip) {
    const bool several = !bit(21);
    const bool moves = bit(9);
    const Maybe base = first(bit(18));
    const Maybe more = second();
    const Maybe other = third();
    const unsigned size = h(5, 4);
    const unsigned bytes = 4u >> size;
    const unsigned times = h(15, 12) + 1;
    if (!only(stores ? 0xF767'F23E : 0xEF6F'F2BF, stores ? 0xF01F'FFFF : ~0u) || !base || !more || !other ||
        size == 3 || (size && several))
        return false;
    if (moves && (bit(3) || more->kind != Operand::Number))
        return false;
    if (!stores && (other->kind == Operand::Pipe || (other->kind == Operand::Number && other->n)))
        return false;
    if (!unless(h(26, 24), skip))
        return false;
    get(rsi, *base);
    unsigned step = bytes;
    if (moves) {
        if (several) {
            e_.lea(rdi, Mem{rsi, static_cast<std::int32_t>(times * step)});
            e_.alu(Alu::Add, rsi, more->n * bytes);
        } else {
            step = more->n * bytes;
            e_.lea(rdi, Mem{rsi, static_cast<std::int32_t>(times * step)});
        }
    } else {
        if (more->kind == Operand::Number) {
            e_.mov(rax, more->n * bytes);
        } else {
            get(rcx, *more);
            if (more->kind == Operand::Pipe) {
                e_.shift(Shift::Shl, rcx, 2 - size);
                e_.mov(rax, rcx);
            } else {
                e_.zero16(rax, rcx);
                e_.shift(Shift::Shr, rcx, 16);
                e_.imul(rax, rcx);
            }
        }
        e_.alu(bit(3) ? Alu::Sub : Alu::Add, rsi, rax);
        if (several)
            e_.alu(Alu::Add, rsi, 4u);
    }
    if ((!stores && other->kind != Operand::Number) || bytes > 1) {
        Label& out = odd();
        if (!stores && other->kind != Operand::Number) {
            get(rax, *other);
            e_.test(rax, rax);
            e_.jump(If::NotEqual, out);
        }
        if (bytes > 1) {
            e_.test(rsi, bytes - 1);
            e_.jump(If::NotEqual, out);
        }
    }
    const std::uint32_t mask = size ? (1u << 8 * bytes) - 1 : ~0u;
    const auto where = [&] {
        e_.mov(r8, rsi);
        if (size)
            e_.alu(Alu::And, r8, ~3u);
    };
    const auto shift_into_ecx = [&] {
        e_.mov(rcx, rsi);
        e_.alu(Alu::And, rcx, 3u);
        e_.shift(Shift::Shl, rcx, 3);
    };
    for (unsigned n = 0; n < times; n++) {
        if (!stores || size) {
            where();
            call(reinterpret_cast<const void*>(&EventTranslator::word));
        }
        if (!stores) {
            if (size) {
                shift_into_ecx();
                e_.shift_cl(Shift::Shr, rax);
                e_.alu(Alu::And, rax, mask);
            }
            e_.store(place({bit(7) ? Operand::Primary : Operand::Temporary, (l(27, 21) + n) & 127}), rax);
        } else {
            get(r9, *other, static_cast<int>(n));
            if (size) {
                shift_into_ecx();
                e_.mov(rdx, mask);
                e_.alu(Alu::And, r9, rdx);
                e_.shift_cl(Shift::Shl, r9);
                e_.shift_cl(Shift::Shl, rdx);
                e_.invert(rdx);
                e_.alu(Alu::And, rax, rdx);
                e_.alu(Alu::Or, r9, rax);
            }
            where();
            call(reinterpret_cast<const void*>(&EventTranslator::set_word));
        }
        if (step && n + 1 < times)
            e_.alu(Alu::Add, rsi, step);
    }
    if (moves)
        e_.store(place(*base), rdi);
    changed_ = stores;
    return true;
}

bool EventWriter::control(Label& skip) {
    const unsigned what = h(26, 24);
    const std::uint32_t here = first_ + done_;
    if (h(21, 20) == 1) {  // how far the registers of an instruction that repeats move on
        if (high_ != 0xFA10'0000)
            return false;
        e_.store(of_task(&model().step), low_ >> 24 | (low_ >> 8 & 0xFF00) | (low_ << 8 & 0xFF'0000) | low_ << 24);
        return true;
    }
    if (h(21, 20))
        return false;
    if (bit(22) && what == 2) {  // the next phase
        if (high_ == 0xFA44'0700 && !low_)
            return true;
        if (high_ == 0xFAC8'0000 && !low_) {
            e_.address(rax, &owner_.core_.supervisor_);
            e_.load(rax, Mem{rax});
            go_to_eax(done_ + 1);
        } else if (high_ == 0xFA4C'2000 && !(low_ >> EventTranslator::kAtBits)) {
            go_to(low_, done_ + 1);
        } else {
            return false;
        }
        finished_ = true;
        return true;
    }
    if (!only(0xFF07'0FFF))
        return false;
    switch (h(8, 6)) {
    case 0:
    case 1:
        if (!only(0xFF00'0640, 0xF'FFFF) || bit(10) || !unless(what, skip))  // bit 10: and it is another task's turn
            return false;
        if (bit(9))
            e_.store(of_task(&model().link), here + 1);
        go_to(bit(6) ? (here + low_) & 0xF'FFFF : low_, done_ + 1);
        finished_ = !what;
        return true;
    case 2:
        if (!unless(what, skip))
            return false;
        e_.load(rax, of_task(&model().link));
        go_to_eax(done_ + 1);
        finished_ = !what;
        return true;
    case 3: {
        const Maybe from = second();
        if (!from || !unless(what, skip))
            return false;
        get(rax, *from);
        e_.store(of_task(&model().link), rax);
        return true;
    }
    case 4:
        if (!can_put() || !unless(what, skip))
            return false;
        e_.load(rax, of_task(&model().link));
        return put(rax);
    case 5: return !bit(18) && what != 7;
    default: return false;
    }
}

bool EventWriter::special(Label& skip) {
    const std::uint32_t how = h(11, 9);  // of two bits for the registers' instructions
    if (how == 7)
        return false;
    switch (h(26, 24)) {
    case 1:
        e_.address(rcx, &owner_.core_.waited_);
        e_.load(rax, Mem{rcx});
        e_.alu(Alu::Add, rax, 1u);
        e_.store(Mem{rcx}, rax);
        return true;
    case 0:
    case 2: return true;
    case 3:  // a task from a PDS program
        call_step();
        changed_ = true;
        return true;
    case 4:
        if (!only(0xFC6B'FFF3) || !can_put() || !unless(how, skip))
            return false;
        e_.mov(rax, l(20, 0) | h(8, 4) << 21 | h(17, 12) << 26);
        return put(rax);
    case 5: {  // a lock
        if (!only(0xFD20'0000, 0xF1))
            return false;
        e_.address(rcx, &owner_.core_.locks_[l(7, 4)]);
        if (!(low_ & 1)) {
            Label& out = odd();
            e_.load8(rax, Mem{rcx});
            e_.test(rax, rax);
            e_.jump(If::NotEqual, out);
        }
        e_.store8(Mem{rcx}, static_cast<std::uint8_t>(!(low_ & 1)));
        return true;
    }
    case 6: {
        const bool known = bit(16) && l(29, 28) == 2;
        const bool writes = bit(19);
        const Maybe by = known ? Maybe{Operand{Operand::Number, 0}} : third();
        const Maybe value = second();
        const std::uint32_t number = known ? l(20, 14) << 7 | l(6, 0) : l(20, 14);
        if (!only(0xFE2B'0601) || !by || (writes && (l(27, 21) || !value)) ||
            (writes && known && owner_.core_.world_.timed(4 * number)) || !unless(h(10, 9), skip, 2))
            return false;
        if (writes)
            get(r9, *value);
        get(r8, *by);
        e_.alu(Alu::Add, r8, number);
        e_.shift(Shift::Shl, r8, 2);
        if (!writes) {
            call(reinterpret_cast<const void*>(&EventTranslator::read_register));
            e_.store(place({Operand::Temporary, l(27, 21)}), rax);
            return true;
        }
        Label& out = odd();
        call(reinterpret_cast<const void*>(&EventTranslator::write_register));
        e_.test(rax, rax);
        e_.jump(If::Equal, out);
        changed_ = true;
        return true;
    }
    default: return false;
    }
}

// ---- what translated code calls

std::uint32_t EventTranslator::check(EventTranslator* t, Block* block) {
    const std::uint8_t* const code = t->code_at(block->address);
    if (!code || std::memcmp(code, block->words.data(), 8 * block->words.size()) != 0)
        return 0;
    block->checked = t->epoch_;
    return 1;
}
std::uint32_t EventTranslator::word(EventTranslator* t, std::uint32_t left, std::uint32_t at) {
    t->core_.done_ = t->until_ - left;
    return t->core_.world_.word(at);
}
void EventTranslator::set_word(EventTranslator* t, std::uint32_t left, std::uint32_t at, std::uint32_t value) {
    t->core_.done_ = t->until_ - left;
    t->epoch_++;
    t->core_.world_.set_word(at, value);
}
std::uint32_t EventTranslator::read_register(EventTranslator* t, std::uint32_t left, std::uint32_t offset) {
    t->core_.done_ = t->until_ - left;
    return t->core_.world_.read_register(offset);
}
std::uint32_t EventTranslator::write_register(EventTranslator* t, std::uint32_t left, std::uint32_t offset,
                                              std::uint32_t value) {
    t->core_.done_ = t->until_ - left;
    if (t->core_.world_.timed(offset))
        return 0;
    t->epoch_++;
    t->core_.world_.write_register(offset, value);
    return 1;
}
void EventTranslator::step(EventTranslator* t, std::uint32_t left, EventCore::Task* task) {
    t->core_.done_ = t->until_ - left;
    t->epoch_++;
    t->core_.step(*task);
}

// ---- the translator

EventTranslator::EventTranslator(EventCore& core) : core_(core), memory_(kRoom) { write_common(); }

void EventTranslator::write_common() {
    Emitter e(memory_.begin(), memory_.end());
    const auto own = [&](const auto& member) {
        return Mem{kOwner, static_cast<std::int32_t>(reinterpret_cast<const char*>(&member) -
                                                     reinterpret_cast<const char*>(this))};
    };
    way_in_ = e.here();
    e.address(kOwner, this);
    e.load64(kPrimary, own(primary_));
    e.load64(kShared, own(shared_));
    e.jump(own(go_));
    e.align(16);
    indirect_ = e.here();  // eax: the name of where to go on
    places_.write_jump(e);
    static const EventCore::Task task{};
    e.alu(Alu::And, rax, (1u << kAtBits) - 1);
    e.store(Mem{rbx, static_cast<std::int32_t>(reinterpret_cast<const char*>(&task.at) -
                                               reinterpret_cast<const char*>(&task))},
            rax);
    e.keep(rax, static_cast<std::uint32_t>(Out::Next));
    e.jump_to(memory_.leave());
    e.align(64);
    start_ = at_ = e.here();
}

const std::uint8_t* EventTranslator::code_at(std::uint32_t address) {
    try {
        return core_.world_.code(address);
    } catch (const GpuFault&) {
        return nullptr;  // the interpreter will say so
    }
}

void EventTranslator::forget_all() {
    places_.forget();
    blocks_.clear();
    bases_.clear();
    stale_.clear();
    at_ = start_;
}

const std::uint8_t* EventTranslator::translate(std::uint32_t name, std::uint32_t base) {
    const std::uint32_t address = base + 8 * (name & ((1u << kAtBits) - 1));
    const std::uint8_t* const from = code_at(address);
    if (!from)
        return nullptr;
    Block& block = blocks_.emplace_back();
    block.address = address;
    block.checked = epoch_;
    EventWriter writer(*this, name, base);
    const std::uint8_t* const code = writer.write(from, block);
    if (!code) {
        blocks_.pop_back();
        return nullptr;
    }
    at_ = writer.end();
    made_++;
    if (const auto old = stale_.find(name); old != stale_.end()) {
        Emitter(old->second, old->second + 16).jump_to(code);
        stale_.erase(old);
    }
    return code;
}

std::uint64_t EventTranslator::run(EventCore::Task& task, std::uint64_t most) {
    if (task.at >> kAtBits)
        return 0;
    auto known = std::ranges::find(bases_, task.base);
    if (known == bases_.end()) {
        if (bases_.size() >= 1000)
            forget_all();
        bases_.push_back(task.base);
        known = bases_.end() - 1;
    }
    std::uint32_t bank = static_cast<std::uint32_t>(known - bases_.begin()) << kAtBits;
    epoch_++;  // nobody has said what happened since the last time
    primary_ = task.primary.data();
    shared_ = core_.shared_[task.pipe].data();
    if (task.shares)
        std::swap(primary_, shared_);
    const std::uint64_t before = core_.done_;
    std::uint64_t used = 0;
    std::uint8_t* link = nullptr;
    while (used < most && !(task.at >> kAtBits)) {
        const std::uint32_t name = bank | task.at;
        auto& place = places_.find(name);
        const std::uint8_t* code = place.code;
        if (!code) {
            if (place.seen == vitaemu::Places<0>::kNever)
                break;
            if (place.seen++ < patience)
                break;
            try {
                code = translate(name, task.base);
            } catch (const Emitter::OutOfRoom&) {  // everything anew
                forget_all();
                bases_.push_back(task.base);
                bank = 0;
                link = nullptr;
                continue;
            }
            places_.set(name, code);
            if (!code)
                break;
        }
        if (link)
            Emitter::set_jump(link, code);
        link = nullptr;
        go_ = code;
        const auto given = static_cast<std::uint32_t>(std::min<std::uint64_t>(most - used, 1u << 30));
        until_ = before + used + given;
        const CodeMemory::Out out = memory_.enter(&task, given, way_in_);
        used += given - out.left;
        core_.done_ = before + used;
        const auto why = static_cast<Out>(out.why);
        if (why == Out::Linked) {
            link = link_;
        } else if (why == Out::Stale) {
            const std::uint32_t gone = bank | task.at;
            if (const std::uint8_t* const old = places_.find(gone).code)
                stale_[gone] = memory_.writable(old);
            places_.drop(gone);
        } else if (why != Out::Next) {
            break;
        }
    }
    ran_ += used;
    return used;
}

}  // namespace vitaemu
