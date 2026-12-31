// One control transfer as a host does it, a packet at a time.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/bytes.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class UsbControl {
public:
    enum class Step { Wait, Moved, Done, Failed };  // Wait: the device said Nak
    using Setup = std::array<std::uint8_t, 8>;

    static Setup setup(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t index,
                       std::uint16_t length);
    // `out` is what goes to the device after the SETUP, as many bytes as that says. `packet_size` is endpoint 0's.
    void start(const Setup& setup, Bytes out, unsigned packet_size = 64);
    void start(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t index, std::uint16_t length,
               unsigned packet_size = 64) {
        start(setup(type, request, value, index, length), {}, packet_size);
    }
    Step step(UsbLink& device);
    const Bytes& data() const { return data_; }   // what the device sent
    std::size_t moved() const { return moved_; }  // the bytes of the last packet

private:
    enum class Stage { Setup, DataIn, DataOut, StatusIn, StatusOut };

    Setup setup_{};
    Stage stage_ = Stage::Setup;
    unsigned length_ = 0, packet_size_ = 64;
    std::size_t moved_ = 0, sent_ = 0;
    Bytes data_, out_, packet_;
};

}  // namespace vitaemu
