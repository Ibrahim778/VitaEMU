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

// Who of the GPU asks for memory, as the register that tells of a fault has it: a unit by its bit, and what it
// asks for by a number of its own. shared: the unit is not one of a core's, but the one that all have.
struct GpuAsker {
    std::uint8_t unit, what = 0;
    bool shared = false;
};
inline constexpr GpuAsker kAsksTextures{1};
inline constexpr GpuAsker kAsksCommands{.unit = 3, .what = 0, .shared = true};
inline constexpr GpuAsker kAsksIndices{3, 1};
inline constexpr GpuAsker kAsksCopies{.unit = 4, .what = 0, .shared = true};
inline constexpr GpuAsker kAsksColours{5};
inline constexpr GpuAsker kAsksDepths{9};     // and for the counts of what is visible
inline constexpr GpuAsker kAsksData{10};      // a shader
inline constexpr GpuAsker kAsksLoads{10, 2};  // the PDS, of vertices and uniforms
inline constexpr GpuAsker kAsksPalettes{10, 14};
inline constexpr GpuAsker kAsksCode{12};
inline constexpr GpuAsker kAsksPrograms{13, 1};  // of the PDS, and what is stored with them
inline constexpr GpuAsker kAsksConstants{13, 2};

// Thrown by an access to an address that has no page, or whose page is not memory.
class GpuFault : public std::runtime_error {
public:
    // in_directory: already the directory has nothing there
    GpuFault(const std::string& what, Addr directory, std::uint32_t at, bool in_directory = false)
        : std::runtime_error(what), directory_(directory), at_(at), in_directory_(in_directory) {}

    Addr directory() const { return directory_; }
    std::uint32_t at() const { return at_; }
    bool in_directory() const { return in_directory_; }
    const GpuAsker& asker() const { return asker_ ? *asker_ : kAsksData; }
    void asked_by(const GpuAsker& asker) {  // the first who says so is the closest
        if (!asker_)
            asker_ = asker;
    }

private:
    Addr directory_;
    std::uint32_t at_;
    bool in_directory_;
    std::optional<GpuAsker> asker_;
};

// Does the work of one that asks for memory, so that a fault tells who it was.
template <typename Work>
decltype(auto) asking(const GpuAsker& asker, const Work& work) {
    try {
        return work();
    } catch (GpuFault& fault) {
        fault.asked_by(asker);
        throw;
    }
}

class GpuMemory {
public:
    GpuMemory(Bus& bus, Addr directory) : bus_(bus), directory_(directory) {}

    Addr directory() const { return directory_; }
    std::optional<Addr> physical(std::uint32_t at) const;      // nothing: there is no page
    GpuFault fault(const char* what, std::uint32_t at) const;  // for an address that is no memory
    void read(std::uint32_t at, void* out, std::size_t size) const;
    void write(std::uint32_t at, const void* data, std::size_t size);
    std::uint32_t word(std::uint32_t at) const;
    void set_word(std::uint32_t at, std::uint32_t value);

private:
    Addr entry(Addr at, std::uint32_t of) const;  // of a table, for an address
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
    bool in_main(std::uint32_t at) const;  // in the console's main memory, and not the GPU's own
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
