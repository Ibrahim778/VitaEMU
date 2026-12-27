#include "hw/syscon/k0r_multiplier.h"

#include "hw/syscon/k0r_timers.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kMdal = 0xFFFF0, kMdah = 0xFFFF2, kMdbh = 0xFFFF4, kMdbl = 0xFFFF6;
constexpr std::uint32_t kMdcl = 0xF00E0, kMdch = 0xF00E2, kMduc = 0xF00E8;
constexpr std::uint16_t kDivision = 0x80, kStart = 0x01;
constexpr std::uint16_t kEndOfDivision = 0x5E;
constexpr std::uint64_t kDivisionTime = 16;  // clocks

}  // namespace

K0rMultiplier::K0rMultiplier(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler)
    : registers_(registers), interrupts_(interrupts), scheduler_(scheduler) {
    const auto factor = [this](std::uint16_t, std::uint16_t) { multiply(); };
    registers_.add(kMdal, {.name = "MDAL", .size = 2, .write = factor});
    registers_.add(kMdah, {.name = "MDAH", .size = 2, .write = factor});
    registers_.add(kMdbh, {.name = "MDBH", .size = 2});
    registers_.add(kMdbl, {.name = "MDBL", .size = 2});
    registers_.add(kMdcl, {.name = "MDCL", .size = 2});
    registers_.add(kMdch, {.name = "MDCH", .size = 2});
    registers_.add(kMduc, {.name = "MDUC", .write = [this](std::uint16_t value, std::uint16_t) {
                               if (busy_) {
                                   registers_.unsupported(kMduc, "written during a division");
                               } else if (value & ~(kDivision | kStart)) {
                                   registers_.unsupported(kMduc, "only a multiplication and a division are modelled");
                               } else if (value == (kDivision | kStart)) {
                                   divide();
                               }
                           }});
}

// In that mode a write of either factor is enough; the product is where the divisor is.
void K0rMultiplier::multiply() {
    if (registers_.value(kMduc) & kDivision)
        return;
    const std::uint32_t product = std::uint32_t{registers_.value(kMdal)} * registers_.value(kMdah);
    registers_.set(kMdbh, static_cast<std::uint16_t>(product >> 16));
    registers_.set(kMdbl, static_cast<std::uint16_t>(product));
}

void K0rMultiplier::state(State& s) const { s.rest(!busy_, "the syscon divides"); }

void K0rMultiplier::divide() {
    if (!timed_) {
        divided();
        return;
    }
    busy_ = true;  // MDUC says so too
    scheduler_.schedule(kDivisionTime * kK0rClock, [this] {
        busy_ = false;
        divided();
    });
}

void K0rMultiplier::divided() {
    const std::uint32_t dividend = std::uint32_t{registers_.value(kMdah)} << 16 | registers_.value(kMdal);
    const std::uint32_t divisor = std::uint32_t{registers_.value(kMdbh)} << 16 | registers_.value(kMdbl);
    registers_.set(kMduc, kDivision);
    if (!divisor) {
        registers_.unsupported(kMduc, "a division by 0, whose result nobody has seen");
        return;
    }
    const std::uint32_t quotient = dividend / divisor;
    const std::uint32_t rest = dividend % divisor;
    registers_.set(kMdah, static_cast<std::uint16_t>(quotient >> 16));
    registers_.set(kMdal, static_cast<std::uint16_t>(quotient));
    registers_.set(kMdch, static_cast<std::uint16_t>(rest >> 16));
    registers_.set(kMdcl, static_cast<std::uint16_t>(rest));
    interrupts_.request(kEndOfDivision);
}

}  // namespace vitaemu
