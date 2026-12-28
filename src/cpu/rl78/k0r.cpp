#include "cpu/rl78/k0r.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <utility>

#include "cpu/rl78/k0r_table.h"
#include "cpu/rl78/k0r_translator.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kRamEnd = K0rCpu::kRamBase + K0rCpu::kRamSize;
constexpr std::uint32_t kMirrorBase = 0xF1000;
constexpr std::uint32_t kSpl = 0xFFFF8, kSph = 0xFFFF9, kPsw = 0xFFFFA, kCs = 0xFFFFC, kEs = 0xFFFFD, kPmc = 0xFFFFE;

std::string hex5(std::uint32_t value) { return std::format("0x{:05X}", value); }

bool is_flash(std::uint32_t addr) {
    return addr < K0rCpu::kFlashSize || (addr >= kMirrorBase && addr < K0rCpu::kRamBase);
}
bool is_ram(std::uint32_t addr) { return addr >= K0rCpu::kRamBase && addr < kRamEnd; }

constexpr std::uint64_t kWorthIt = 16;  // clocks: shorter runs are the interpreter's

}  // namespace

K0rCpu::K0rCpu(ByteSpan flash, std::span<std::uint8_t> ram, Bus& registers, Diagnostics& diagnostics)
    : flash_(flash), ram_(ram), bus_(registers), diag_(diagnostics) {
    if (flash.size() != kFlashSize || ram.size() != kRamSize)
        throw std::logic_error("K0rCpu: flash or RAM of the wrong size");
    reset();
}

K0rCpu::~K0rCpu() = default;

void K0rCpu::translated(bool on) {
    translate_ = on;
    translator_.reset();
}

void K0rCpu::wait_for_registers(bool on) {
    waits_ = on;
    translator_.reset();
}

void K0rCpu::set_rom_call(std::uint32_t entry, std::function<void()> call) {
    rom_entry_ = entry;
    rom_call_ = std::move(call);
    translator_.reset();
}

bool K0rCpu::rom_takes(std::uint64_t clocks, std::uint64_t piece) {
    if (in_rom_ || !clocks) {
        in_rom_ = false;
        return true;
    }
    in_rom_ = true;
    rom_sp_ = sp_;
    rom_clocks_ = clocks;
    rom_passed_ = 0;
    rom_piece_ = std::max<std::uint64_t>(piece, 1);
    return false;
}

void K0rCpu::set_irq(unsigned /*line*/, bool /*level*/) {
    throw std::logic_error("K0rCpu has no lines: use set_interrupts");
}

void K0rCpu::reset() {
    pc_ = flash_[0] | flash_[1] << 8;
    set_psw(0x06);
    sp_ = 0;
    es_ = 0x0F;
    cs_ = pmc_ = 0;
    sleeping_ = reset_requested_ = failed_ = hold_ = in_rom_ = false;
    instructions_ = cycles_ = 0;
    if (translator_)
        translator_->look_at_flash();
}

void K0rCpu::state(State& s) {
    s.rest(sleeping_ && !failed_ && !reset_requested_ && !in_rom_, "the syscon is awake");
    s.value(pc_);
    s.value(sp_);
    std::uint8_t psw = psw_;
    s.value(psw);
    set_psw(psw);
    s.value(es_);
    s.value(cs_);
    s.value(pmc_);
    s.value(hold_);
    s.value(instructions_);
    s.value(cycles_);
    sleeping_ = true;
    if (translator_)
        translator_->look_at_flash();
}

void K0rCpu::set_psw(std::uint8_t value) {
    psw_ = value;
    const std::uint32_t bank = (value >> 3 & 1) | (value >> 4 & 2);
    bank_ = kRamSize - 8 - 8 * bank;
}

void K0rCpu::fail(const char* kind, const std::string& detail) {
    if (!failed_)
        diag_.stop(kind, pc_, detail);
    failed_ = true;
}

void K0rCpu::stop_clocks() {
    if (!clock_users_) {
        fail("unsupported instruction", "STOP: the clocks it stops are not modelled");
    } else if (const char* user = clock_users_()) {
        fail("unsupported instruction", std::string("STOP: it would stop ") + user);
    } else {
        sleeping_ = true;
    }
}

RunResult K0rCpu::run(std::uint64_t max_cycles) {
    if (translate_ && !translator_ && max_cycles >= kWorthIt && K0rTranslator::possible())
        translator_ = std::make_unique<K0rTranslator>(*this);
    bool interpret = !translator_ || max_cycles < kWorthIt;
    began_ = cycles_;
    reported_ = instructions_;
    accessed_ = false;
    StopReason reason = StopReason::Budget;
    for (bool first = true;; first = false) {
        if (failed_ || diag_.stopped()) {
            reason = StopReason::Fault;
            break;
        }
        if (reset_requested_) {
            reason = StopReason::Requested;
            break;
        }
        if (sleeping_) {
            // A request that is not masked ends HALT, whether or not it can be taken.
            if (!interrupts_ || !interrupts_->pending()) {
                reason = StopReason::Sleep;
                break;
            }
            sleeping_ = false;
        }
        if (!first && (cycles_ - began_ >= max_cycles || (accessed_ && clock_)))
            break;
        const std::uint64_t rest = in_rom_ && pc_ == rom_entry_ ? rom_clocks_ - rom_passed_ : 0;
        if (in_rom_ && pc_ == rom_entry_ && sp_ != rom_sp_) {
            fail("unsupported call", "one of the mask ROM while another is not over");
            continue;
        }
        const std::optional<K0rInterrupt> request = due();
        if (request && !hold_ && !(rest && rom_passed_ % rom_piece_)) {
            take(*request);
            continue;
        }
        if (rest) {
            std::uint64_t now = std::min(rest, rom_piece_ - rom_passed_ % rom_piece_);
            if (max_cycles)
                now = std::min(now, max_cycles - (cycles_ - began_));
            rom_passed_ += now;
            cycles_ += now;
            hold_ = false;
            continue;
        }
        if (!interpret && !request) {
            auto left = static_cast<std::int64_t>(std::min<std::uint64_t>(max_cycles - (cycles_ - began_), INT64_MAX));
            const K0rTranslator::Then then = translator_->run(*this, left);
            if (then == K0rTranslator::Then::Look)
                continue;
            interpret = then == K0rTranslator::Then::Rest;
        }
        step();
    }
    if (instructions_ != reported_)
        diag_.note_instructions(instructions_ - reported_);
    return {cycles_ - began_, reason};
}

std::optional<K0rInterrupt> K0rCpu::due() const {
    if (!interrupts_ || !(psw_ & 0x80))
        return std::nullopt;
    const std::optional<K0rInterrupt> request = interrupts_->highest();
    return request && request->level <= (psw_ >> 1 & 3u) ? request : std::nullopt;
}

void K0rCpu::take(const K0rInterrupt& request) {
    next_ = pc_;
    push_pc(psw_);
    if (failed_)
        return;
    interrupts_->accept(request.vector);
    // The bank stays; only more urgent ones can interrupt the handler.
    const unsigned isp = request.level ? request.level - 1 : 0;
    set_psw(static_cast<std::uint8_t>((psw_ & ~0x86) | isp << 1));
    pc_ = vector(request.vector);
    cycles_ += 9;
}

// What was done before it is told first, so that it does not matter how long the runs are.
void K0rCpu::before_access() {
    bus_.set_pc(pc_);
    diag_.set_pc(pc_);
    if (instructions_ != reported_)
        diag_.note_instructions(instructions_ - reported_);
    reported_ = instructions_;
    accessed_ = true;
    if (clock_)
        clock_(cycles_ - began_);
}

void K0rCpu::step() {
    if (rom_call_ && pc_ == rom_entry_) {
        run_rom_call();
        return;
    }
    hold_ = false;
    from_flash_ = false;
    extra_clocks_ = 0;
    next_ = pc_;
    const std::uint32_t at = pc_;  // a skip changes it
    const K0rInsn* insn = decode(prefix_);
    if (!insn)
        return;
    insn->exec(*this);
    if (diag_.stopped())  // by a device
        failed_ = true;
    if (failed_ || reset_requested_)
        return;
    unsigned clocks = insn->clocks;
    if (from_flash_) {
        if (!insn->flash_clocks) {
            fail("unsupported instruction", "it reads its data from flash, for which the manual gives no time");
            return;
        }
        clocks = insn->flash_clocks;
    }
    if (waits_ && k0r_waits(flash_, at))
        clocks++;
    pc_ = next_;
    cycles_ += clocks + prefix_ + extra_clocks_;
    ++instructions_;
}

void K0rCpu::run_rom_call() {
    diag_.set_pc(pc_);
    rom_call_();
    if (diag_.stopped())
        failed_ = true;
    if (in_rom_ && !failed_)
        return;
    if (translator_)
        translator_->look_at_flash();
    const std::uint32_t back = pop_pc();
    if (!failed_)
        pc_ = back;
}

const K0rInsn* K0rCpu::decode(bool& prefix) {
    op_ = fetch();
    prefix = !failed_ && op_ == 0x11;
    if (prefix)
        op_ = fetch();
    static constexpr const char* kMaps[] = {"the first map", "the second map", "the third map", "the fourth map"};
    const K0rMap map = k0r_map_after(op_);
    const char* const where = kMaps[static_cast<unsigned>(map)];
    if (map != K0rMap::First)
        op_ = fetch();
    if (failed_)
        return nullptr;
    const K0rInsn* insn = k0r_decode(map, op_);
    if (map == K0rMap::First && op_ == 0xFF && !prefix) {
        reset_requested_ = true;
        return nullptr;
    }
    if (!insn || !insn->exec) {
        fail("unknown instruction", std::string("there is no such opcode in ") + where);
        return nullptr;
    }
    if (prefix && !insn->es) {
        fail("unknown instruction", "ES: is in front of an instruction that has no use for it");
        return nullptr;
    }
    return insn;
}

void K0rCpu::skip(bool when) {
    hold_ = true;
    if (!when)
        return;
    const std::uint32_t at = next_;
    pc_ = at;  // for the report, if there is no such instruction
    bool prefix = false;
    if (const K0rInsn* insn = decode(prefix)) {
        next_ = at + insn->length + prefix;
        extra_clocks_ += 1 + prefix;
    } else if (reset_requested_) {  // FF, which nobody ran: what the chip does is not known
        reset_requested_ = false;
        fail("unknown instruction", "there is nothing that could be skipped");
    }
}

std::uint8_t K0rCpu::fetch() {
    if (next_ >= kFlashSize) {
        fail("execution outside the flash", "at " + hex5(next_));
        return 0;
    }
    return flash_[next_++];
}

std::uint8_t K0rCpu::read8(std::uint32_t addr) {
    if (failed_)
        return 0;
    if (is_ram(addr))
        return ram_[addr - kRamBase];
    if (is_flash(addr)) {
        from_flash_ = true;
        return flash_[addr < kFlashSize ? addr : (addr & 0xFFFF) | static_cast<std::uint32_t>(pmc_) << 16];
    }
    switch (addr) {
    case kSpl: return static_cast<std::uint8_t>(sp_);
    case kSph: return static_cast<std::uint8_t>(sp_ >> 8);
    case kPsw: return psw_;
    case kCs: return cs_;
    case kEs: return es_;
    case kPmc: return pmc_;
    default: return static_cast<std::uint8_t>(bus_read(addr, 1));
    }
}

std::uint16_t K0rCpu::read16(std::uint32_t addr) {
    if (failed_)
        return 0;
    if (addr & 1) {
        fail("unaligned access", "read of a word at " + hex5(addr));
        return 0;
    }
    if (is_ram(addr) || is_flash(addr))
        return static_cast<std::uint16_t>(read8(addr) | read8(addr + 1) << 8);
    if (addr == kSpl)
        return sp_;
    return static_cast<std::uint16_t>(bus_read(addr, 2));
}

void K0rCpu::write8(std::uint32_t addr, std::uint8_t value) {
    if (failed_)
        return;
    if (is_ram(addr)) {
        ram_[addr - kRamBase] = value;
        return;
    }
    if (is_flash(addr)) {
        fail("write to flash", "at " + hex5(addr));
        return;
    }
    switch (addr) {
    case kSpl: set_sp(static_cast<std::uint16_t>((sp_ & 0xFF00) | value)); return;
    case kSph: set_sp(static_cast<std::uint16_t>((sp_ & 0x00FF) | value << 8)); return;
    case kPsw:
        set_psw(value);
        hold_ = true;
        extra_clocks_ += 2;
        return;
    case kCs: set_cs(value); return;
    case kEs: set_es(value); return;
    case kPmc: pmc_ = value & 1; return;
    default: bus_write(addr, 1, value);
    }
}

void K0rCpu::write16(std::uint32_t addr, std::uint16_t value) {
    if (failed_)
        return;
    if (addr & 1) {
        fail("unaligned access", "write of a word at " + hex5(addr));
        return;
    }
    if (is_ram(addr) || is_flash(addr)) {
        write8(addr, static_cast<std::uint8_t>(value));
        write8(addr + 1, static_cast<std::uint8_t>(value >> 8));
        return;
    }
    if (addr == kSpl) {
        set_sp(value);
        return;
    }
    bus_write(addr, 2, value);
}

// The processor's own registers besides SP have no 16-bit form in the manual.
std::uint32_t K0rCpu::bus_read(std::uint32_t addr, unsigned size) {
    before_access();
    std::uint32_t value = 0;
    if ((size == 2 && addr > kSpl) || !bus_.read(addr, size, value)) {
        fail("unmapped access", "read of size " + std::to_string(size) + " at " + hex5(addr));
        return 0;
    }
    return value;
}

void K0rCpu::bus_write(std::uint32_t addr, unsigned size, std::uint32_t value) {
    before_access();
    if ((size == 2 && addr > kSpl) || !bus_.write(addr, size, value))
        fail("unmapped access", "write of size " + std::to_string(size) + " at " + hex5(addr));
}

std::uint32_t K0rCpu::data_address(std::uint32_t base, std::uint32_t offset) {
    const std::uint32_t sum = base + offset;
    if (prefix_ ? (static_cast<std::uint32_t>(es_) << 16) + sum > 0xFFFFF : sum > 0xFFFF) {
        fail("address out of range", "a data address behind " + hex5(prefix_ ? 0xFFFFF : 0xFFFF));
        return 0;
    }
    return (prefix_ ? static_cast<std::uint32_t>(es_) << 16 : 0xF0000) + sum;
}

bool K0rCpu::stack_in_ram(std::uint32_t low, unsigned size) {
    if (is_ram(0xF0000 + low) && is_ram(0xF0000 + low + size - 1))
        return true;
    fail("stack outside RAM", "SP is " + hex5(sp_));
    return false;
}

void K0rCpu::push16(std::uint16_t value) {
    const std::uint32_t low = (sp_ - 2) & 0xFFFF;
    if (failed_ || !stack_in_ram(low, 2))
        return;
    sp_ = static_cast<std::uint16_t>(low);
    write16(0xF0000 + low, value);
}

std::uint16_t K0rCpu::pop16() {
    if (failed_ || !stack_in_ram(sp_, 2))
        return 0;
    const std::uint16_t value = read16(0xF0000 + sp_);
    sp_ = static_cast<std::uint16_t>(sp_ + 2);
    return value;
}

void K0rCpu::push_pc(std::uint8_t top) {
    const std::uint32_t low = (sp_ - 4) & 0xFFFF;
    if (failed_ || !stack_in_ram(low, 4))
        return;
    sp_ = static_cast<std::uint16_t>(low);
    write16(0xF0000 + low, static_cast<std::uint16_t>(next_));
    write16(0xF0002 + low, static_cast<std::uint16_t>((next_ >> 16 & 0x0F) | top << 8));
}

std::uint32_t K0rCpu::pop_pc(std::uint8_t* top) {
    if (failed_ || !stack_in_ram(sp_, 4))
        return 0;
    const std::uint32_t low = read16(0xF0000 + sp_);
    const std::uint32_t high = read16(0xF0002 + sp_);
    sp_ = static_cast<std::uint16_t>(sp_ + 4);
    if (top)
        *top = static_cast<std::uint8_t>(high >> 8);
    return low | (high & 0x0F) << 16;
}

}  // namespace vitaemu
