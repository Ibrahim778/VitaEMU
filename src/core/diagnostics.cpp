#include "core/diagnostics.h"

#include <cstdio>

namespace vitaemu {
namespace {

constexpr std::size_t kRecent = 16;

std::string hex8(std::uint32_t v) {
    char buf[12];
    std::snprintf(buf, sizeof buf, "%08x", v);
    return buf;
}

}  // namespace

void Diagnostics::enable(Channel channel, bool on) { enabled_[static_cast<int>(channel)] = on; }

void Diagnostics::set_sink(std::function<void(const std::string&)> sink) { sink_ = std::move(sink); }

void Diagnostics::mask_range(Addr base, Addr size) { masks_.emplace_back(base, size); }

bool Diagnostics::masked(Addr addr, unsigned size) const {
    const std::uint64_t first = addr, end = first + (size ? size : 1);
    for (const auto& [base, length] : masks_)
        if (first < std::uint64_t{base} + length && end > base)
            return true;
    return false;
}

std::string Diagnostics::format(const MmioRecord& r) {
    char head[64];
    if (r.control_bus)
        std::snprintf(head, sizeof head, "%08x %c%u control bus %04x ", r.pc, r.write ? 'W' : 'R', r.size * 8, r.addr);
    else
        std::snprintf(head, sizeof head, "%08x %c%u %08x ", r.pc, r.write ? 'W' : 'R', r.size * 8, r.addr);
    if (r.masked)
        return std::string(head) + "<masked>";
    char value[12];
    std::snprintf(value, sizeof value, "%0*x", static_cast<int>(r.size * 2), r.value);
    return std::string(head) + value;
}

void Diagnostics::restart_window() {
    window_instructions_ = 0;
    window_addresses_ = 0;
    since_read_ = 0;
}

void Diagnostics::on_access(std::uint32_t pc, Addr addr, unsigned size, bool write, std::uint32_t value) {
    MmioRecord r;
    r.pc = pc;
    r.addr = addr;
    r.size = size;
    r.write = write;
    r.masked = masked(addr, size);
    r.value = r.masked ? 0 : value;
    record(r);
}

void Diagnostics::on_control_bus(std::uint32_t pc, std::uint32_t reg, bool write, std::uint32_t value, bool pending) {
    MmioRecord r;
    r.pc = pc;
    r.addr = reg;
    r.size = 4;
    r.write = write;
    r.value = value;
    r.control_bus = true;
    // A timer delay between two polls of a device is part of the wait on that device:
    // while one is being polled, the timer's registers neither count as progress nor
    // as something else being read. They do not keep the wait alive either: when the
    // device itself is no longer read, the window restarts (note_instructions), so one
    // look at a device followed by a long delay is not a stuck wait.
    const bool timer = reg >= 0x400 && reg <= 0x405;
    if (timer && window_has_device()) {
        note(r);
        return;
    }
    record(r);
    if (pending)
        restart_window();
}

bool Diagnostics::window_has_device() const {
    for (unsigned i = 0; i < window_addresses_ && i < 2; i++)
        if (!(window_key_[i] >> 32))
            return true;
    return false;
}

void Diagnostics::note(const MmioRecord& r) {
    if (recent_.size() == kRecent)
        recent_.pop_front();
    recent_.push_back(r);
    if (sink_ && enabled_[static_cast<int>(Channel::Mmio)])
        sink_(format(r));
}

void Diagnostics::record(const MmioRecord& r) {
    note(r);

    // Stuck-wait bookkeeping: a write, or a third address, is progress.
    if (r.write) {
        restart_window();
        return;
    }
    const std::uint64_t key = r.addr | (r.control_bus ? std::uint64_t{1} << 32 : 0);
    since_read_ = 0;
    for (unsigned i = 0; i < window_addresses_ && i < 2; i++)
        if (window_key_[i] == key) {
            // A device register that reads differently each time is being used, not
            // waited on. (The timer's own status is expected to change.)
            if (!r.control_bus && window_value_[i] != r.value) {
                restart_window();
                window_pc_ = r.pc;
                window_key_[0] = key;
                window_value_[0] = r.value;
                window_addresses_ = 1;
            }
            return;
        }
    if (window_addresses_ >= 2) {
        restart_window();
        return;
    }
    if (window_addresses_ == 0)
        window_pc_ = r.pc;
    window_value_[window_addresses_] = r.value;
    window_key_[window_addresses_++] = key;
}

void Diagnostics::note_instructions(std::uint64_t count) {
    if (window_addresses_ == 0) {
        window_instructions_ = 0;  // nothing is being polled: a computation, not a wait
        return;
    }
    since_read_ += count;
    if (since_read_ > stuck_window_ / 4) {
        restart_window();  // the reads stopped: it is computing, not waiting
        return;
    }
    window_instructions_ += count;
    if (window_instructions_ < stuck_window_ || stopped_)
        return;
    const auto name = [](std::uint64_t key) {
        char buf[40];
        if (key >> 32)
            std::snprintf(buf, sizeof buf, "control bus register %04x", static_cast<unsigned>(key & 0xFFFF));
        else
            std::snprintf(buf, sizeof buf, "%08x", static_cast<unsigned>(key));
        return std::string(buf);
    };
    std::string detail = "the program has only been reading " + name(window_key_[0]);
    if (window_addresses_ == 2)
        detail += " and " + name(window_key_[1]);
    detail += " for " + std::to_string(window_instructions_) + " instructions; whatever it is waiting for never happens";
    stop("stuck wait", window_pc_, detail);
}

void Diagnostics::event(Channel channel, const std::string& text) {
    if (sink_ && enabled_[static_cast<int>(channel)])
        sink_(text);
}

void Diagnostics::payload(Channel channel, const std::string& what, std::size_t length) {
    event(channel, what + ": " + std::to_string(length) + " bytes");
}

void Diagnostics::stop(std::string kind, std::uint32_t pc, std::string detail) {
    if (stopped_)
        return;
    stopped_ = true;
    report_.kind = std::move(kind);
    report_.pc = pc;
    report_.detail = std::move(detail);
    report_.recent.assign(recent_.begin(), recent_.end());
}

}  // namespace vitaemu
