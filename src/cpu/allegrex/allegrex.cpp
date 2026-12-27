#include "cpu/allegrex/allegrex.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#include "cpu/allegrex/allegrex_clock.h"
#include "cpu/allegrex/allegrex_translator.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kResetVector = 0xBFC00000;
constexpr std::uint32_t kPhysical = 0x1FFFFFFF;  // the segment bits come off
constexpr std::uint64_t kCountPeriod = 1ull << 32;
constexpr std::uint64_t kReportEvery = 4096;  // how often the diagnostics hear of progress
constexpr unsigned kLine = 64;                // of the instruction cache
constexpr std::uint64_t kWorthIt = 64;        // cycles; for fewer, going into translated code is not
// What Config says: two caches of 16 KiB.
constexpr std::uint32_t kConfig = 2u << 9 | 2u << 6;

std::string hex8(std::uint32_t v) {
    char text[12];
    std::snprintf(text, sizeof text, "%08x", v);
    return text;
}

}  // namespace

Allegrex::Allegrex(Bus& bus, Diagnostics& diagnostics) : bus_(bus), diag_(diagnostics) { reset(); }
Allegrex::~Allegrex() = default;

void Allegrex::translated(bool on) {
    translate_ = on && !clock_;
    translator_.reset();
}

void Allegrex::take_time(std::unique_ptr<AllegrexClock> clock) {
    clock_ = std::move(clock);
    caches_.reset();
    if (clock_) {
        caches_ = std::make_unique<AllegrexCaches>(AllegrexCaches::Memory{
            [this](Addr at, AllegrexCaches::Bytes& bytes) {
                if (bus_.read_block(at, bytes))
                    return true;
                for (unsigned n = 0; n < kLine; n += 4) {  // the video RAM's other orders are devices
                    std::uint32_t word = 0;
                    if (!bus_.read(at + n, 4, word, &line_fault_))
                        return false;
                    std::memcpy(&bytes[n], &word, 4);
                }
                return true;
            },
            [this](Addr at, const AllegrexCaches::Bytes& bytes) {
                if (bus_.write_block(at, bytes))
                    return true;
                for (unsigned n = 0; n < kLine; n += 4) {
                    std::uint32_t word;
                    std::memcpy(&word, &bytes[n], 4);
                    if (!bus_.write(at + n, 4, word, &line_fault_))
                        return false;
                }
                return true;
            }});
    }
    code_line_ = nullptr;
    translated(translated_by_default);
}

void Allegrex::exact_vectors(bool on) {
    exact_vectors_ = on;
    vfpu.reset(on);
    translator_.reset();
}

void Allegrex::reset() {
    std::ranges::fill(gpr, 0u);
    std::ranges::fill(fpr, 0u);
    std::ranges::fill(cop0, 0u);
    std::ranges::fill(ctrl0, 0u);
    hi = lo = fcr31 = 0;
    vfpu.reset(exact_vectors_);
    cop0[c0::status] = c0status::erl;
    cop0[c0::config] = kConfig;
    set_pc(kResetVector);
    ll_ = sleeping_ = faulted_ = exit_ = false;
    irq_lines_ = 0;
    timer_pending_ = false;
    count_offset_ = static_cast<std::uint32_t>(0 - time_);
    arm_timer();
    update_mode();
    pages_.clear();
    page_ = nullptr;
    page_at_ = 1;
    if (translator_)
        translator_->forget_all();
    if (caches_)
        caches_->reset();
    code_line_ = nullptr;
}

void Allegrex::set_pc(std::uint32_t pc) {
    pc_ = pc;
    next_pc_ = pc + 4;
    branch_ = false;
}

bool Allegrex::kernel() const { return !user_; }

void Allegrex::update_mode() {
    const std::uint32_t s = cop0[c0::status];
    const bool user = (s & c0status::ksu) == c0status::user && !(s & (c0status::exl | c0status::erl));
    if (user != user_)
        page_at_ = 1;  // the next fetch is checked again
    user_ = user;
}

// ---------------------------------------------------------------- interrupts and time

void Allegrex::update_cause() {
    cop0[c0::cause] = (cop0[c0::cause] & ~(c0cause::ip & ~c0cause::software)) | irq_lines_ << 10 |
                      (timer_pending_ ? c0cause::timer : 0);
    attention_ = true;
}

void Allegrex::set_irq(unsigned line, bool level) {
    if (line >= 6)
        return;
    irq_lines_ = level ? irq_lines_ | 1u << line : irq_lines_ & ~(1u << line);
    update_cause();
}

void Allegrex::arm_timer() {
    const std::uint32_t count = static_cast<std::uint32_t>(time_) + count_offset_;
    const std::uint32_t left = cop0[c0::compare] - count;
    timer_at_ = time_ + (left ? left : kCountPeriod);
    attention_ = true;
}

void Allegrex::pass(std::uint64_t cycles) {
    owed_ -= std::min(owed_, cycles);
    time_ += cycles;
    if (time_ >= timer_at_) {
        timer_at_ += ((time_ - timer_at_) / kCountPeriod + 1) * kCountPeriod;
        timer_pending_ = true;
        update_cause();
    }
}

std::uint32_t Allegrex::read_cop0(unsigned reg) {
    switch (reg) {
    case c0::count: return static_cast<std::uint32_t>(time_) + count_offset_;
    case c0::badvaddr:
    case c0::compare:
    case c0::status:
    case c0::cause:
    case c0::epc:
    case c0::prid:
    case c0::config:
    case c0::syscall:
    case c0::cpuid:
    case c0::debug24:
    case c0::ebase:
    case c0::taglo:
    case c0::taghi:
    case c0::errorepc: return cop0[reg];
    default: stop("unknown register", "read of coprocessor 0 register " + std::to_string(reg)); return 0;
    }
}

void Allegrex::write_cop0(unsigned reg, std::uint32_t value) {
    switch (reg) {
    case c0::count:
        count_offset_ = value - static_cast<std::uint32_t>(time_);
        arm_timer();
        return;
    case c0::compare:
        cop0[reg] = value;
        timer_pending_ = false;
        update_cause();
        arm_timer();
        return;
    case c0::status:
        cop0[reg] = value;
        update_mode();
        break;
    case c0::cause: cop0[reg] = (cop0[reg] & ~c0cause::software) | (value & c0cause::software); break;
    case c0::epc:
    case c0::syscall:
    case c0::debug24:
    case c0::ebase:
    case c0::taglo:
    case c0::taghi:
    case c0::errorepc: cop0[reg] = value; break;
    case c0::badvaddr:  // these only report
    case c0::prid:
    case c0::config:
    case c0::cpuid: break;
    default: stop("unknown register", "write of coprocessor 0 register " + std::to_string(reg)); return;
    }
    attention_ = true;
}

// ---------------------------------------------------------------- exceptions and stops

void Allegrex::take_exception(unsigned code, std::uint32_t at, bool in_delay_slot, unsigned unit) {
    std::uint32_t& status = cop0[c0::status];
    std::uint32_t& cause = cop0[c0::cause];
    if (!(status & c0status::exl)) {
        cop0[c0::epc] = in_delay_slot ? at - 4 : at;
        cause = (cause & ~c0cause::bd) | (in_delay_slot ? c0cause::bd : 0);
        status |= c0status::exl;
    }
    cause = (cause & ~(c0cause::code | c0cause::ce)) | code << 2 | unit << 28;
    set_pc(cop0[c0::ebase]);
    ll_ = false;
    update_mode();
    attention_ = true;
}

void Allegrex::nmi() {
    cop0[c0::errorepc] = branch_ ? pc_ - 4 : pc_;
    cop0[c0::status] |= c0status::erl;
    set_pc(kResetVector);
    sleeping_ = false;
    update_mode();
    attention_ = true;
}

void Allegrex::address_error(unsigned code, std::uint32_t vaddr) {
    cop0[c0::badvaddr] = vaddr;
    raise(code);
}

// The run ends on the instruction that caused it.
void Allegrex::stop(const char* kind, const std::string& detail) {
    diag_.stop(kind, cur_, detail);
    set_pc(cur_);
    faulted_ = true;
    attention_ = true;
}

void Allegrex::reserved(std::uint32_t op) {
    const std::string word = diag_.masked(cur_ & kPhysical, 4) ? "<masked>" : hex8(op);
    diag_.event(Channel::Event, "reserved instruction " + word + " at " + hex8(cur_));
    if (stop_on_reserved_instruction) {
        stop("unknown instruction", word + " is not an instruction this core has");
    } else {
        raise(excode::reserved);
    }
}

void Allegrex::fault(const BusFault& f) {
    const char* what = f.access == Access::Read ? "read" : f.access == Access::Write ? "write" : "fetch";
    stop("unmapped access", std::string(what) + " of " + std::to_string(f.size) + " bytes at " + hex8(f.addr) + " (" +
                                bus_.region_name(f.addr) + ")");
}

// ---------------------------------------------------------------- memory

bool Allegrex::translate(std::uint32_t vaddr, unsigned size, bool write, Addr& phys) {
    if ((vaddr & (size - 1)) || (user_ && (vaddr >> 31))) {
        address_error(write ? excode::address_store : excode::address_load, vaddr);
        return false;
    }
    phys = vaddr & kPhysical;
    return true;
}

std::uint8_t* Allegrex::cached(std::uint32_t vaddr, bool write) {
    AllegrexCaches::Fate fate;
    AllegrexCaches::Bytes* const line = caches_->data(vaddr, write, fate);
    clock_->reaches(vaddr, write, true, fate);
    if (!line)
        fault(line_fault_);
    return line ? line->data() + vaddr % kLine : nullptr;
}

bool Allegrex::load(std::uint32_t vaddr, unsigned size, std::uint32_t& value) {
    Addr phys;
    if (!translate(vaddr, size, false, phys))
        return false;
    bus_.set_pc(cur_);
    diag_.set_pc(cur_);
    if (clock_) {
        if (AllegrexCaches::holds(vaddr)) {
            const std::uint8_t* const there = cached(vaddr, false);
            value = 0;
            if (there)
                std::memcpy(&value, there, size);
            return there != nullptr;
        }
        clock_->reaches(vaddr, false, false, {});
    }
    BusFault f;
    if (!bus_.read(phys, size, value, &f)) {
        fault(f);
        return false;
    }
    if (diag_.stopped())
        attention_ = true;
    return true;
}

bool Allegrex::store(std::uint32_t vaddr, unsigned size, std::uint32_t value) {
    Addr phys;
    if (!translate(vaddr, size, true, phys))
        return false;
    bus_.set_pc(cur_);
    diag_.set_pc(cur_);
    if (clock_) {
        if (AllegrexCaches::holds(vaddr)) {
            std::uint8_t* const there = cached(vaddr, true);
            if (there)
                std::memcpy(there, &value, size);
            return there != nullptr;
        }
        clock_->reaches(vaddr, true, false, {});
    }
    BusFault f;
    if (!bus_.write(phys, size, value, &f)) {
        fault(f);
        return false;
    }
    if (diag_.stopped())
        attention_ = true;
    return true;
}

// ---------------------------------------------------------------- kept code

// With the caches: from the line that is there, whatever memory has now.
bool Allegrex::fetch_cached(std::uint32_t at, std::uint32_t& op) {
    AllegrexCaches::Fate fate;
    if (!code_line_ || code_line_at_ != at / kLine) {
        code_line_ = caches_->code(at, fate);
        code_line_at_ = at / kLine;
        if (!code_line_) {
            line_fault_.access = Access::Execute;
            fault(line_fault_);
            return false;
        }
    }
    clock_->fetches(at, true, fate);
    std::memcpy(&op, code_line_->data() + at % kLine, 4);
    return true;
}

const Allegrex::Slot* Allegrex::fetch(std::uint32_t at) {
    if ((at & 3) || (user_ && (at >> 31))) {
        address_error(excode::address_load, at);
        return nullptr;
    }
    if ((at & ~0xFFFu) != page_at_) {
        std::unique_ptr<Page>& page = pages_[(at & kPhysical) >> 12];
        if (!page)
            page = std::make_unique<Page>();
        page_ = page.get();
        page_at_ = at & ~0xFFFu;
    }
    Slot& slot = (*page_)[(at >> 2) & 1023];
    const bool in_cache = clock_ && AllegrexCaches::holds(at);
    if (!slot.exec || !keep_ || clock_) {
        std::uint32_t op = 0;
        bus_.set_pc(at);
        diag_.set_pc(at);
        if (in_cache) {
            if (!fetch_cached(at, op))
                return nullptr;
            if (!slot.exec || slot.op != op)
                decode(slot, op);
            return &slot;
        }
        BusFault f;
        if (!bus_.read(at & kPhysical, 4, op, &f)) {
            f.access = Access::Execute;
            fault(f);
            return nullptr;
        }
        if (clock_)
            clock_->fetches(at, false, {});
        decode(slot, op);
    }
    return &slot;
}

void Allegrex::invalidate_code(Addr phys, std::uint64_t size) {
    if (!size)
        return;
    const std::uint64_t first = phys >> 2;
    const std::uint64_t last = (std::uint64_t{phys} + size - 1) >> 2;
    for (auto& [number, page] : pages_) {
        const std::uint64_t base = std::uint64_t{number} << 10;
        if (first >= base + 1024 || last < base)
            continue;
        for (std::uint64_t w = std::max(first, base); w <= std::min(last, base + 1023); w++)
            (*page)[static_cast<std::size_t>(w - base)].exec = nullptr;
    }
    if (translator_)
        translator_->code_changed(phys, size);
}

// Operations below 0x10 are the instruction cache's. The one that names a line by its
// address drops that line; the others, which go by index, drop everything.
void Allegrex::cache_op(unsigned kind, std::uint32_t vaddr) {
    if (clock_) {
        AllegrexCaches::Fate fate;
        bus_.set_pc(cur_);
        diag_.set_pc(cur_);
        if (!caches_->obey(kind, vaddr, cop0[c0::taglo], cop0[c0::taghi], fate)) {
            stop("unknown instruction", "cache with command " + hex8(kind));
        } else if (fate.failed) {
            fault(line_fault_);
        }
        clock_->commands(vaddr, fate);
        code_line_ = nullptr;
        return;
    }
    if (kind >= 0x10)
        return;  // the data cache: there is none to keep in step
    if (kind == 0x08) {
        const Addr line = vaddr & kPhysical & ~(kLine - 1);
        const auto found = pages_.find(line >> 12);
        if (found != pages_.end()) {
            for (unsigned i = 0; i < kLine / 4; i++)
                (*found->second)[((line >> 2) & 1023) + i].exec = nullptr;
        }
        if (translator_)
            translator_->code_changed(line, kLine);
    } else {
        for (auto& entry : pages_) {
            for (Slot& slot : *entry.second)
                slot.exec = nullptr;
        }
        if (translator_)
            translator_->forget_all();
    }
}

// ---------------------------------------------------------------- running

bool Allegrex::service(std::uint64_t end, StopReason& reason) {
    diag_.note_instructions(instructions_ - reported_);
    reported_ = instructions_;
    for (;;) {
        if (faulted_ || diag_.stopped()) {
            reason = StopReason::Fault;
            return false;
        }
        pass(0);  // the timer, if its time has come
        if (exit_) {
            exit_ = false;
            reason = StopReason::Requested;
            return false;
        }
        if (!sleeping_)
            break;
        // A request in the mask ends a halt, whether or not it is then taken.
        if (cop0[c0::cause] & cop0[c0::status] & c0cause::ip) {
            sleeping_ = false;
        } else if ((cop0[c0::status] & c0cause::timer) && time_ < end) {
            time_ = std::min(end, timer_at_);  // nothing to do until then
        } else {
            reason = StopReason::Sleep;
            return false;
        }
    }
    if (time_ >= end) {
        reason = StopReason::Budget;
        return false;
    }
    attention_ = false;
    const std::uint32_t status = cop0[c0::status];
    if ((status & c0status::ie) && !(status & (c0status::exl | c0status::erl)) &&
        (cop0[c0::cause] & status & c0cause::ip)) {
        if (branch_) {
            attention_ = true;  // a branch and its delay slot are not parted
        } else {
            take_exception(excode::interrupt, pc_, false, 0);
            attention_ = false;
        }
    }
    limit_ = std::min({end, timer_at_, time_ + kReportEvery});
    return true;
}

unsigned Allegrex::clocks_of(std::uint32_t op) {
    using Went = AllegrexClock::Went;
    const Went went = branch_                      ? (next_pc_ != cur_ + 8 ? Went::Away : Went::On)
                      : pc_ == cur_ + 8 && !delay_ ? Went::OverTheSlot
                                                   : Went::On;
    return clock_->ran(op, gpr, went);
}

void Allegrex::step() {
    cur_ = pc_;
    delay_ = branch_;
    if (const Slot* slot = fetch(cur_)) {
        const Exec exec = slot->exec;
        const std::uint32_t op = slot->op;
        pc_ = next_pc_;
        next_pc_ += 4;
        branch_ = false;
        exec(*this, op);
        gpr[0] = 0;
        instructions_++;
        if (clock_)
            time_ += clocks_of(op) - 1;
    }
    time_++;  // also when the fetch failed: a vector that cannot be fetched must not hang the run
}

RunResult Allegrex::run(std::uint64_t max_cycles) {
    const std::uint64_t start = time_;
    const std::uint64_t end = max_cycles > ~time_ ? ~0ull : time_ + max_cycles;
    StopReason reason = StopReason::Budget;
    update_mode();
    attention_ = true;
    const std::uint64_t paid = std::min(owed_, max_cycles);
    owed_ -= paid;
    time_ += paid;
    if (translate_ && keep_ && !translator_ && max_cycles >= kWorthIt && AllegrexTranslator::possible())
        translator_ = std::make_unique<AllegrexTranslator>(*this);
    const bool translated = translator_ && keep_ && max_cycles >= kWorthIt;
    for (;;) {
        if ((attention_ || time_ >= limit_) && !service(end, reason))
            break;
        if (translated && !branch_ && time_ >= by_hand_until_ && translator_->run())
            continue;
        step();
    }
    if (clock_ && time_ > end)
        owed_ = std::exchange(time_, end) - end;
    diag_.note_instructions(instructions_ - reported_);
    reported_ = instructions_;
    // Whoever uses the bus next: this does not depend on how the last instructions were run.
    bus_.set_pc(pc_);
    diag_.set_pc(pc_);
    return {time_ - start, reason};
}

}  // namespace vitaemu
