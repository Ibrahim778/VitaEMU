#include "cpu/mep/mep.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace vitaemu {
namespace {

std::string hex(std::uint32_t value, int digits) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%0*x", digits, value);
    return buf;
}

}  // namespace

MepCpu::MepCpu(Bus& bus, Diagnostics& diagnostics) : bus_(bus), diag_(diagnostics) { reset(); }

void MepCpu::reset() {
    std::memset(gpr, 0, sizeof gpr);
    std::memset(ctrl, 0, sizeof ctrl);
    // Stand-in: the state the first loader's ROM starts in is not known. Bit 4 set
    // selects the vectors at the uncached address; every program clears it early.
    ctrl[mepreg::cfg] = 0x10;
    pc_ = next_pc_ = 0;
    branched_ = faulted_ = sleeping_ = repeat_tail_ = false;
    vector.reset();
    cbus_.reset();
}

void MepCpu::set_irq(unsigned line, bool level) { cbus_.set_line(line, level); }

std::uint32_t MepCpu::read_ctrl(unsigned number) const {
    number &= 31;
    if (number == mepreg::pc)
        return pc_ + 2;  // the address after the (two-byte) ldc
    return ctrl[number];
}

void MepCpu::write_ctrl(unsigned number, std::uint32_t value) {
    number &= 31;
    std::uint32_t mask = 0xFFFFFFFF;
    switch (number) {
    case mepreg::pc:
    case mepreg::id:
    case mepreg::opt:
    case mepreg::rcfg:
    case mepreg::ccfg:
        mask = 0;
        break;
    case mepreg::lp:
    case mepreg::epc:
    case mepreg::npc:
        mask = media_core ? 0xFFFFFFFF : 0xFFFFFFFE;  // bit 0: the mode to return to
        break;
    case mepreg::rpb:
        mask = 0xFFFFFFFE;
        break;
    case mepreg::sar:
        mask = 0x3F;
        break;
    case mepreg::mb0:
    case mepreg::me0:
    case mepreg::mb1:
    case mepreg::me1:
        mask = 0xFFFF;
        break;
    case mepreg::psw:
        mask = 0x3FF;
        break;
    case mepreg::exc:
        mask = 0x30F0;
        break;
    case mepreg::cfg:
        mask = 0x00C00018;  // the cache bits (0, 1) exist only with a cache, which $ccfg denies
        break;
    case mepreg::dbg:
        mask = (value & 0x400) ? 0x180 : 0x580;
        break;
    default:
        break;
    }
    ctrl[number] = (ctrl[number] & ~mask) | (value & mask);
}

void MepCpu::fault(BusFault f) {
    if (faulted_)
        return;
    faulted_ = true;
    f.addr = lane(f.addr, f.size);  // as the core named it
    const char* what = f.access == Access::Read ? "read" : f.access == Access::Write ? "write" : "fetch";
    diag_.stop("unmapped access", pc_,
               std::string(what) + " of " + std::to_string(f.size) + " bytes at " + hex(f.addr, 8) + " (" +
                   bus_.region_name(f.addr) + ")");
}

// The lowest bits of an address that is not a multiple of the size do not count.
std::uint32_t MepCpu::load(std::uint32_t addr, unsigned size) {
    std::uint32_t value = 0;
    BusFault f;
    if (!bus_.read(lane(addr & ~(size - 1), size), size, value, &f)) {
        fault(f);
        return 0;
    }
    return value;
}

void MepCpu::store(std::uint32_t addr, unsigned size, std::uint32_t value) {
    BusFault f;
    if (faulted_)
        return;  // the load half of a read-modify-write already failed
    if (!bus_.write(lane(addr & ~(size - 1), size), size, value, &f))
        fault(f);
}

std::uint32_t MepCpu::control_bus_read(std::uint32_t reg) {
    std::uint32_t value = 0;
    if (of_the_chip(reg) ? !control_registers->read(reg, value) : !cbus_.read(reg, value) && !(media_core && reg == 1)) {
        if (!faulted_) {
            faulted_ = true;
            diag_.stop("unmapped access", pc_, "read of control bus register " + hex(reg, 4) + ", which is not modelled");
        }
        return 0;
    }
    // The timer's registers, while it counts, report on something that will happen.
    const bool pending = reg >= 0x400 && reg <= 0x405 && cbus_.timer_enabled();
    diag_.on_control_bus(pc_, reg, false, value, pending);
    return value;
}

void MepCpu::control_bus_write(std::uint32_t reg, std::uint32_t value) {
    if (of_the_chip(reg) ? !control_registers->write(reg, value) : !cbus_.write(reg, value) && !(media_core && reg == 1)) {
        if (!faulted_) {
            faulted_ = true;
            diag_.stop("unmapped access", pc_,
                       "write to control bus register " + hex(reg, 4) + ", which is not modelled, or of a value it does not model");
        }
        return;
    }
    diag_.on_control_bus(pc_, reg, true, value);
}

bool MepCpu::can_wake() const { return cbus_.enabled() != 0; }

std::uint32_t MepCpu::vector_base() const {
    if (own_vectors)
        return ctrl[mepreg::cfg] & 0x10 ? 0x0020'0000u : 0;
    return (ctrl[mepreg::cfg] & 0x0040'0010) == 0x10 ? 0x00040000u : 0x00800000u;
}

void MepCpu::branch_or_change_mode(std::uint32_t target) {
    if (media_core && (target & 1))
        ctrl[mepreg::psw] ^= meppsw::om;
    branch(target);
}

void MepCpu::call_in_other_mode(std::uint32_t target) {
    ctrl[mepreg::lp] = next_pc_ | 1;
    ctrl[mepreg::psw] ^= meppsw::om;
    branch(target);
}

void MepCpu::enter_exception(std::uint32_t return_pc, std::uint32_t cause, std::uint32_t vector_offset) {
    ctrl[mepreg::epc] = (return_pc & ~1u) | (bundles() ? 1u : 0u);
    ctrl[mepreg::exc] = (ctrl[mepreg::exc] & ~0xFu) | cause;
    std::uint32_t psw = ctrl[mepreg::psw];
    // The current interrupt-enable and user-mode bits move to their "previous" places
    // and are cleared.
    psw &= ~(meppsw::iep | meppsw::ump);
    psw |= (psw & meppsw::iec) << 1 | (psw & meppsw::umc) << 1;
    psw &= ~(meppsw::iec | meppsw::umc | meppsw::om);
    ctrl[mepreg::psw] = psw;
    branch(vector_base() + vector_offset);
}

void MepCpu::reserved_instruction(std::uint32_t first, int second) {
    const std::uint32_t at = pc_;
    enter_exception(at, 2, 0x08);
    std::string words = hex(first & 0xFFFF, 4);
    if (second >= 0)
        words += " " + hex(static_cast<std::uint32_t>(second) & 0xFFFF, 4);
    if (diag_.masked(at, second >= 0 ? 4 : 2))
        words = "<masked>";  // fetched from a range whose contents are never shown
    diag_.event(Channel::Event, "reserved instruction " + words + " at " + hex(at, 8));
    if (stop_on_reserved_instruction)
        diag_.stop("unknown instruction", at, words + " is not an instruction this core has");
}

void MepCpu::zero_divide() {
    diag_.event(Channel::Event, "division by zero at " + hex(pc_, 8));
    enter_exception(pc_, 3, 0x0C);
}

void MepCpu::return_from_exception() {
    std::uint32_t& psw = ctrl[mepreg::psw];
    if (psw & meppsw::nmi) {
        branch_or_change_mode(ctrl[mepreg::npc]);
        psw &= ~meppsw::nmi;
        return;
    }
    branch_or_change_mode(ctrl[mepreg::epc]);
    psw &= ~(meppsw::iec | meppsw::umc);
    psw |= (psw & meppsw::iep) >> 1 | (psw & meppsw::ump) >> 1;
}

// Called between instructions, with pc_ at the next one to execute.
bool MepCpu::take_pending_interrupt() {
    const std::uint32_t psw = ctrl[mepreg::psw];
    if ((psw & meppsw::nmi) || !(psw & meppsw::iec))
        return false;
    if (psw & ctrl[mepreg::exc] & meppsw::swi_enable) {
        enter_exception(pc_, 5, 0x14);
        pc_ = next_pc_;
        return true;
    }
    const int channel = cbus_.request();
    if (channel >= 0 && (psw & meppsw::hie)) {
        cbus_.accept(static_cast<unsigned>(channel));
        const std::uint32_t per_channel = (own_vectors || (ctrl[mepreg::cfg] & 0x08)) ? 4u * static_cast<unsigned>(channel) : 0;
        enter_exception(pc_, 0, 0x30 + per_channel);
        pc_ = next_pc_;
        return true;
    }
    return false;
}

inline bool MepCpu::fetch(std::uint32_t addr, unsigned size, std::uint32_t& value) {
    const Addr at = lane(addr, size);
    if (code_.has(at, size) && code_mappings_ == bus_.mappings()) {
        const std::uint8_t* const p = code_.bytes + (at - code_.base);
        value = size == 2 ? std::uint32_t{p[0]} | std::uint32_t{p[1]} << 8 : rd32(ByteSpan(p, 4), 0);
        return true;
    }
    return fetch_slowly(at, size, value);
}

bool MepCpu::fetch_slowly(Addr at, unsigned size, std::uint32_t& value) {
    BusFault f;
    if (bus_.read(at, size, value, &f)) {
        code_ = bus_.window(at);
        code_mappings_ = bus_.mappings();
        return true;
    }
    f.access = Access::Execute;
    fault(f);
    return false;
}

inline bool MepCpu::run_instruction() {
    std::uint32_t op = 0, ext = 0;
    if (!fetch(pc_, 2, op))
        return false;
    const MepInsn* insn = nullptr;
    const int row = rows_[op & 0xFFFF];
    if (row >= 0)
        insn = &table_[row];
    const bool two_words = row == -2 || (insn && insn->length == 4);
    if (two_words) {
        if (!fetch(pc_ + 2, 2, ext))
            return false;
        if (row == -2)
            insn = mep_decode(static_cast<std::uint16_t>(op), static_cast<std::uint16_t>(ext));
    }
    if (insn) {
        next_pc_ = pc_ + insn->length;
        insn->exec(*this, op, ext);
    } else {
        next_pc_ = pc_ + (two_words ? 4 : 2);
        reserved_instruction(op, two_words ? static_cast<int>(ext) : -1);
    }
    return true;
}

// Four halfwords. The second slot of the vector unit is the last 28 bits. Before it is
// the first slot, which takes three shapes: beside an instruction of 16 bits it has 20
// bits left; an instruction of 32 bits leaves it none; and a first halfword of the vector
// unit's own form, 1111 .... .... 0111, gives it the eight bits in the middle as well.
bool MepCpu::run_bundle() {
    std::uint32_t low = 0, high = 0;
    if (!fetch(pc_, 4, low) || !fetch(pc_ + 4, 4, high))
        return false;
    const std::uint32_t op = low & 0xFFFF, ext = low >> 16, third = high & 0xFFFF;
    const std::uint32_t short_slot = ext << 4 | third >> 12;
    next_pc_ = pc_ + 8;

    const MepInsn* insn = nullptr;
    Ivc2::Writes first, second;
    bool known = true;
    if ((op & 0xF00F) == 0xF007) {
        known = vector.work_out(Ivc2::Slot::P0, (op >> 4 & 0xFF) << 20 | short_slot, gpr, first);
    } else if (op >> 14 == 3) {
        insn = mep_decode(static_cast<std::uint16_t>(op), static_cast<std::uint16_t>(ext));
        known = insn && insn->length == 4 && third >> 12 == 0;
    } else {
        insn = mep_decode(static_cast<std::uint16_t>(op), 0);
        known = insn && insn->length == 2 && vector.work_out(Ivc2::Slot::P0Short, short_slot, gpr, first);
    }
    if (!known) {
        reserved_instruction(op, static_cast<int>(ext));
        return true;
    }
    if (!vector.work_out(Ivc2::Slot::P1, (third & 0xFFF) << 16 | high >> 16, gpr, second)) {
        reserved_instruction(third, static_cast<int>(high >> 16));
        return true;
    }
    // Every part has read the registers by now, but for the core's instruction, which is
    // why it comes before the results of the others.
    if (insn)
        insn->exec(*this, op, ext);
    vector.commit(first, gpr);
    vector.commit(second, gpr);
    return true;
}

void MepCpu::vector_instruction(std::uint32_t op, std::uint32_t ext) {
    Ivc2::Slot slot = Ivc2::Slot::P1;
    Ivc2::Writes writes;
    std::uint32_t insn = 0;
    if (!media_core || !Ivc2::from_core_form(op, ext, slot, insn) || !vector.work_out(slot, insn, gpr, writes)) {
        reserved_instruction(op, static_cast<int>(ext));
        return;
    }
    vector.commit(writes, gpr);
}

RunResult MepCpu::run(std::uint64_t max_cycles) {
    std::uint64_t done = 0, unreported = 0;
    StopReason reason = StopReason::Budget;
    budget_ = max_cycles;
    for (;;) {
        if (faulted_ || diag_.stopped()) {
            reason = StopReason::Fault;
            break;
        }
        if (sleeping_) {
            // A request from the interrupt controller ends the sleep, whether or not
            // $psw then lets the interrupt be taken.
            if (cbus_.request() < 0) {
                reason = StopReason::Sleep;
                break;
            }
            sleeping_ = false;
            ctrl[mepreg::psw] &= ~meppsw::halt;
        }
        if (done >= budget_)
            break;
        if (!repeat_tail_ && (ctrl[mepreg::psw] & meppsw::iec))
            take_pending_interrupt();

        bus_.set_pc(pc_);
        diag_.set_pc(pc_);
        const std::uint32_t at = pc_;
        branched_ = false;
        if (!(bundles() ? run_bundle() : run_instruction()) || faulted_) {
            // the program counter stays on the instruction that failed
            reason = StopReason::Fault;
            break;
        }

        // Repeat blocks. The instruction at $rpe decides whether the loop continues;
        // the one after it is the last of the block. A taken branch in either place
        // leaves the loop.
        if (repeat_tail_) {
            repeat_tail_ = false;
            if (!branched_)
                next_pc_ = ctrl[mepreg::rpb];
        }
        const std::uint32_t rpe = ctrl[mepreg::rpe];
        if (at == (rpe & ~1u) && !branched_) {
            if (rpe & 1) {
                repeat_tail_ = true;
            } else if (ctrl[mepreg::rpc] > 0) {
                ctrl[mepreg::rpc]--;
                repeat_tail_ = true;
            }
        }

        pc_ = next_pc_;
        if (cbus_.timer_enabled())
            cbus_.tick();
        ++done;
        ++instructions_;
        if (++unreported == 64) {
            diag_.note_instructions(unreported);
            unreported = 0;
        }
    }
    if (unreported)
        diag_.note_instructions(unreported);
    return RunResult{done, reason};
}

}  // namespace vitaemu
