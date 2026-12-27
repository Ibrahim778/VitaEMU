#include "cpu/mep/mep_translator.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include "cpu/mep/mep_writer.h"

namespace vitaemu {
using x64::none, x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rbp, x64::rsi, x64::rdi, x64::r8, x64::r9, x64::r10,
    x64::r11, x64::r12, x64::r13, x64::r14, x64::r15;
using x64::Reg, x64::If, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::size_t kRoom = 32 << 20;
constexpr unsigned kMostInsns = 32;
constexpr Reg kLeft = r15;  // how many instructions are left
// Registers for the core's. Those that a function may change come last.
constexpr Reg kHomes[] = {rsi, rdi, rbp, r12, r13, r14, r8, r9, r10, r11};
}  // namespace

// ---- the translator

MepTranslator::MepTranslator(const MepCpu& like) : memory_(kRoom), places_(kPlaces) { write_common(like); }

void MepTranslator::write_common(const MepCpu& like) {
    const auto at = [&](const void* member) {
        return Mem{rbx,
                   static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&like))};
    };
    Emitter e(memory_.begin(), memory_.end());
    // eax: an address. rdx becomes where it is in the host's memory if one of the other windows has
    // it, and the carry is set if none does.
    find_window_ = e.here();
    for (unsigned n = 1; n < 4; n++) {
        Emitter::Label next;
        e.mov(rdx, rax);
        e.alu(Alu::Sub, rdx, at(&like.host_.window[n].base));
        e.alu(Alu::Cmp, rdx, at(&like.host_.window[n].size));
        e.jump(If::NotBelow, next);
        e.alu64(Alu::Add, rdx, at(static_cast<const void*>(&like.host_.window[n].bytes)));  // never carries
        e.ret();
        e.bind(next);
    }
    e.byte(0xF9);  // stc
    e.ret();
    // eax: the name of a place to go on at.
    e.align(16);
    indirect_ = e.here();
    static_assert(sizeof(Place) == 16);
    Emitter::Label unknown;
    e.mov(rcx, rax);
    e.shift(Shift::Shr, rcx, 9);
    e.alu(Alu::Xor, rcx, rax);
    e.shift(Shift::Shr, rcx, 1);
    e.alu(Alu::And, rcx, kPlaces - 1);
    e.shift(Shift::Shl, rcx, 4);
    e.address(rdx, places_.data());
    e.alu64(Alu::Add, rdx, rcx);
    e.alu(Alu::Cmp, rax, Mem{rdx, 0});
    e.jump(If::NotEqual, unknown);
    e.load64(rdx, Mem{rdx, 8});
    e.test64(rdx, rdx);
    e.jump(If::Equal, unknown);
    e.jump(rdx);
    e.bind(unknown);
    e.alu(Alu::And, rax, ~1u);
    e.store(at(&like.pc_), rax);
    e.mov(rax, static_cast<std::uint32_t>(Out::Next));
    e.jump_to(memory_.leave());
    e.align(64);
    start_ = at_ = e.here();
}

void MepTranslator::forget_all() {
    std::ranges::fill(places_, Place{});
    versions_.clear();
    sites_.clear();
    at_ = start_;
    flushed_at_ = ran_;
    flushes_++;
}

const std::uint8_t* MepTranslator::find(std::uint32_t name) {
    Place& place = places_[index(name)];
    if (place.name != name) {
        const auto it = versions_.find(name);
        place = {name, 0, it == versions_.end() ? nullptr : it->second.first};
    }
    return place.code;
}

const std::uint8_t* MepTranslator::translate(MepCpu& cpu, std::uint32_t name) {
    Versions* versions = &versions_[name];
    if (versions->count >= kMostVersions) {
        if (ran_ - flushed_at_ < kBetweenFlushes)
            return nullptr;
        forget_all();
        versions = &versions_[name];
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        try {
            MepWriter writer(*this, cpu, name);
            if (!writer.gather())
                return nullptr;
            std::uint8_t* otherwise = nullptr;
            const std::uint8_t* const code = writer.write(otherwise);
            at_ = writer.end();
            if (versions->first) {
                Emitter::set_jump(versions->otherwise, code);
            } else {
                versions->first = code;
            }
            versions->otherwise = otherwise;
            versions->count++;
            blocks_++;
            Place& place = places_[index(name)];
            place = {name, 0, versions->first};
            return versions->first;
        } catch (const Emitter::OutOfRoom&) {
            forget_all();
            versions = &versions_[name];
        }
    }
    return nullptr;
}

MepTranslator::Then MepTranslator::run(MepCpu& cpu, std::uint32_t& left) {
    if (mappings_ != cpu.bus_.mappings()) {
        forget_all();
        mappings_ = cpu.bus_.mappings();
    }
    if (cpu.mappings_ != mappings_) {
        std::ranges::fill(cpu.host_.window, MepCpu::Host::Window{});
        return Then::InterpretOne;  // which finds them anew
    }
    cpu.host_.ends = cpu.instructions_ + left;
    cpu.host_.budget = cpu.budget_;
    std::uint8_t* link = nullptr;
    bool more = false;  // the versions there are do not fit
    const auto done = [&](Then then) {
        cpu.instructions_ = cpu.host_.ends - left;
        cpu.tell_access();
        return then;
    };
    for (;;) {
        if (!left)
            return done(Then::Go);
        const std::uint32_t name = cpu.pc_ | (cpu.bundles() ? 1 : 0);
        const std::uint8_t* code = more ? nullptr : find(name);
        if (!code) {
            Place& place = places_[index(name)];
            if (!more && place.seen++ < patience)
                return done(Then::Interpret);
            const std::uint64_t before = flushes_;
            code = translate(cpu, name);
            if (flushes_ != before)
                link = nullptr;  // that jump is no more
            if (!code)
                return done(Then::Interpret);
        }
        if (link)
            Emitter::set_jump(link, code);
        const CodeMemory::Out out = memory_.enter(&cpu, left, code);
        ran_ += left - out.left;
        left = out.left;
        link = nullptr;
        more = false;
        switch (static_cast<Out>(out.why)) {
        case Out::Next: break;
        case Out::NextLinked: link = cpu.host_.link; break;
        case Out::Unlike: more = true; break;
        case Out::Short: return done(Then::Interpret);
        case Out::One: return done(Then::InterpretOne);
        case Out::Finish: return done(Then::Finish);
        }
    }
}

std::uint32_t MepTranslator::perform(MepCpu* cpu, const Site* site, std::uint32_t left) {
    MepCpu& c = *cpu;
    const MepCpu::Step& step = site->step;
    c.tell_access();
    c.pc_ = site->pc;
    c.next_pc_ = site->pc + step.length;
    c.instructions_ = c.host_.ends - left - site->rest;
    c.note_progress();
    c.branched_ = c.elsewhere_ = false;
    c.repeat_tail_ = site->tail;
    c.run_code_ = site->code;
    c.run_bytes_ = site->bytes;
    if (step.vector) {
        c.run_bundle(step, site->part);
    } else {
        step.exec(c, step.op, step.ext);
    }
    if (c.faulted_)
        return 0;
    if (step.touches != MepTouches::Anything && !c.branched_ && !c.elsewhere_) {
        c.repeat_tail_ = false;
        return 1;
    }
    return finish(c, *site) ? 2 : 0;
}

std::uint32_t MepTranslator::perform_apart(MepCpu* cpu, const Site* site, std::uint32_t left) {
    const std::uint32_t r = perform(cpu, site, left);
    if (r != 1)
        return r;
    cpu->repeat_tail_ = site->tail;
    return finish(*cpu, *site) ? 2 : 0;
}

// What run() does after an instruction, if that is only to go on.
bool MepTranslator::finish(MepCpu& c, const Site& site) {
    if (site.tail || site.pc == (c.ctrl[mepreg::rpe] & ~1u) || c.sleeping_ || c.budget_ != c.host_.budget ||
        c.cbus_.timer_enabled() || c.interrupted() || c.diag_.stopped())
        return false;
    c.pc_ = c.next_pc_;
    return true;
}

// ---- one block

MepWriter::MepWriter(MepTranslator& owner, const MepCpu& cpu, std::uint32_t name)
    : owner_(owner),
      like_(cpu),
      name_(name),
      pc_(name & ~1u),
      e_(owner.at_, owner.memory_.end()),
      vector_(e_, static_cast<std::int32_t>(reinterpret_cast<const char*>(&cpu.vector) -
                                            reinterpret_cast<const char*>(&cpu))) {
    homes_.in.fill(none);
    homes_.who.fill(kNobody);
}

bool MepWriter::ends(const Insn& i) {
    switch (i.op) {
    case MepOp::stc: {
        const unsigned number = (i.step.op & 1u) << 4 | (i.step.op >> 4 & 15u);
        return number == mepreg::rpe || number == mepreg::psw || number == mepreg::exc || number == mepreg::cfg ||
               number == mepreg::dbg || i.step.vector;
    }
    default: return i.step.touches == MepTouches::Anything;
    }
}

bool MepWriter::gather() {
    const Addr first = pc_ & ~7u;
    if (!like_.at_hand(like_.code_, first, 8) || (mode() && pc_ & 7))
        return false;
    code_ = like_.code_.bytes + (first - like_.code_.base);
    const std::uint64_t there =
        std::min<std::uint64_t>(like_.code_.size - (first - like_.code_.base), 8 * (kMostInsns + 2)) & ~7ull;
    const auto word = [&](unsigned n) {
        std::uint64_t v;
        std::memcpy(&v, code_ + 8 * n, 8);
        return v;
    };
    const auto halfword = [&](unsigned offset) {
        std::uint16_t v;
        std::memcpy(&v, code_ + like_.lane(offset, 2), 2);
        return v;
    };
    const auto row = [](std::uint16_t op, std::uint16_t ext) {
        const MepInsn* const insn = mep_decode(op, ext);
        return insn ? static_cast<int>(insn - mep_table().data()) : -1;
    };
    const std::uint32_t loop = like_.ctrl[mepreg::rpe];
    const unsigned start = pc_ - first;
    unsigned offset = start;
    bool tail = false;
    while (insns_.size() < kMostInsns + (tail ? 1u : 0u) && offset + (mode() ? 8 : 4) <= there) {
        Insn i;
        if (mode()) {
            const std::uint64_t bundle = like_.swapped_lanes ? std::rotl(word(offset / 8), 32) : word(offset / 8);
            if (!MepCpu::decode(bundle, i.step, i.part))
                break;
            const bool two_words = (i.step.op >> 14) == 3;
            const bool vector_only = (i.part.slot == Ivc2::Slot::P0 && i.part.first) || (i.step.op & 0xF00F) == 0xF007;
            const int n = vector_only ? -1 : row(i.step.op, two_words ? i.step.ext : std::uint16_t{0});
            i.op = n < 0 ? MepOp::syncm : static_cast<MepOp>(n);
        } else {
            const std::uint16_t op = halfword(offset);
            const std::uint16_t ext = halfword(offset + 2);
            const int n = row(op, ext);
            if (n < 0)
                break;
            const MepInsn& insn = mep_table()[static_cast<std::size_t>(n)];
            i.step.exec = insn.exec;
            i.step.op = op;
            i.step.ext = insn.length == 4 ? ext : std::uint16_t{0};
            i.step.length = insn.length;
            i.step.touches = insn.touches;
            i.op = static_cast<MepOp>(n);
        }
        i.pc = first + offset;
        offset += i.step.length;
        insns_.push_back(i);
        if (tail) {
            has_tail_ = true;
            break;
        }
        if (i.pc == (loop & ~1u)) {
            loop_end_ = loop;
            tail = true;
            if (ends(i))
                break;
            continue;
        }
        if (ends(i))
            break;
    }
    if (insns_.empty())
        return false;
    count_ = static_cast<std::uint32_t>(insns_.size());
    length_ = offset - start;
    for (unsigned n = 0; n < (offset + 7) / 8; n++)
        words_.push_back(word(n));
    return true;
}

const std::uint8_t* MepWriter::write(std::uint8_t*& otherwise) {
    e_.align(16);
    const std::uint8_t* const entry = e_.here();
    Label unlike;
    Label too_short;
    // Does it fit: the end of a repeat block, and the program itself.
    if (loop_end_ != 1 || like_.ctrl[mepreg::rpe] - pc_ < length_) {
        e_.alu(Alu::Cmp, ctrl(mepreg::rpe), like_.ctrl[mepreg::rpe]);
        e_.jump(If::NotEqual, unlike);
    } else {
        e_.load(rax, ctrl(mepreg::rpe));
        e_.alu(Alu::Sub, rax, pc_);
        e_.alu(Alu::Cmp, rax, length_);
        e_.jump(If::Below, unlike);
    }
    e_.address(rdx, code_);
    for (std::size_t n = 0; n < words_.size(); n++) {
        e_.mov64(rax, words_[n]);
        e_.alu64(Alu::Cmp, rax, Mem{rdx, static_cast<std::int32_t>(8 * n)});
        e_.jump(If::NotEqual, unlike);
    }
    e_.bind(body_);
    e_.alu(Alu::Sub, kLeft, count_);
    e_.jump(If::Below, too_short);

    for (now_ = 0; now_ < insns_.size(); now_++) {
        in_tail_ = has_tail_ && now_ + 1 == insns_.size();
        homes_.locked = 0;
        one(now_);
    }

    stubs_.write();
    e_.bind(too_short);
    e_.alu(Alu::Add, kLeft, count_);
    e_.store(at(&like_.pc_), pc_);
    leave(Out::Short);
    e_.bind(unlike);
    otherwise = e_.here() + 1;
    e_.jump_to(e_.here() + 5);
    e_.store(at(&like_.pc_), pc_);
    leave(Out::Unlike);
    return entry;
}

void MepWriter::leave(Out why) {
    e_.mov(rax, static_cast<std::uint32_t>(why));
    e_.jump_to(owner_.memory_.leave());
}

void MepWriter::add_to_left(std::uint32_t n) {
    if (n)
        e_.alu(Alu::Add, kLeft, n);
}

void MepWriter::note_access(std::uint32_t access) {
    if (access != 1)
        e_.store(at(&like_.host_.last_access), access);
}

void MepWriter::hand_over(If c) {
    Label* const out = &labels_.emplace_back();
    e_.jump(c, *out);
    later([this, out, before = before_this()] {
        e_.bind(*out);
        hand_over_now(before);
    });
}

void MepWriter::hand_over_now(const Before& b) {
    put_back(b.kept);
    note_access(b.access);
    Label out;
    perform(insns_[b.insn], b.rest, b.tail, reinterpret_cast<const void*>(&MepTranslator::perform_apart));
    e_.jump(If::Equal, out);
    go_on(insns_[b.insn], b.rest);
    e_.bind(out);
    leave_unfinished(b.rest);
}

void MepWriter::perform(const Insn& i, std::uint32_t rest, bool tail, const void* function) {
    MepTranslator::Site& site = owner_.sites_.emplace_back();
    site.step = i.step;
    site.part = i.part;
    site.pc = i.pc;
    site.rest = rest;
    site.code = code_;
    site.bytes = 8 * words_.size();
    site.tail = tail;
    e_.mov64(rcx, rbx);
    e_.address(rdx, &site);
    e_.mov(r8, kLeft);
    e_.call(function);
    e_.test(rax, rax);
}

void MepWriter::go_on(const Insn& i, std::uint32_t rest) {
    add_to_left(rest - 1);
    e_.load(rax, at(&like_.pc_));
    if (i.op == MepOp::reti || i.op == MepOp::ret || i.op == MepOp::jmp_rm || i.op == MepOp::jsrv ||
        i.op == MepOp::bsrv || i.op == MepOp::stc) {
        e_.load(rcx, ctrl(mepreg::psw));
        e_.shift(Shift::Shr, rcx, std::countr_zero(meppsw::om));
        e_.alu(Alu::And, rcx, 1u);
        e_.alu(Alu::Or, rax, rcx);
    } else if (mode()) {
        e_.alu(Alu::Or, rax, 1u);
    }
    go_to_eax();
}

void MepWriter::leave_unfinished(std::uint32_t rest) {
    add_to_left(rest);
    leave(Out::Finish);
}

void MepWriter::go_to(std::uint32_t name) {
    if (name == name_) {  // nothing that the way in looks at can have changed
        e_.jump(body_);
        return;
    }
    e_.jump_to(e_.here() + 5);
    std::uint8_t* const jump = e_.here() - 4;
    e_.store(at(&like_.pc_), name & ~1u);
    e_.address(rax, jump);
    e_.store64(at(&like_.host_.link), rax);
    leave(Out::NextLinked);
}

void MepWriter::go_to_eax() { e_.jump_to(owner_.indirect_); }

void MepWriter::go_to_if(If c, std::uint32_t name) {
    Label* const out = &labels_.emplace_back();
    e_.jump(c, *out);
    later([this, out, name, kept = changed(), rest = rest() - 1, access = access_] {
        e_.bind(*out);
        put_back(kept);
        add_to_left(rest);
        note_access(access);
        go_to(name);
    });
}

// ---- registers

MepWriter::Changed MepWriter::changed() const {
    Changed c{};
    for (unsigned g = 0; g < 16; g++)
        c.in[g] = homes_.dirty >> g & 1 ? homes_.in[g] : none;
    return c;
}

void MepWriter::put_back(const Changed& c) {
    for (unsigned g = 0; g < 16; g++) {
        if (c.in[g] != none)
            e_.store(gpr(g), c.in[g]);
    }
}

void MepWriter::write_back() {
    put_back(changed());
    homes_.dirty = 0;
}

void MepWriter::forget() {
    homes_.in.fill(none);
    homes_.who.fill(kNobody);
}

Reg MepWriter::place_for(unsigned g) {
    Reg best = none;
    for (Reg r : kHomes) {
        if (homes_.locked >> r & 1)
            continue;
        if (homes_.who[r] == kNobody) {
            best = r;
            break;
        }
        if (best == none || homes_.used[r] < homes_.used[best])
            best = r;
    }
    if (const unsigned before = homes_.who[best]; before != kNobody) {
        if (homes_.dirty >> before & 1)
            e_.store(gpr(before), best);
        homes_.dirty &= static_cast<std::uint16_t>(~(1u << before));
        homes_.in[before] = none;
    }
    homes_.who[best] = static_cast<std::uint8_t>(g);
    homes_.in[g] = best;
    return best;
}

Reg MepWriter::get(unsigned g) {
    Reg r = homes_.in[g];
    if (r == none) {
        r = place_for(g);
        e_.load(r, gpr(g));
    }
    homes_.used[r] = ++homes_.clock;
    homes_.locked |= static_cast<std::uint16_t>(1u << r);
    return r;
}

Reg MepWriter::change(unsigned g) {
    const Reg r = get(g);
    homes_.dirty |= static_cast<std::uint16_t>(1u << g);
    return r;
}

Reg MepWriter::set(unsigned g) {
    Reg r = homes_.in[g];
    if (r == none)
        r = place_for(g);
    homes_.used[r] = ++homes_.clock;
    homes_.locked |= static_cast<std::uint16_t>(1u << r);
    homes_.dirty |= static_cast<std::uint16_t>(1u << g);
    return r;
}

// ---- instructions

// The instruction, and what comes after it: the end of a repeat block, or the way out.
void MepWriter::one(std::size_t n) {
    const Insn& i = insns_[n];
    const bool last = n + 1 == insns_.size();
    const bool goes = natively(i);
    if (!goes)
        by_function(i);
    if (ends(i))
        return;  // it has its own ways out
    const std::uint32_t next = i.pc + i.step.length;
    if (in_tail_) {
        // Back to where the block begins, which hardly ever changes.
        write_back();
        note_access();
        const std::uint32_t begin = like_.ctrl[mepreg::rpb];
        Label other;
        e_.alu(Alu::Cmp, ctrl(mepreg::rpb), begin);
        e_.jump(If::NotEqual, other);
        go_to(begin & ~1u | mode());
        e_.bind(other);
        e_.load(rax, ctrl(mepreg::rpb));
        e_.alu(Alu::And, rax, ~1u);
        if (mode())
            e_.alu(Alu::Or, rax, 1u);
        go_to_eax();
        return;
    }
    if (loop_end_ != 1 && i.pc == (loop_end_ & ~1u)) {
        if (!(loop_end_ & 1)) {
            e_.load(rax, ctrl(mepreg::rpc));
            e_.alu(Alu::Sub, rax, 1u);
            go_to_if(If::Below, next | mode());
            e_.store(ctrl(mepreg::rpc), rax);
        }
        if (last) {  // the last one of it is not for here
            write_back();
            note_access();
            e_.store(at(&like_.pc_), next);
            e_.store8(at(&like_.repeat_tail_), std::uint8_t{1});
            leave(Out::One);
        }
        return;
    }
    if (last) {
        write_back();
        note_access();
        go_to(next | mode());
    }
}

void MepWriter::by_function(const Insn& i) {
    write_back();
    forget();
    note_access();
    access_ = 1;
    perform(i, rest(), in_tail_, reinterpret_cast<const void*>(&MepTranslator::perform));
    if (ends(i)) {
        Label out;
        e_.jump(If::Equal, out);
        go_on(i, rest());
        e_.bind(out);
        leave_unfinished(rest());
        return;
    }
    Label* const out = &labels_.emplace_back();
    e_.alu(Alu::Cmp, rax, 1u);
    e_.jump(If::NotEqual, *out);
    later([this, out, &i, rest = rest()] {
        Label unfinished;
        e_.bind(*out);
        e_.jump(If::Below, unfinished);
        go_on(i, rest);
        e_.bind(unfinished);
        leave_unfinished(rest);
    });
}

}  // namespace vitaemu
