#include "hw/usb/lan9500.h"

#include <stdexcept>

namespace vitaemu {

struct Lan9500::State {};

Lan9500::Lan9500(const Mac&, Diagnostics&) : s_(std::make_unique<State>()) {}
Lan9500::~Lan9500() = default;
void Lan9500::set_powered(bool) { throw std::logic_error("Lan9500: not built yet"); }
void Lan9500::set_cable(bool) { throw std::logic_error("Lan9500: not built yet"); }
void Lan9500::receive(ByteSpan) {}
bool Lan9500::pulled_up() const { return false; }
void Lan9500::begin_bus_reset() {}
void Lan9500::end_bus_reset() {}
UsbLink::Answer Lan9500::setup(std::span<const std::uint8_t, 8>) { return Answer::Stall; }
UsbLink::Answer Lan9500::in(unsigned, Bytes&) { return Answer::Stall; }
UsbLink::Answer Lan9500::out(unsigned, ByteSpan) { return Answer::Stall; }

}  // namespace vitaemu
