// A memory-mapped device.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace vitaemu {

using Addr = std::uint32_t;

class Device {
public:
    virtual ~Device() = default;
    virtual const char* name() const = 0;
    // offset is relative to the device's mapping; size is 1, 2 or 4. Values are the
    // little-endian value of the bytes at that offset.
    virtual std::uint32_t read(Addr offset, unsigned size) = 0;
    virtual void write(Addr offset, unsigned size, std::uint32_t value) = 0;
    virtual void reset() {}
};

// Thrown by a device for an offset or access size it does not model. The bus turns it
// into a fault: a register nobody implemented must stop the run, not read as zero.
class UnmappedOffset : public std::runtime_error {
public:
    UnmappedOffset(const char* device, Addr offset)
        : std::runtime_error(std::string(device) + ": no register at offset " + std::to_string(offset)) {}
};

}  // namespace vitaemu
