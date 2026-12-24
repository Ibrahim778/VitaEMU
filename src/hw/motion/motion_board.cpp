#include "hw/motion/motion_board.h"

#include <stdexcept>

namespace vitaemu {

struct MotionBoard::Chip {
    Bytes flash;
    Scheduler scheduler;
};

namespace {
[[noreturn]] void missing() { throw std::logic_error("MotionBoard: not built yet"); }
}  // namespace

MotionBoard::MotionBoard(Bytes flash, Diagnostics&) : chip_(std::make_unique<Chip>()) { chip_->flash = std::move(flash); }
MotionBoard::~MotionBoard() = default;
bool MotionBoard::run_until(Picoseconds) { missing(); }
Picoseconds MotionBoard::now() const { return chip_->scheduler.now(); }
bool MotionBoard::idle() const { return true; }
void MotionBoard::set_power(bool) {}
void MotionBoard::set_reset(bool) {}
void MotionBoard::set_program_select(bool) {}
bool MotionBoard::host_line() const { return true; }
void MotionBoard::on_host_line(std::function<void(bool)>) {}
SpiDevice& MotionBoard::host() { missing(); }
void MotionBoard::set_motion(const Controls::Motion&) {}
ByteSpan MotionBoard::flash() const { return chip_->flash; }
bool MotionBoard::flash_written() const { return false; }
std::uint64_t MotionBoard::instructions() const { return 0; }
Bus& MotionBoard::bus() { missing(); }
CortexM3& MotionBoard::cpu() { missing(); }
Scheduler& MotionBoard::scheduler() { return chip_->scheduler; }

}  // namespace vitaemu
