#include "hw/soc/mixer_translator.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <utility>

#include "cpu/jit/stubs.h"
#include "cpu/jit/x64_emitter.h"
#include "hw/soc/mixer_core.h"
#include "hw/soc/mixer_registers.h"

namespace vitaemu {
using mixer::kA, mixer::kInput, mixer::kFlags, mixer::kOutside, mixer::flag;
using mixer::kIsZero, mixer::kIsNegative, mixer::kIsLimited, mixer::kHasCommand;
using mixer::kPointer, mixer::kRing, mixer::kStep, mixer::kSecondStep, mixer::kMode, mixer::kTimes, mixer::kJump;
using x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rbp, x64::rsi, x64::rdi, x64::r8, x64::r9, x64::r10, x64::r11,
    x64::r12, x64::r13, x64::r14, x64::r15;
using x64::Reg, x64::If, x64::opposite, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::size_t kRoom = 2 << 20;
constexpr std::size_t kMostSteps = 48;
constexpr std::int32_t kWhole = -0x1000000;  // of an accumulator, all but what is behind the point

// What the PC's registers hold all the time; rbx is the MixerCore. r02 and r03 are there with
// their sign in all 64 bits. rax, rcx and rdx are for anything, r11 for the value that goes somewhere.
constexpr Reg kFirst = r12, kSecond = r13, kSum = r14, kX02 = rsi, kY03 = rdi, kFlagBits = rbp, kLeft = r15;
constexpr Reg kXMemory = r8, kYMemory = r9, kLate = r10, kValue = r11;  // these four do not outlive a call

constexpr std::int32_t kOfSum = flag(kIsZero) | flag(kIsNegative), kOfCut = flag(kIsLimited), kAllFlags = -1;
}  // namespace

// ---- one block

class MixerWriter {
public:
    using Out = MixerTranslator::Out;
    using Kind = MixerCore::Kind;
    using Place = MixerCore::Place;
    using Step = MixerCore::Step;
    MixerWriter(MixerTranslator& owner, const MixerCore& core, unsigned name)
        : owner_(owner), like_(core), name_(name), late_(name >> 12), e_(owner.at_, owner.memory_.end()) {}
    const std::uint8_t* write();  // nullptr: its first instruction is for the interpreter
    std::uint8_t* end() const { return e_.here(); }

    static void write_common(MixerTranslator& owner);

private:
    using Label = Emitter::Label;

    // Where in the MixerCore that `like` shows the shape of.
    template <class T>
    static Mem at(const MixerCore& like, const T* member) {
        return {rbx, static_cast<std::int32_t>(reinterpret_cast<const char*>(member) -
                                               reinterpret_cast<const char*>(&like))};
    }
    template <class T>
    Mem at(const T* member) const {
        return at(like_, member);
    }
    Mem reg(unsigned n) const { return at(&like_.r_[n]); }
    const Step& step(unsigned pc) const { return like_.steps_[pc & (MixerCore::kMemory - 1)]; }

    static bool plain(const Step& s);  // it goes on behind it, and can be done here
    static bool wide(const Step& s) {
        return s.kind == Kind::MoveWide || s.kind == Kind::SetPair || s.kind == Kind::LoadBoth ||
               s.kind == Kind::Change;
    }
    static std::int32_t uses(const Step& s);  // flags
    static std::int32_t sets(const Step& s);

    void perform(const Step& s, std::int32_t wanted);
    void multiply(const Step& s);
    void arithmetic(const Step& s, std::int32_t wanted);
    void move(const Step& s, std::int32_t wanted);
    void last(const Step& s, unsigned pc);  // one that is not plain

    // eax: where a pointer points; then it goes on. Changes ecx and edx.
    void access(unsigned pointer_and_how);
    void load_x(unsigned how) {
        access(how);
        e_.load32s(kX02, Mem{kXMemory, 0, rax, 2});
    }
    void load_y(unsigned how) {
        access(how);
        e_.load32s(kY03, Mem{kYMemory, 0, rax, 2});
    }
    void pointer_changed(unsigned r, const std::int32_t* value);  // to this one, or to what is in kValue
    void cut(Reg accumulator,
             bool tells = false);  // into rax, with its sign; whether it was too much into the flags. Changes rcx.
    void middle(Reg to, Reg accumulator);  // the word as it is
    void beside(const Step& s);            // what a branch does besides
    void land();                           // what was multiplied before is there now
    template <class F>
    void call(F* function);  // rcx, edx and r8d are its arguments

    void later(std::function<void()> f) { stubs_.add(std::move(f)); }
    void leave(Out why, unsigned pc, unsigned late);
    void hand_over(If c, unsigned pc);  // the instruction there, before anything of it is done
    void go_to(unsigned pc);
    void go_to_eax();
    If holds(unsigned condition);  // not for `always`

    static std::int32_t on_sample(MixerCore* core, unsigned input) { return core->sample(input); }
    static void on_output(MixerCore* core, std::int32_t v) { core->out_.push_back(v); }
    static void on_filter(MixerCore* core, unsigned at, unsigned times) { core->filter(core->steps_[at], times); }

    MixerTranslator& owner_;
    const MixerCore& like_;
    const unsigned name_;
    unsigned late_;  // which accumulator gets what is in kLate, after this instruction
    Emitter e_;
    unsigned steps_ = 0, before_ = 0;  // in this block, and before this one
    std::uint8_t* entry_ = nullptr;
    std::deque<Label> labels_;
    Stubs stubs_;
};

bool MixerWriter::plain(const Step& s) {
    switch (s.kind) {
    case Kind::Move:
    case Kind::MoveWide: return s.from != Place::Command;
    case Kind::Nothing:
    case Kind::Multiply:
    case Kind::SumOn:
    case Kind::Arithmetic:
    case Kind::SetPair:
    case Kind::LoadBoth:
    case Kind::Change:
    case Kind::Only: return true;
    default: return false;
    }
}

std::int32_t MixerWriter::uses(const Step& s) {
    if (s.kind == Kind::Move || s.kind == Kind::MoveWide)
        return s.from == Place::Flags ? kAllFlags : 0;
    if (s.kind == Kind::Change)
        return s.a == kFlags ? kAllFlags : 0;
    return s.kind == Kind::Only ? kAllFlags : 0;
}

std::int32_t MixerWriter::sets(const Step& s) {
    if (s.kind == Kind::Arithmetic)
        return kOfSum;
    if (s.kind == Kind::Move || s.kind == Kind::MoveWide)
        return (s.from == Place::Accumulator ? kOfCut : 0) | (s.into == Place::Flags ? kOfSum | kOfCut : 0);
    return 0;
}

const std::uint8_t* MixerWriter::write() {
    const unsigned first = name_ & 0xFFF;
    std::vector<std::pair<unsigned, const Step*>> all;  // the plain ones
    unsigned pc = first;
    while (all.size() < kMostSteps && plain(step(pc))) {
        const Step& s = step(pc);
        all.emplace_back(pc & 0xFFF, &s);
        pc += wide(s) ? 2 : 1;
        if (s.ends)
            break;
    }
    const bool to_end =
        all.size() < kMostSteps && !(!all.empty() && all.back().second->ends);  // the next one is not plain
    const Step& behind = step(pc);
    // One of those for the interpreter ends the block before it.
    const bool also =
        to_end &&
        (behind.kind == Kind::Repeat || behind.kind == Kind::Filter ||
         (!behind.ends && (behind.kind == Kind::Jump || behind.kind == Kind::Return || behind.kind == Kind::Branch ||
                           (behind.kind == Kind::BranchLate && plain(step(pc + 2))))));
    if (all.empty() && !also)
        return nullptr;
    steps_ = static_cast<unsigned>(all.size()) + also + (also && behind.kind == Kind::BranchLate);

    std::vector<std::int32_t> wanted(all.size());  // of the flags that it sets
    std::int32_t needed = kAllFlags;
    for (std::size_t n = all.size(); n-- > 0;) {
        const Step& s = *all[n].second;
        wanted[n] = needed;
        needed = (needed & ~sets(s)) | uses(s);
    }

    e_.align(16);
    entry_ = e_.here();
    // The last instruction that it may do at all is the interpreter's, who says that it was too many.
    Label& too_many = labels_.emplace_back();
    e_.alu(Alu::Sub, kLeft, steps_);
    e_.jump(If::NotAbove, too_many);
    later([this, &too_many, late = late_, first] {
        e_.bind(too_many);
        e_.alu(Alu::Add, kLeft, steps_);
        leave(Out::One, first, late);
    });
    for (std::size_t n = 0; n < all.size(); n++, before_++)
        perform(*all[n].second, wanted[n]);
    if (also) {
        last(behind, pc & 0xFFF);
    } else if (!all.empty() && all.back().second->ends) {
        // The end of a block that is repeated, if that is the one, and as often as it is.
        const unsigned end = all.back().first;
        const auto& steps = like_.steps_;
        const auto is_one = [&](const Step& s) { return s.kind == Kind::Repeat && s.to == end; };
        Label on;
        e_.load(rax, at(&like_.block_left_));
        e_.test(rax, rax);
        e_.jump(If::Equal, on);
        e_.alu(Alu::Cmp, at(&like_.block_end_), end);
        e_.jump(If::NotEqual, on);
        e_.alu(Alu::Sub, rax, 1u);
        e_.store(at(&like_.block_left_), rax);
        e_.jump(If::Equal, on);
        if (std::count_if(steps.begin(), steps.end(), is_one) == 1) {
            go_to(static_cast<unsigned>(std::ranges::find_if(steps, is_one) - steps.begin()) + 2);
        } else {
            e_.load(rax, at(&like_.block_));
            go_to_eax();
        }
        e_.bind(on);
        go_to(pc);
    } else {
        go_to(pc);
    }
    stubs_.write();
    return entry_;
}

// ---- ways out

void MixerWriter::leave(Out why, unsigned pc, unsigned late) {
    e_.store(at(&like_.quick_.pc), pc & 0xFFF);
    e_.store(at(&like_.quick_.late_to), late);
    e_.mov(rax, static_cast<std::uint32_t>(why));
    e_.jump_to(owner_.way_out_);
}

void MixerWriter::hand_over(If c, unsigned pc) {
    Label& out = labels_.emplace_back();
    e_.jump(c, out);
    later([this, &out, pc, late = late_, rest = steps_ - before_] {
        e_.bind(out);
        e_.alu(Alu::Add, kLeft, rest);
        leave(Out::One, pc, late);
    });
}

void MixerWriter::go_to(unsigned pc) {
    const unsigned name = late_ << 12 | (pc & 0xFFF);
    if (name == name_) {
        e_.jump_to(entry_);
    } else if (const std::uint8_t* const code = owner_.places_[name].code) {
        e_.jump_to(code);
    } else {
        e_.jump_to(e_.here() + 5);  // until it is there
        std::uint8_t* const jump = e_.here() - 4;
        e_.address(rax, jump);
        e_.store64(at(&like_.host_.link), rax);
        leave(Out::Linked, pc, late_);
    }
}

void MixerWriter::go_to_eax() {
    static_assert(sizeof(MixerTranslator::Place) == 16);
    Label unknown;
    e_.alu(Alu::And, rax, 0xFFFu);
    e_.store(at(&like_.quick_.pc), rax);
    e_.shift(Shift::Shl, rax, 4);
    e_.address(rcx, &owner_.places_[late_ << 12]);
    e_.load64(rcx, Mem{rcx, 0, rax, 0});
    e_.test64(rcx, rcx);
    e_.jump(If::Equal, unknown);
    e_.jump(rcx);
    e_.bind(unknown);
    e_.store(at(&like_.quick_.late_to), late_);
    e_.mov(rax, static_cast<std::uint32_t>(Out::Next));
    e_.jump_to(owner_.way_out_);
}

If MixerWriter::holds(unsigned condition) {
    e_.test(kFlagBits, 1u << (condition >> 3 & 15));
    return condition >> 7 ? If::NotEqual : If::Equal;
}

void MixerWriter::land() {
    if (late_)
        e_.mov64(late_ == 1 ? kFirst : kSecond, kLate);
    late_ = 0;
}

template <class F>
void MixerWriter::call(F* function) {
    if (late_)
        e_.store64(at(&like_.quick_.late), kLate);
    e_.mov64(rcx, rbx);
    e_.call(reinterpret_cast<const void*>(function));
    e_.load64(kXMemory, at(&like_.host_.x));
    e_.load64(kYMemory, at(&like_.host_.y));
    if (late_)
        e_.load64(kLate, at(&like_.quick_.late));
}

// ---- pieces of instructions

void MixerWriter::access(unsigned pointer_and_how) {
    const unsigned pointer = pointer_and_how >> 3;
    const unsigned how = pointer_and_how & 7;
    e_.load(rax, reg(kPointer[pointer]));
    if (how < 2)
        return;
    const Mem last = reg(kRing[pointer]);
    Label by_itself;
    Label not_over;
    e_.load(rcx, at(&like_.ring_[pointer]));
    e_.mov(rdx, rax);
    e_.alu(Alu::And, rdx, rcx);
    if (how == 2) {
        e_.alu(Alu::Add, rdx, 1u);
    } else if (how == 3) {
        e_.alu(Alu::Sub, rdx, 1u);
    } else {
        e_.alu(Alu::Add, rdx, at(&like_.goes_[pointer][how]));
    }
    e_.alu(Alu::Cmp, rcx, last);
    e_.jump(If::Equal, by_itself);
    e_.alu(Alu::Cmp, rdx, last);
    e_.jump(If::NotGreater, not_over);
    e_.alu(Alu::Sub, rdx, last);
    e_.alu(Alu::Sub, rdx, 1u);
    e_.jump(by_itself);
    e_.bind(not_over);
    e_.test(rdx, rdx);
    e_.jump(If::NoSign, by_itself);
    e_.alu(Alu::Add, rdx, last);
    e_.alu(Alu::Add, rdx, 1u);
    e_.bind(by_itself);
    e_.alu(Alu::And, rdx, rcx);
    e_.invert(rcx);
    e_.alu(Alu::And, rcx, rax);  // no pointer has more than 12 bits
    e_.alu(Alu::Or, rcx, rdx);
    e_.store(reg(kPointer[pointer]), rcx);
}

// MixerCore::pointer_changed.
void MixerWriter::pointer_changed(unsigned r, const std::int32_t* value) {
    for (unsigned n = 0; n < 4; n++) {
        const bool one = r == kStep[n];
        const bool other = r == kSecondStep[n];
        if (one || other) {
            const auto& goes = like_.goes_[n];
            if (value) {
                e_.store(at(&goes[one ? 4 : 6]), static_cast<std::uint32_t>(*value));
                e_.store(at(&goes[one ? 5 : 7]), static_cast<std::uint32_t>(-*value));
            } else {
                e_.store(at(&goes[one ? 4 : 6]), kValue);
                e_.mov(rax, kValue);
                e_.neg(rax);
                e_.store(at(&goes[one ? 5 : 7]), rax);
            }
        } else if (r == kRing[n]) {
            if (value) {
                e_.mov(rax, static_cast<std::uint32_t>(*value));
            } else {
                e_.mov(rax, kValue);
            }
            for (const unsigned by : {1u, 2u, 4u, 8u}) {
                e_.mov(rcx, rax);
                e_.shift(Shift::Shr, rcx, by);
                e_.alu(Alu::Or, rax, rcx);
            }
            e_.store(at(&like_.ring_[n]), rax);
        }
    }
}

void MixerWriter::cut(Reg accumulator, bool tells) {
    Label& over = labels_.emplace_back();
    Label& back = labels_.emplace_back();
    if (tells)
        e_.alu(Alu::And, kFlagBits, ~static_cast<std::uint32_t>(kOfCut));
    e_.mov64(rax, accumulator);
    e_.shift64(Shift::Sar, rax, 24);
    e_.lea64(rcx, Mem{rax, 0x800000});
    e_.alu64(Alu::Cmp, rcx, 0xFFFFFF);
    e_.jump(If::Above, over);
    e_.bind(back);
    later([this, tells, &over, &back] {
        e_.bind(over);
        if (tells)
            e_.alu(Alu::Or, kFlagBits, static_cast<std::uint32_t>(kOfCut));
        e_.shift64(Shift::Sar, rax, 63);
        e_.alu64(Alu::Xor, rax, 0x7FFFFF);
        e_.jump(back);
    });
}

void MixerWriter::middle(Reg to, Reg accumulator) {
    e_.mov64(to, accumulator);
    e_.shift64(Shift::Shl, to, 16);
    e_.shift64(Shift::Sar, to, 40);
}

void MixerWriter::beside(const Step& s) {
    if (s.b == 6) {
        middle(kX02, kFirst);
    } else if (s.b) {
        load_x(s.b);
    }
}

// ---- instructions

void MixerWriter::perform(const Step& s, std::int32_t wanted) {
    switch (s.kind) {
    case Kind::Multiply: {
        multiply(s);
        return;
    }
    case Kind::SumOn:
        e_.mov64(kValue, kX02);
        e_.imul64(kValue, kY03);
        e_.lea64(kSum, Mem{kSum, 0, kValue, 1});
        load_x(s.x);
        load_y(s.y);
        break;
    case Kind::Arithmetic: arithmetic(s, wanted); break;
    case Kind::Move:
    case Kind::MoveWide: move(s, wanted); break;
    case Kind::SetPair: {
        const std::int32_t one = s.to;
        const std::int32_t other = s.value;
        e_.store(reg(s.a), static_cast<std::uint32_t>(one));
        e_.store(reg(s.a + 8u), static_cast<std::uint32_t>(other));
        if (s.a & 4) {
            pointer_changed(s.a, &one);
            pointer_changed(s.a + 8u, &other);
        }
        break;
    }
    case Kind::LoadBoth:
        e_.load32s(kX02, Mem{kXMemory, s.to * 4});
        e_.load32s(kY03, Mem{kYMemory, s.value * 4});
        break;
    case Kind::Change: {
        const Alu op = s.b ? Alu::Or : Alu::And;
        const auto bits = static_cast<std::uint32_t>(s.b ? s.value : ~s.value);
        if (s.a == kFlags) {
            e_.alu(op, kFlagBits, bits);
        } else {
            e_.alu(op, reg(s.a), bits);
        }
        break;
    }
    case Kind::Only: {
        if (!s.b)
            break;
        Label on;
        if (s.a >> 3 & 15)
            e_.jump(opposite(holds(s.a)), on);
        if (s.b == 6) {
            middle(kY03, kFirst);
        } else {
            load_y(2 << 3 | s.b);
        }
        e_.bind(on);
        break;
    }
    default: break;
    }
    land();
}

void MixerWriter::multiply(const Step& s) {
    // All that it takes is as it was before: so first of all its result, into kValue or the sum.
    const auto product = [&](unsigned doubled) {
        e_.mov64(kValue, kX02);
        e_.imul64(kValue, kY03);
        e_.shift64(Shift::Shl, kValue, doubled);
    };
    const auto rounded = [&] {
        Label on;
        e_.alu(Alu::Cmp, reg(kMode), 0u);
        e_.jump(If::Equal, on);
        e_.alu64(Alu::Add, kValue, 0x800000);
        e_.alu64(Alu::And, kValue, kWhole);
        e_.bind(on);
    };
    const auto cut_product = [&](Reg accumulator) {
        cut(accumulator);
        e_.imul64(rax, kY03);
        e_.alu64(Alu::Add, rax, rax);
        e_.mov64(kSum, rax);
    };
    unsigned late = 1;
    switch (s.what) {
    case 0x00:
        late = s.side == 4;
        if (late) {
            e_.mov64(kValue, kX02);
            e_.shift64(Shift::Shl, kValue, 24);
        }
        break;
    case 0x01:
        product(1);
        late = 2;
        break;
    case 0x02: product(1); break;
    case 0x04:
        product(1);
        e_.alu64(Alu::Add, kValue, kSum);
        rounded();
        break;
    case 0x06:
        product(1);
        e_.alu64(Alu::Add, kValue, kSum);
        e_.alu64(Alu::Add, kValue, kValue);
        rounded();
        break;
    case 0x07:
        product(2);
        rounded();
        break;
    case 0x08:
        product(5);
        rounded();
        break;
    case 0x0C: e_.mov64(kValue, kSum); break;
    case 0x0D:
        e_.mov64(kValue, kFirst);
        e_.shift64(Shift::Sar, kValue, 1);
        break;
    case 0x0E:
        e_.mov64(kValue, kFirst);
        e_.shift64(Shift::Shl, kValue, 4);
        break;
    case 0x0F:
        e_.mov64(kValue, kFirst);
        e_.shift64(Shift::Shl, kValue, 8);
        break;
    case 0x10:
        product(1);
        e_.mov64(kSum, kValue);
        late = 0;
        break;
    case 0x11:
        product(1);
        e_.alu64(Alu::Add, kSum, kValue);
        late = 0;
        break;
    case 0x12:
        product(1);
        e_.lea64(kSum, Mem{kFirst, 0, kValue, 0});
        late = 0;
        break;
    case 0x14:
        cut_product(kFirst);
        late = 0;
        break;
    default:
        cut_product(kSecond);
        late = 0;
        break;
    }
    if (s.side < 4) {
        if (s.x && s.side & 1) {
            access(s.x);
            e_.mov(rdx, rax);
            cut(kFirst);
            e_.store(Mem{kXMemory, 0, rdx, 2}, rax);
        } else if (s.x) {
            load_x(s.x);
        } else if (s.side) {
            cut(kFirst);
            e_.mov64(kX02, rax);
        }
    } else if (s.side == 7) {
        e_.load32s(kX02, reg(6));
    } else if (s.side > 4) {
        cut(s.side == 5 ? kSecond : kFirst);
        e_.mov64(kX02, rax);
    }
    if (s.y == 8) {
        e_.load32s(kY03, reg(5));
    } else if (s.y) {
        load_y(s.y);
    }
    land();
    if (late)
        e_.mov64(kLate, kValue);
    late_ = late;
}

void MixerWriter::arithmetic(const Step& s, std::int32_t wanted) {
    const auto side = [&](Reg to, unsigned which, bool is_a) {
        if (which == 0) {
            e_.mov64(to, std::uint64_t{is_a ? 0x1000000u : 0u});
        } else if (which == 1) {
            e_.mov64(to, kFirst);
        } else {
            e_.mov64(to, which == 2 ? kX02 : kY03);
            e_.shift64(Shift::Shl, to, 24);
        }
    };
    switch (s.what >> 1) {
    case 0x60 >> 1:
        side(kValue, s.a, true);
        side(rcx, s.b, false);
        e_.alu64(Alu::Add, kValue, rcx);
        break;
    case 0x62 >> 1:
    case 0x70 >> 1:
        side(kValue, s.b, false);
        side(rcx, s.a, true);
        e_.alu64(Alu::Sub, kValue, rcx);
        break;
    case 0x72 >> 1:
        side(kValue, s.a, true);
        e_.mov64(rcx, kValue);
        e_.shift64(Shift::Sar, rcx, 63);
        e_.alu64(Alu::Xor, kValue, rcx);
        e_.alu64(Alu::Sub, kValue, rcx);
        break;
    default:
        side(kValue, s.a, true);
        side(rcx, s.b, false);
        e_.alu64(s.what >> 1 == 0x82 >> 1 ? Alu::And : Alu::Or, kValue, rcx);
        e_.alu64(Alu::And, kValue, kWhole);
        break;
    }
    if (wanted & kOfSum) {
        e_.test64(kValue, kValue);
        e_.set(If::Equal, rax);
        e_.set(If::Sign, rcx);
        e_.zero8(rax, rax);
        e_.zero8(rcx, rcx);
        e_.shift(Shift::Shl, rax, kIsZero);
        e_.shift(Shift::Shl, rcx, kIsNegative);
        e_.alu(Alu::And, kFlagBits, ~static_cast<std::uint32_t>(kOfSum));
        e_.alu(Alu::Or, kFlagBits, rax);
        e_.alu(Alu::Or, kFlagBits, rcx);
    }
    if (s.x && s.side) {
        access(s.x);
        middle(rcx, kFirst);  // as it was
        e_.store(Mem{kXMemory, 0, rax, 2}, rcx);
    } else if (s.x) {
        load_x(s.x);
    }
    if (s.y)
        load_y(s.y);
    if (s.what != 0x70)
        e_.mov64(s.what & 1 ? kSecond : kFirst, kValue);
}

void MixerWriter::move(const Step& s, std::int32_t wanted) {
    const Reg from = s.b < kA ? kFirst : kSecond;
    const Reg into = s.a < kA ? kFirst : kSecond;
    // The value, with its sign.
    switch (s.from) {
    case Place::Constant: e_.mov64(kValue, static_cast<std::uint64_t>(std::int64_t{s.value})); break;
    case Place::X: e_.mov64(kValue, kX02); break;
    case Place::Y: e_.mov64(kValue, kY03); break;
    case Place::Register:
    case Place::Pointers: e_.load32s(kValue, reg(s.b)); break;
    case Place::AtXPointer:
        access(s.b & 0x1F);
        e_.load32s(kValue, Mem{kXMemory, 0, rax, 2});
        break;
    case Place::AtYPointer:
        access(s.b & 0x1F);
        e_.load32s(kValue, Mem{kYMemory, 0, rax, 2});
        break;
    case Place::AtX: e_.load32s(kValue, Mem{kXMemory, s.to * 4}); break;
    case Place::AtY: e_.load32s(kValue, Mem{kYMemory, s.to * 4}); break;
    case Place::Accumulator:
        cut(from, wanted & kOfCut);
        e_.mov64(kValue, rax);
        break;
    case Place::Low:
        e_.mov(kValue, from);
        e_.alu(Alu::And, kValue, 0xFFFFFFu);
        e_.shift(Shift::Shr, kValue, 1);
        break;
    case Place::Middle: middle(kValue, from); break;
    case Place::Top:
        e_.mov64(kValue, from);
        e_.shift64(Shift::Sar, kValue, 48);
        break;
    case Place::Flags: e_.sign32(kValue, kFlagBits); break;
    case Place::Port:
        e_.mov(rdx, std::uint32_t{s.b - kInput});
        call(on_sample);
        e_.sign32(kValue, rax);
        break;
    default: break;
    }
    switch (s.into) {
    case Place::X: e_.mov64(kX02, kValue); break;
    case Place::Y: e_.mov64(kY03, kValue); break;
    case Place::Register: e_.store(reg(s.a), kValue); break;
    case Place::Pointers:
        e_.alu(Alu::And, kValue, 0xFFFu);
        e_.store(reg(s.a), kValue);
        if (s.a & 4)
            pointer_changed(s.a, nullptr);
        break;
    case Place::AtXPointer:
        access(s.a & 0x1F);
        e_.store(Mem{kXMemory, 0, rax, 2}, kValue);
        break;
    case Place::AtYPointer:
        access(s.a & 0x1F);
        e_.store(Mem{kYMemory, 0, rax, 2}, kValue);
        break;
    case Place::AtX: e_.store(Mem{kXMemory, s.to * 4}, kValue); break;
    case Place::AtY: e_.store(Mem{kYMemory, s.to * 4}, kValue); break;
    case Place::Accumulator:
        e_.shift64(Shift::Shl, kValue, 24);
        e_.mov64(into, kValue);
        break;
    case Place::Low:
        e_.alu(Alu::Add, kValue, kValue);
        e_.alu(Alu::And, kValue, 0xFFFFFFu);
        e_.alu64(Alu::And, into, kWhole);
        e_.alu64(Alu::Or, into, kValue);
        break;
    case Place::Middle:
        e_.shift64(Shift::Shl, kValue, 24);
        e_.alu(Alu::And, into, 0xFFFFFFu);  // and the upper half becomes 0
        e_.alu64(Alu::Or, into, kValue);
        break;
    case Place::Top:
        e_.shift64(Shift::Shl, kValue, 56);
        e_.shift64(Shift::Sar, kValue, 8);
        e_.shift64(Shift::Shl, into, 16);
        e_.shift64(Shift::Shr, into, 16);
        e_.alu64(Alu::Or, into, kValue);
        break;
    case Place::Flags:
        e_.alu(Alu::And, kValue, ~static_cast<std::uint32_t>(kOutside));
        e_.alu(Alu::And, kFlagBits, static_cast<std::uint32_t>(kOutside));
        e_.alu(Alu::Or, kFlagBits, kValue);
        break;
    case Place::Port:
        e_.mov(rdx, kValue);
        call(on_output);
        break;
    default: break;
    }
}

void MixerWriter::last(const Step& s, unsigned pc) {
    switch (s.kind) {
    case Kind::Repeat:
    case Kind::Filter: {
        if (s.value < 0) {
            e_.load(rax, reg(kTimes));
            e_.test(rax, rax);
            hand_over(If::Equal, pc);
        } else {
            e_.mov(rax, static_cast<std::uint32_t>(s.value));
        }
        e_.store(at(&like_.block_), pc + 2);
        e_.store(at(&like_.block_end_), std::uint32_t{s.to});
        if (s.kind == Kind::Repeat) {
            e_.store(at(&like_.block_left_), rax);
            land();
            go_to(pc + 2);
            return;
        }
        e_.store(at(&like_.block_left_), 0u);
        e_.store(at(&like_.quick_.x), kX02);
        e_.store(at(&like_.quick_.y), kY03);
        e_.store64(at(&like_.quick_.sum), kSum);
        e_.mov(rdx, pc);
        e_.mov(r8, rax);
        call(on_filter);
        e_.load32s(kX02, at(&like_.quick_.x));
        e_.load32s(kY03, at(&like_.quick_.y));
        e_.load64(kSum, at(&like_.quick_.sum));
        land();
        go_to(s.to + 1u);
        return;
    }
    case Kind::Jump:
        land();
        e_.load(rax, reg(kJump));
        go_to_eax();
        return;
    case Kind::Return:
        e_.alu(Alu::Cmp, at(&like_.host_.interrupt), 0u);
        hand_over(If::Equal, pc);
        land();
        leave(Out::Over, pc + 1, late_);
        return;
    case Kind::Branch: {
        beside(s);
        land();
        if (!(s.a >> 3 & 15)) {
            go_to(s.to);
            return;
        }
        Label taken;
        if ((s.a >> 3 & 15) == kHasCommand) {  // where it waits for one it is done, but not in an interrupt
            Label there;
            e_.test(kFlagBits, static_cast<std::uint32_t>(flag(kHasCommand)));
            e_.jump(If::NotEqual, there);
            const unsigned without = s.a >> 7 ? pc + 2 : s.to;
            const unsigned with = s.a >> 7 ? s.to : pc + 2;
            e_.alu(Alu::Cmp, at(&like_.host_.interrupt), 0u);
            Label waits;
            e_.jump(If::Equal, waits);
            go_to(without);
            e_.bind(waits);
            leave(Out::Over, without, 0);
            e_.bind(there);
            go_to(with);
            return;
        }
        e_.jump(holds(s.a), taken);
        go_to(pc + 2);
        e_.bind(taken);
        go_to(s.to);
        return;
    }
    default: {  // BranchLate: one more, and then it goes there
        beside(s);
        land();
        before_++;
        Label on;
        const bool always = !(s.a >> 3 & 15);
        if (!always)
            e_.jump(opposite(holds(s.a)), on);
        perform(step(pc + 2), kAllFlags);
        go_to(s.to);
        if (!always) {
            late_ = 0;  // as it was before that one
            e_.bind(on);
            e_.alu(Alu::Add, kLeft, 1u);
            go_to(pc + 2);
        }
        return;
    }
    }
}

// ---- the translator

void MixerWriter::write_common(MixerTranslator& owner) {
    const MixerCore like;
    const auto at = [&](const auto* member) { return MixerWriter::at(like, member); };
    Emitter e(owner.memory_.begin(), owner.memory_.end());
    owner.way_in_ = e.here();
    e.load64(kFirst, at(like.quick_.wide.data()));
    e.load64(kSecond, at(&like.quick_.wide[1]));
    e.load64(kSum, at(&like.quick_.sum));
    e.load64(kLate, at(&like.quick_.late));
    e.load32s(kX02, at(&like.quick_.x));
    e.load32s(kY03, at(&like.quick_.y));
    e.load(kFlagBits, at(&like.quick_.flags));
    e.load64(kXMemory, at(&like.host_.x));
    e.load64(kYMemory, at(&like.host_.y));
    e.jump(at(&like.host_.go));
    e.align(16);
    owner.way_out_ = e.here();
    e.store64(at(like.quick_.wide.data()), kFirst);
    e.store64(at(&like.quick_.wide[1]), kSecond);
    e.store64(at(&like.quick_.sum), kSum);
    e.store64(at(&like.quick_.late), kLate);
    e.store(at(&like.quick_.x), kX02);
    e.store(at(&like.quick_.y), kY03);
    e.store(at(&like.quick_.flags), kFlagBits);
    e.jump_to(owner.memory_.leave());
    e.align(64);
    owner.start_ = owner.at_ = e.here();
}

MixerTranslator::MixerTranslator() : memory_(kRoom), places_(kPlaces) { MixerWriter::write_common(*this); }

void MixerTranslator::forget() {
    std::ranges::fill(places_, Place{});
    at_ = start_;
}

const std::uint8_t* MixerTranslator::translate(const MixerCore& core, unsigned name) {
    for (int attempt = 0; attempt < 2; attempt++) {
        try {
            MixerWriter writer(*this, core, name);
            const std::uint8_t* const code = writer.write();
            if (code) {
                at_ = writer.end();
                blocks_++;
            }
            places_[name] = {code, code ? 0 : kNever};
            return code;
        } catch (const Emitter::OutOfRoom&) {
            forget();
        }
    }
    return nullptr;
}

bool MixerTranslator::run(MixerCore& core) {
    core.host_.x = core.x_.data();
    core.host_.y = core.y_.data();
    const std::uint32_t before = core.left_;
    const auto done = [&](bool over) {
        ran_ += before - core.left_;
        handed_over_ += !over;
        return over;
    };
    std::uint8_t* link = nullptr;
    for (;;) {
        const unsigned name = core.quick_.late_to << 12 | (core.quick_.pc & 0xFFF);
        Place& place = places_[name];
        const std::uint8_t* code = place.code;
        if (!code) {
            if (place.seen == kNever)
                return done(false);
            if (place.seen++ < patience)
                return done(false);
            const std::uint8_t* const room = at_;
            code = translate(core, name);
            if (!code)
                return done(false);
            if (at_ < room)
                link = nullptr;  // everything was thrown away, that jump too
        }
        if (link)
            Emitter::set_jump(link, code);
        link = nullptr;
        core.host_.go = code;
        const CodeMemory::Out out = memory_.enter(&core, core.left_, way_in_);
        core.left_ = out.left;
        switch (static_cast<Out>(out.why)) {
        case Out::Next: break;
        case Out::Linked: link = core.host_.link; break;
        case Out::One: return done(false);
        case Out::Over: return done(true);
        }
    }
}

}  // namespace vitaemu
