// The device controller of USB port 2: Toshiba's UDC2 with a DMA bridge in front of it.
// The ARM drives it register by register; a host at the other end of the cable sees it as
// a UsbLink, one packet at a time. Endpoint 0 goes through a FIFO, endpoints 1 to 7
// through DMA (odd ones IN, even ones OUT). Commands and packets take no time here: the
// time on the wire is the host's. docs/hardware/usb.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "common/bytes.h"
#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class Udc : public Device, public UsbLink {
public:
    static constexpr Addr kSize = 0x1000;
    Udc(Bus& bus, Diagnostics& diag);

    std::function<void(bool level)> on_interrupt;      // the controller's line
    std::function<void(bool level)> on_dma_interrupt;  // the endpoint DMA's line
    std::function<void()> on_pull_up;                  // the driver has switched it on: the unit is ready for a host
    // The cable, which the unit's reset leaves as it is.
    void set_cable(bool in);

    const char* name() const override { return "usb device controller"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    bool pulled_up() const override { return cable_ && pull_up_; }
    void begin_bus_reset() override;
    void end_bus_reset() override;
    bool wants_frames() const override;
    void start_of_frame(unsigned frame) override;
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

private:
    static constexpr unsigned kEndpoints = 8;
    struct Endpoint {
        std::uint32_t packet_size = 0;
        std::uint32_t config = 0;  // what the driver writes of the status: direction, type, FIFO side
        std::uint32_t state = 0;   // 0 ready, 3 stalled, 7 invalid
        bool disabled = false, toggle = false;
    };
    struct Dma {
        std::uint32_t packet_size = 0, control = 0, pending = 0, config = 0, descriptor = 0, received = 0;
        std::uint32_t at = 0, offset = 0;  // the descriptor under way, and how far into its buffer
    };
    // Endpoint 0's transfer: what of it the host still has to do.
    enum class Stage { Idle, DataIn, DataOut, StatusIn, StatusOut };

    static std::uint32_t status_of(const Endpoint& e);
    std::uint32_t fifo_read();
    void fifo_write(unsigned bytes, std::uint32_t value);
    void command(std::uint32_t value);
    void dma_control(unsigned n, std::uint32_t value);
    Answer status_stage();
    Answer move(unsigned n, bool to_host, Bytes* in, ByteSpan out);
    void clear_fifo();
    void bus_state_gone();
    void event(std::uint32_t bit);
    void stop(const std::string& why);
    void lines();
    void changed();

    Bus& bus_;
    Diagnostics& diag_;
    bool cable_ = false, pull_up_ = false, bus_ready_ = false;
    std::uint32_t address_ = 0;  // address and state bits of 0x200
    std::uint32_t speed_ = 0, frame_ = 0, test_mode_ = 0;
    std::uint32_t status_ = 0, mask_ = 0, endpoint_status_ = 0, endpoint_mask_ = 0;  // 0x220 to 0x228
    std::uint32_t events_ = 0, events_mask_ = 0, power_ = 0;                         // bus events of 0x024
    std::uint32_t dma_enable_ = 0, dma_on_ = 0;                                      // 0x010, 0x014
    std::array<std::uint16_t, 4> setup_{};
    Stage stage_ = Stage::Idle;
    bool setup_done_ = false, in_ready_ = false;
    std::size_t data_left_ = 0;  // of a data stage towards the device
    Bytes to_host_, from_host_;  // endpoint 0's FIFO
    std::array<Endpoint, kEndpoints> endpoint_;
    std::array<Dma, kEndpoints> dma_;
    bool line_ = false, dma_line_ = false;
};

}  // namespace vitaemu
