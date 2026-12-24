#include "cpu/cortexm/cortex_m3.h"

#include <stdexcept>

namespace vitaemu {

struct CortexM3::State {};

namespace {
[[noreturn]] void missing() { throw std::logic_error("CortexM3: not built yet"); }
}  // namespace

CortexM3::CortexM3(Memory, Memory, Bus&, Diagnostics&) : s_(std::make_unique<State>()) {}
CortexM3::~CortexM3() = default;
void CortexM3::start(std::uint32_t) { missing(); }
RunResult CortexM3::run(std::uint64_t) { missing(); }
void CortexM3::set_irq(unsigned, bool) {}
void CortexM3::reset() {}
std::uint32_t CortexM3::pc() const { return 0; }
std::uint32_t CortexM3::reg(unsigned) const { return 0; }
void CortexM3::set_reg(unsigned, std::uint32_t) {}
void CortexM3::end_run() {}
void CortexM3::flash_changed(std::uint32_t, std::uint32_t) {}
bool CortexM3::sleeping() const { return false; }
bool CortexM3::deep_sleep() const { return false; }
void CortexM3::wake_event() {}
bool CortexM3::reset_requested() const { return false; }
void CortexM3::pass(std::uint64_t) {}
std::uint64_t CortexM3::cycles_to_systick() const { return UINT64_MAX; }
std::uint64_t CortexM3::instructions() const { return 0; }

}  // namespace vitaemu
