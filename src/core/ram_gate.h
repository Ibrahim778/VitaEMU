// Pages of RAM that are closed while another thread of the host works on them. Whoever
// touches one through Ram::bytes(), the emulated processors included, waits until it is open
// again and then goes on: what a run does stays the same however long the other thread takes.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/bus.h"

namespace vitaemu::ram_gate {

inline constexpr std::size_t kPage = 0x1000;

// What the host can close at once, kPage or a multiple of it (16 KiB on a Mac with Apple silicon). Whoever touches a
// page that is open but shares the host's with one that is closed waits as well.
std::size_t host_page();

// The same byte as the other thread has to name it, which no gate closes. nullptr: not of a
// Ram::Gated, or this host has no gates.
std::uint8_t* inside(std::uint8_t* p);

// The same byte, for the thread that closes pages, to read at once so many from there on, all of one page: by the other
// name if the host has them closed but nobody changes them before that is over.
std::uint8_t* readable(std::uint8_t* p, std::size_t size);
// The same, but nullptr if whoever reads them has to wait
std::uint8_t* steady(std::uint8_t* p, std::size_t size);

// The turn of somebody who copies from Ram::bytes() later, on another thread, among those who work on closed pages:
// what was to change these bytes before the turn was taken comes first, and what is to change them after it waits until
// the turn is gone. So the copy is what was there for the emulated processors at the moment when the turn was taken.
class Turn {
public:
    Turn() = default;
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    Turn(Turn&&) = delete;
    Turn& operator=(Turn&&) = delete;
    virtual ~Turn() = default;
    // The thread that closes pages must not wait here for a turn of its own that is older.
    virtual void copy(void* to, const std::uint8_t* from, std::size_t size) = 0;
};

// Of pages of kPage, each by its first byte in Ram::bytes(). A page that was closed twice has
// to be opened twice. The thread that closes a page must not touch it from outside before
// another one is to open it.
enum class Changes {
    All,
    None
};  // what may become of such a page meanwhile; None: it is closed so that it stays as it is
void close(std::span<std::uint8_t* const> pages, Changes changes = Changes::All);
void open(std::span<std::uint8_t* const> pages, Changes changes = Changes::All);
struct Part {  // the only bytes of a closed page that may change
    std::uint8_t* page;
    std::uint32_t from, to;
    bool operator==(const Part&) const = default;
};
void close(std::span<const Part> parts);
void open(std::span<const Part> parts);
std::vector<bool> closed(std::span<std::uint8_t* const> pages);  // each of them; one without a gate never is

}  // namespace vitaemu::ram_gate
