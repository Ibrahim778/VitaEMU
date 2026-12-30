#include "hw/gpu/gpu_parts.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace vitaemu {

void GpuParts::reset() {
    for (Part& part : parts_) {
        if (part.event)
            scheduler_.cancel(part.event);
        part = {};
    }
}

void GpuParts::set_clock(std::uint64_t hz) {
    count();
    clock_ = 1'000'000'000'000 / hz;
    plan();
}

void GpuParts::hold(GpuPart which, bool on) {
    Part& part = parts_[static_cast<unsigned>(which)];
    if (part.held == on)
        return;
    count();
    part.held = on;
    plan();
}

void GpuParts::stop(GpuPart which) {
    count();
    parts_[static_cast<unsigned>(which)].stopped = true;
    plan();
}

void GpuParts::begin(GpuPart which, const GpuWork& work, std::function<void()> end) {
    Part& part = parts_[static_cast<unsigned>(which)];
    if (part.end)
        throw std::logic_error("a part of the GPU has something to do already");
    count();
    part.work = work;
    part.left = work.clocks;
    part.since = now_();
    part.end = std::move(end);
    plan();
}

void GpuParts::count() {
    const Picoseconds now = now_();
    for (unsigned n = 0; n < parts_.size(); n++) {
        Part& part = parts_[n];
        if (!part.end)
            continue;
        if (!part.clock) {
            part.since = now;
            continue;
        }
        const std::uint64_t clocks = now > part.since ? std::min((now - part.since) / part.clock, part.left) : 0;
        part.left -= clocks;
        part.since += clocks * part.clock;
        worked_[n] += clocks * part.clock;
    }
}

double GpuParts::slowed(GpuPart part) const {
    if (part == GpuPart::Pixels || !goes_on(GpuPart::Pixels))
        return 1;
    const GpuWork& picture = parts_[static_cast<unsigned>(GpuPart::Pixels)].work;
    return 1 + (part == GpuPart::Transfers ? picture.memory
                                           : parts_[static_cast<unsigned>(part)].work.tasks * picture.holds);
}

void GpuParts::plan() {
    for (unsigned n = 0; n < parts_.size(); n++) {
        Part& part = parts_[n];
        if (part.event)
            scheduler_.cancel(std::exchange(part.event, 0));
        if (!part.end)
            continue;
        if (part.held || part.stopped) {
            part.clock = 0;
            continue;
        }
        part.clock = static_cast<Picoseconds>(static_cast<double>(clock_) * slowed(static_cast<GpuPart>(n)));
        const Picoseconds due = part.since + part.left * part.clock;
        part.event = scheduler_.schedule(due > scheduler_.now() ? due - scheduler_.now() : 0, [this, n] { look(n); });
    }
}

void GpuParts::look(unsigned n) {
    Part& part = parts_[n];
    part.event = 0;
    count();
    const std::function<void()> end = part.left ? nullptr : std::exchange(part.end, nullptr);
    plan();
    if (end)
        end();
}

}  // namespace vitaemu
