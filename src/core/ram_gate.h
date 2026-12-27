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

// The same byte, for the thread that closes pages to read or write at once: by the other name if its page is open and
// only shares the host's with a closed one.
std::uint8_t* readable(std::uint8_t* p);

// Of pages of kPage, each by its first byte in Ram::bytes(). A page that was closed twice has
// to be opened twice. The thread that closes a page must not touch it from outside before
// another one is to open it.
void close(std::span<std::uint8_t* const> pages);
void open(std::span<std::uint8_t* const> pages);
std::vector<bool> closed(std::span<std::uint8_t* const> pages);  // each of them; one without a gate never is

}  // namespace vitaemu::ram_gate
