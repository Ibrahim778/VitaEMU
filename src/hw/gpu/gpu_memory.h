// What the GPU sees through a page directory: 1,024 entries of 4 MiB, each a table of
// pages of one size, 4 KiB to 4 MiB. docs/hardware/gpu.md.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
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
    void pieces(std::uint32_t at, std::size_t size, const char* what, const Piece& piece) const;

    Bus& bus_;
    Addr directory_;
};

// The same memory for a renderer: it keeps where every page is, so it is only good for as
// long as the page tables stay as they are.
class GpuView {
public:
    GpuView(Bus& bus, Addr directory) : bus_(bus), memory_(bus, directory) {}

    static constexpr std::uint32_t kPage = 0x1000;
    Addr directory() const { return memory_.directory(); }
    std::uint8_t* page(std::uint32_t at);  // the page of 4 KiB which at is in, from its start
    void read(std::uint32_t at, void* out, std::size_t size);
    void write(std::uint32_t at, std::uint32_t value, unsigned size);  // 1, 2 or 4 bytes, all in one page
    std::uint32_t word(std::uint32_t at);
    template <std::size_t N>
    std::array<std::uint32_t, N> words(std::uint32_t at) {
        std::array<std::uint32_t, N> out{};
        read(at, out.data(), sizeof out);
        return out;
    }

private:
    Bus& bus_;
    GpuMemory memory_;
    std::array<std::unique_ptr<std::array<std::uint8_t*, 1024>>, 1024> pages_;
};

}  // namespace vitaemu
