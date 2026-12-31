// Gives the console to a USB/IP client on this PC: Linux' vhci-hcd, or usbip-win2 on Windows. That is a virtual host
// controller, so the PC has the console among its USB devices, for any program to find. The client's requests go to the
// console here, a packet at a time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "host/net/net_socket.h"
#include "host/usb/usb_control.h"
#include "host/usb/usb_driver.h"
#include "host/usb/usbip.h"

namespace vitaemu {

// Everything here happens on the machine's thread. Two runs with a client are not alike.
class UsbipServer : public UsbDriver {
public:
    // `listener` listens already, and may stay for the next console.
    UsbipServer(Scheduler& scheduler, UsbLog log, std::shared_ptr<NetListener> listener);
    ~UsbipServer() override;
    UsbipServer(const UsbipServer&) = delete;
    UsbipServer& operator=(const UsbipServer&) = delete;
    UsbipServer(UsbipServer&&) = delete;
    UsbipServer& operator=(UsbipServer&&) = delete;

    void attached(UsbLink& link, const UsbDescriptors& device, Port port) override;
    void detached() override;
    Step step() override;
    std::size_t moved() const override { return moved_; }

private:
    struct Request {
        usbip::Submit what;
        Bytes data;            // for the device, or from it
        std::size_t sent = 0;  // of the first
    };
    // The requests of an endpoint, one after the other.
    struct Pipe {
        unsigned endpoint = 0;
        bool in = false;
        unsigned packet_size = 0;
        bool begun = false;  // a control transfer: control_ is at it
        std::deque<Request> requests;
    };

    void arm();
    void look();
    bool answer(NetChannel& visitor);  // false: it stays, for the rest of its request
    void import(NetChannel& visitor);
    void serve();
    void drop_client();
    void take_requests(Bytes& in);
    void submit(const usbip::Submit& what, ByteSpan data);
    void unlink(const usbip::Unlink& what);
    void let_go(const std::string& why);
    bool move(Pipe& pipe);
    bool move_control(Pipe& pipe);
    bool move_in(Pipe& pipe);
    bool move_out(Pipe& pipe);
    void received(Pipe& pipe, usbip::Status status);
    void finish(Pipe& pipe, usbip::Status status, std::size_t length, ByteSpan data = {});

    Scheduler& scheduler_;
    UsbLog log_;
    std::shared_ptr<NetListener> listener_;
    std::uint64_t timer_ = 0;
    std::vector<NetChannel> visitors_;  // that have not said what they want
    NetChannel client_;                 // that has the device, while taken_
    bool taken_ = false;

    UsbLink* link_ = nullptr;
    Port port_;
    usbip::Device device_;
    std::vector<Pipe> pipes_;
    std::size_t last_ = 0;  // the pipe that moved last
    UsbControl control_;
    std::size_t moved_ = 0;
    Bytes packet_;
};

}  // namespace vitaemu
