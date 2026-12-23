// The performance monitor, as far as a development kit's ScePamgr starts it and its
// timebase is read: docs/hardware/interconnect.md.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <utility>

#include "core/device.h"
#include "core/scheduler.h"

namespace vitaemu {

class PerfMonitor : public Device {  // 0xE50D0000, size 0x2000
public:
    explicit PerfMonitor(std::function<Picoseconds()> now) : now_(std::move(now)) {}
    const char* name() const override { return "performance monitor"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint64_t timebase() const;

    std::function<Picoseconds()> now_;
    std::map<Addr, std::uint32_t> settings_;
    std::uint64_t counted_ = 0;  // up to the last time it was switched off
    Picoseconds since_ = 0;      // when it was last switched on
};

}  // namespace vitaemu
