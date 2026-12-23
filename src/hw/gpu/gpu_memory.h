// What the GPU sees through a page directory: 1,024 entries of 4 MiB, each a table of
// pages of one size, 4 KiB to 4 MiB. docs/hardware/gpu.md.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include "core/bus.h"

namespace vitaemu {

// Thrown by an access to an address that has no page, or whose page is not memory.
class GpuFault : public std::runtime_error {
public:
    explicit GpuFault(const std::string& what) : std::runtime_error(what) {}
};

class GpuMemory {
public:
    GpuMemory(Bus& bus, Addr directory) : bus_(bus), directory_(directory) {}

    Addr directory() const { return directory_; }
    std::optional<Addr> physical(std::uint32_t at) const;  // nothing: there is no page
    void read(std::uint32_t at, void* out, std::size_t size) const;
    void write(std::uint32_t at, const void* data, std::size_t size);
    std::uint32_t word(std::uint32_t at) const;
    void set_word(std::uint32_t at, std::uint32_t value);

private:
    Addr entry(Addr at) const;
    template <typename Piece>
    void pieces(std::uint32_t at, std::size_t size, const char* what, Piece&& piece) const;

    Bus& bus_;
    Addr directory_;
};

}  // namespace vitaemu
