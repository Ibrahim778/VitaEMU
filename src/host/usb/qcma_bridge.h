// The console's MTP carried to a running QCMA. The console is on a USB cable; towards QCMA
// this program is a console on the network, on this PC only. Written from the protocol's
// facts as QCMA's and VitaMTP's sources show them; none of their code is here.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "core/scheduler.h"
#include "host/net/net_socket.h"
#include "host/usb/mtp_link.h"

namespace vitaemu {

class QcmaBridge : public MtpProgram {
public:
    struct Ports {
        std::uint16_t qcma = 9309;  // where QCMA listens
        std::uint16_t own = 0;      // where it connects back to; 0: the system chooses
    };

    QcmaBridge(Scheduler& scheduler, UsbLog log, Ports ports);
    QcmaBridge(Scheduler& scheduler, UsbLog log) : QcmaBridge(scheduler, std::move(log), Ports{}) {}
    ~QcmaBridge() override;
    QcmaBridge(const QcmaBridge&) = delete;
    QcmaBridge& operator=(const QcmaBridge&) = delete;
    QcmaBridge(QcmaBridge&&) = delete;
    QcmaBridge& operator=(QcmaBridge&&) = delete;

    void attached(MtpLink& link) override;
    void detached() override;
    void event(const MtpMessage& message) override;

private:
    enum class Stage {
        Off,         // no console on the cable: nothing is scheduled
        Waiting,     // to try again, after some of the host's time
        Connecting,  // to QCMA's port
        Asked,       // CONNECT sent
        Standby,     // STANDBY sent; QCMA closes the connection
        Calling,     // QCMA has yet to open its two connections to us
        Session,     // PTP/IP packets
        Refused,     // QCMA does not know this console: nothing more until the cable is out
    };
    struct Channel {
        NetStream stream;
        Bytes in, out;
        std::size_t sent = 0;  // of `out`
        bool flush();          // true when `out` is all gone
    };
    struct Command {
        MtpMessage message;
        std::shared_ptr<Bytes> data;  // null: none goes to the console
    };
    using Clock = std::chrono::steady_clock;

    void arm();
    void tick();
    void connect();
    void retry_later(const std::string& why);
    void close_all();
    void read_reply();
    void accept_calls();
    bool serve(Channel& channel, bool commands);
    bool packet(Channel& channel, bool commands, std::uint32_t type, ByteSpan body);
    bool command(ByteSpan body);
    void issue();
    void answered(const Command& command, MtpLink::Result result);
    void pump();  // sends what waits on the command connection

    Scheduler& scheduler_;
    UsbLog log_;
    Ports ports_;
    MtpLink* link_ = nullptr;
    std::uint64_t timer_ = 0;
    std::uint64_t generation_ = 0;  // answers to what an earlier connection asked are dropped
    Stage stage_ = Stage::Off;
    Clock::time_point deadline_;  // Waiting: when to try; before Session: when to give up
    bool told_absent_ = false;

    Channel control_, commands_, events_;
    NetListener listener_;
    bool commands_up_ = false, events_up_ = false;

    std::optional<Command> collecting_;  // its data is still coming from QCMA
    bool data_announced_ = false;
    std::uint64_t expected_ = 0;
    std::optional<Command> ready_;  // for the console, once the link is free
    bool waiting_ = false;          // the console has a command of ours
    Bytes incoming_;                // data from the console, going out in packets
    std::size_t incoming_at_ = 0;
    Bytes response_;                 // its response packet, after that data
    std::uint32_t transaction_ = 0;  // of the data, and the last one seen
    std::uint16_t op_ = 0;           // QCMA's last operation
    bool session_open_ = false;      // the console's MTP session
    bool close_session_ = false;     // to be closed, because QCMA went away without doing it
};

}  // namespace vitaemu
