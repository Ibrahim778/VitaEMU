// A USB device of the PC's at one of the console's ports: a USB/IP server on this PC gives it, which is usbipd on Linux
// and usbipd-win on Windows. The console's host controller moves packets and the protocol whole transfers, so an
// endpoint says Nak until the server has answered. Isochronous packets are asked for and gathered ahead of their
// frames.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "host/net/net_socket.h"
#include "host/usb/usb_control.h"
#include "host/usb/usb_driver.h"
#include "host/usb/usbip.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

// Everything here happens on the machine's thread. Two runs with such a device are not alike.
class UsbipDevice : public UsbLink {
public:
    struct Source {
        std::string bus_id;  // the server's name for it
        std::uint16_t port = usbip::kPort;
        bool behind_hub = false;                // a USB 1.1 one, which knows no high speed
        std::chrono::milliseconds retry{2000};  // of the PC's time: how long to wait before asking again
    };

    UsbipDevice(Scheduler& scheduler, UsbLog log, Source source);
    ~UsbipDevice() override;
    UsbipDevice(const UsbipDevice&) = delete;
    UsbipDevice& operator=(const UsbipDevice&) = delete;
    UsbipDevice(UsbipDevice&&) = delete;
    UsbipDevice& operator=(UsbipDevice&&) = delete;

    bool pulled_up() const override { return stage_ == Stage::There; }
    Speed speed() const override;
    // The protocol does not carry a reset. What was under way is taken back, and the console sets the device up anew.
    void begin_bus_reset() override;
    void end_bus_reset() override {}
    bool wants_frames() const override { return false; }
    void start_of_frame(unsigned /*number*/) override {}
    void expect(const Transfer& transfer) override { next_ = transfer; }
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

private:
    using Clock = std::chrono::steady_clock;
    enum class Stage {
        Away,        // to be asked for once more at deadline_
        Connecting,  // to the server
        Asked,       // for the device
        There,
    };
    // One endpoint in one direction, and its transfer.
    struct Pipe {
        enum class State { Idle, Asked, Answered } state = State::Idle;
        std::uint32_t sequence = 0;
        usbip::Status status = usbip::Status::Ok;
        Bytes data;              // gathered from the console, or come for it
        std::size_t wanted = 0;  // that the console has room for
        std::size_t given = 0;   // of the data, to the console
    };
    // A request that the server has yet to answer.
    struct Request {
        bool in = false;            // data follows its reply
        std::uint32_t length = 0;   // the most that it may be
        std::uint32_t which = 0;    // of an UNLINK: the request that it takes back
        std::uint32_t packets = 0;  // of an isochronous one
    };
    // An isochronous endpoint in one direction.
    struct Stream {
        std::deque<Bytes> packets;          // come for the console, or gathered from it
        std::set<std::uint32_t> under_way;  // its requests
    };

    void arm();
    void look();
    void connect();
    void read_import();
    bool read_reply();  // false: it has not come whole
    void answered(const usbip::Reply& reply, ByteSpan data);
    bool packets_came(std::uint32_t sequence, ByteSpan data, ByteSpan packets);  // false: of no stream
    void leave(const std::string& why);
    void submit(Pipe& pipe, unsigned endpoint, bool in, std::size_t length, const UsbControl::Setup& setup = {});
    Bytes next_from(Stream& stream, unsigned endpoint);
    void gather(Stream& stream, unsigned endpoint, ByteSpan packet);
    void submit(Stream& stream, unsigned endpoint, bool in, std::vector<std::uint32_t> lengths, ByteSpan data);
    void ask(const usbip::Submit& what, ByteSpan data);
    void take_back(std::uint32_t sequence);
    void take_back(Pipe& pipe);
    void take_back_endpoint(std::uint8_t address);
    void take_all_back();
    void set_up_anew(const UsbControl::Setup& setup);
    void see_configuration(ByteSpan data);
    Answer give(Pipe& pipe, Bytes& packet) const;
    static Answer outcome(Pipe& pipe);

    Scheduler& scheduler_;
    UsbLog log_;
    Source source_;
    std::uint64_t timer_ = 0;
    Stage stage_ = Stage::Away;
    Clock::time_point deadline_;
    std::string told_;  // the last reason why it is away, which is not told again
    NetChannel channel_;
    usbip::Device device_;
    std::uint32_t sequence_ = 0;
    std::map<std::uint32_t, Request> requests_;

    Transfer next_;
    UsbControl::Setup setup_{};
    Pipe control_;
    std::array<Pipe, 16> in_, out_;           // by endpoint; the first of each is unused
    std::map<std::uint8_t, Stream> streams_;  // by the endpoint's address, which has 0x80 for IN
    std::multimap<std::uint8_t, std::uint8_t>
        endpoints_;  // the addresses of each interface, as far as the console asked
};

}  // namespace vitaemu
