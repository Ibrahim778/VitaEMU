// Protocol facts: QCMA's common/cmaclient.cpp and VitaMTP's src/wireless.c, vitamtp.c and
// ptp.h (github.com/codestation), master and release 0.4.1 with VitaMTP 2.5.9.
#include "host/usb/qcma_bridge.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <new>
#include <utility>

namespace vitaemu {
namespace {

constexpr Picoseconds kLook = 1'000'000'000;  // 1 ms of machine time
constexpr std::chrono::seconds kRetry{2}, kHandshake{10};
// Ours, and says so: QCMA takes any ID of up to 32 characters without spaces.
constexpr char kDeviceId[] = "VITAEMU-BRIDGE-NOT-A-CONSOLE";

// PTP/IP packet types. A packet is: length (of all of it), type, body.
enum : std::uint32_t {
    kInitCommand = 1,
    kInitCommandAck = 2,
    kInitEvent = 3,
    kInitEventAck = 4,
    kCommand = 6,
    kResponse = 7,
    kEvent = 8,
    kStartData = 9,
    kData = 10,
    kCancel = 11,
    kEndData = 12,
    kPing = 13,
    kPong = 14,
};

constexpr std::size_t kChunk = 32756;          // data bytes a packet, as VitaMTP sends them
constexpr std::size_t kOutBatch = 256 * 1024;  // of data packets made ahead of the socket
constexpr std::size_t kMaxPacket = 16 << 20;   // from QCMA; its own are far smaller
constexpr std::size_t kPerLook = 32 << 20;     // read at most this, then let the machine run

constexpr std::uint16_t kOpenSession = 0x1002, kCloseSession = 0x1003, kOk = 0x2001, kAlreadyOpen = 0x201E;

// The request's data-phase field says "none" whatever follows, so the operation decides:
// these are the ones VitaMTP sends data with (standard MTP, then Sony's).
bool sends_data(std::uint16_t code) {
    constexpr std::array<std::uint16_t, 14> kCodes = {0x100C, 0x100D, 0x1016, 0x9804, 0x9515, 0x9516, 0x951C,
                                                      0x9520, 0x9523, 0x9529, 0x952C, 0x9533, 0x9535, 0x953C};
    return std::ranges::find(kCodes, code) != kCodes.end();
}

// And these it waits for data from: it must get a data phase even when the data is empty.
bool gets_data(std::uint16_t code) {
    constexpr std::array<std::uint16_t, 20> kCodes = {0x1001, 0x1007, 0x1009, 0x101B, 0x9803, 0x9511, 0x9514,
                                                      0x951F, 0x9524, 0x9528, 0x952B, 0x952E, 0x952F, 0x9534,
                                                      0x9536, 0x9537, 0x953B, 0x1004, 0x1005, 0x1008};
    return std::ranges::find(kCodes, code) != kCodes.end();
}

void add16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void add32(Bytes& out, std::uint32_t v) {
    add16(out, static_cast<std::uint16_t>(v));
    add16(out, static_cast<std::uint16_t>(v >> 16));
}

void add_header(Bytes& out, std::uint32_t type, std::size_t body) {
    add32(out, static_cast<std::uint32_t>(8 + body));
    add32(out, type);
}

// A response or event: code, transaction, parameters.
void add_message(Bytes& out, std::uint32_t type, const MtpMessage& m, std::size_t most) {
    const std::size_t n = std::min(m.parameters.size(), most);
    add_header(out, type, 6 + 4 * n);
    add16(out, m.code);
    add32(out, m.transaction);
    for (std::size_t i = 0; i < n; i++)
        add32(out, m.parameters[i]);
}

std::string name_of(std::uint16_t code) {
    char text[8];
    std::snprintf(text, sizeof(text), "0x%04X", code);
    return text;
}

}  // namespace

bool QcmaBridge::Channel::flush() {
    if (sent < out.size())
        sent += stream.send(ByteSpan(out).subspan(sent));
    if (sent < out.size())
        return false;
    out.clear();
    sent = 0;
    return true;
}

QcmaBridge::QcmaBridge(Scheduler& scheduler, UsbLog log, Ports ports)
    : scheduler_(scheduler), log_(std::move(log)), ports_(ports) {}

QcmaBridge::~QcmaBridge() { detached(); }

void QcmaBridge::attached(MtpLink& link) {
    detached();
    link_ = &link;
    told_absent_ = false;
    connect();
    arm();
}

void QcmaBridge::detached() {
    if (timer_)
        scheduler_.cancel(timer_);
    timer_ = 0;
    close_all();
    link_ = nullptr;
    session_open_ = close_session_ = false;
    stage_ = Stage::Off;
}

void QcmaBridge::arm() {
    timer_ = scheduler_.schedule(kLook, [this] {
        tick();
        arm();
    });
}

void QcmaBridge::close_all() {
    generation_++;
    control_ = {};
    commands_ = {};
    events_ = {};
    listener_.close();
    commands_up_ = events_up_ = false;
    collecting_.reset();
    ready_.reset();
    waiting_ = false;
    incoming_.clear();
    incoming_at_ = 0;
    response_.clear();
}

void QcmaBridge::retry_later(const std::string& why) {
    if (!why.empty())
        log_(why);
    close_all();
    close_session_ = close_session_ || session_open_;
    stage_ = Stage::Waiting;
    deadline_ = Clock::now() + kRetry;
}

void QcmaBridge::connect() {
    close_all();
    if (!listener_.listen_loopback(ports_.own)) {
        retry_later("cannot listen on 127.0.0.1:" + std::to_string(ports_.own) + " for QCMA; trying again");
        return;
    }
    control_.stream = NetStream::connect_loopback(ports_.qcma);
    stage_ = Stage::Connecting;
    deadline_ = Clock::now() + kHandshake;
}

void QcmaBridge::tick() {
    // MTP has no way to tell the console that the PC went away: close its session for it.
    if (close_session_ && !link_->busy()) {
        close_session_ = session_open_ = false;
        link_->transact({kCloseSession, ++transaction_, {}}, nullptr, [](const MtpLink::Result&) {});
    }
    if (stage_ > Stage::Waiting && stage_ < Stage::Session && Clock::now() >= deadline_) {
        retry_later(stage_ == Stage::Connecting ? "" : "QCMA did not finish connecting; trying again");
        return;
    }
    switch (stage_) {
    case Stage::Off:
    case Stage::Refused: break;
    case Stage::Waiting:
        if (Clock::now() >= deadline_)
            connect();
        break;
    case Stage::Connecting:
        switch (control_.stream.state()) {
        case NetStream::State::Connecting: break;
        case NetStream::State::Closed: {
            std::string why;
            if (!told_absent_) {
                why = "QCMA is not running, or its wireless listening is off (nothing answers on 127.0.0.1:" +
                      std::to_string(ports_.qcma) +
                      R"(; QCMA's settings, tab "Other", "Disable Wi-Fi monitoring" must be off); trying every 2 s)";
            }
            told_absent_ = true;
            retry_later(why);
            break;
        }
        case NetStream::State::Open: {
            told_absent_ = false;
            const std::string request = std::string("CONNECT * HTTP/1.1\r\ndevice-id:") + kDeviceId +
                                        "\r\ndevice-port:" + std::to_string(listener_.port()) + "\r\n";
            control_.out.assign(request.begin(), request.end());
            control_.flush();
            stage_ = Stage::Asked;
            break;
        }
        }
        break;
    case Stage::Asked:
        control_.flush();
        read_reply();
        break;
    case Stage::Standby:
        // QCMA connects only after it has seen this connection end. Ending our side and
        // reading to its end avoids a reset, which would stop its listener.
        control_.stream.receive(control_.in, 4096);
        control_.in.clear();
        if (control_.stream.state() == NetStream::State::Closed)
            stage_ = Stage::Calling;
        accept_calls();
        break;
    case Stage::Calling: accept_calls(); break;
    case Stage::Session:
        pump();
        events_.flush();
        if (serve(commands_, true) && serve(events_, false)) {
            issue();
            if (commands_.stream.state() == NetStream::State::Closed ||
                events_.stream.state() == NetStream::State::Closed)
                retry_later("QCMA closed the connection; connecting again in 2 s");
        }
        break;
    }
}

void QcmaBridge::read_reply() {
    control_.stream.receive(control_.in, 4096);
    const std::string reply(control_.in.begin(), control_.in.end());
    const std::size_t end = reply.find("\r\n");
    if (end == std::string::npos) {
        if (control_.stream.state() == NetStream::State::Closed) {
            retry_later("QCMA closed the connection without an answer; trying again");
        } else if (reply.size() > 1024) {
            retry_later("bad answer from QCMA to CONNECT; trying again");
        }
        return;
    }
    const std::string status = reply.substr(0, end);
    if (status.starts_with("HTTP/1.1 605")) {
        log_(
            "QCMA answered 605: it does not know this console and wants a PIN registration, which this bridge "
            "does not do; unplug the cable to try again");
        close_all();
        stage_ = Stage::Refused;
        return;
    }
    // 210 says "registered already", which is what QCMA answers to every ID.
    if (!status.starts_with("HTTP/1.1 210") && !status.starts_with("HTTP/1.1 200")) {
        retry_later("bad answer from QCMA to CONNECT; trying again");
        return;
    }
    static constexpr char kStandby[] = "STANDBY * HTTP/1.1\r\n";
    control_.out.assign(kStandby, kStandby + sizeof(kStandby) - 1);
    control_.in.clear();
    control_.flush();  // twenty bytes into an empty buffer
    control_.stream.finish_sending();
    stage_ = Stage::Standby;
}

void QcmaBridge::accept_calls() {
    while (!events_up_) {
        std::optional<NetStream> call = listener_.accept();
        if (!call)
            return;
        // VitaMTP opens the command connection first, then the event one.
        (commands_up_ ? events_ : commands_).stream = std::move(*call);
        (commands_up_ ? events_up_ : commands_up_) = true;
    }
    listener_.close();
    control_ = {};
    stage_ = Stage::Session;
    log_("connected to QCMA");
}

// Reads and handles whole packets. False if the connection was dropped for a bad one.
bool QcmaBridge::serve(Channel& channel, bool commands) {
    std::size_t total = 0;
    for (;;) {
        const std::size_t got = channel.stream.receive(channel.in, kOutBatch);
        total += got;
        std::size_t at = 0;
        while (channel.in.size() - at >= 8) {
            const std::uint32_t length = rd32(channel.in, at);
            const std::uint32_t type = rd32(channel.in, at + 4);
            if (length < 8 || length > kMaxPacket) {
                retry_later("bad packet from QCMA: length " + std::to_string(length) + "; dropping the connection");
                return false;
            }
            if (channel.in.size() - at < length)
                break;
            if (!packet(channel, commands, type, ByteSpan(channel.in).subspan(at + 8, length - 8)))
                return false;
            at += length;
        }
        channel.in.erase(channel.in.begin(), channel.in.begin() + static_cast<std::ptrdiff_t>(at));
        if (got == 0 || total >= kPerLook)
            return true;
    }
}

bool QcmaBridge::packet(Channel& channel, bool commands, std::uint32_t type, ByteSpan body) {
    const auto bad = [this](const std::string& what) {
        retry_later("bad packet from QCMA: " + what + "; dropping the connection");
        return false;
    };
    if (type == kPing) {
        add_header(channel.out, kPong, 0);
    } else if (type == kInitCommand && commands) {
        // Connection number, a GUID of zeros, our name in UTF-16, protocol version 1.0.
        static constexpr char kName[] = "VitaEMU";
        add_header(channel.out, kInitCommandAck, 4 + 16 + 2 * sizeof(kName) + 4);
        add32(channel.out, 1);
        channel.out.insert(channel.out.end(), 16, 0);
        for (char c : kName)
            add16(channel.out, static_cast<std::uint16_t>(c));
        add32(channel.out, 0x00010000);
    } else if (type == kInitEvent && !commands) {
        add_header(channel.out, kInitEventAck, 0);
    } else if (type == kCommand && commands) {
        return command(body);
    } else if (type == kStartData && commands) {
        if (!collecting_)
            return bad("data after operation " + name_of(op_) + ", which this bridge takes to send none");
        if (data_announced_ || body.size() < 12 || rd32(body, 0) != collecting_->message.transaction)
            return bad("a wrong start of data");
        data_announced_ = true;
        expected_ = rd64(body, 4);
        try {
            if (expected_ > 0xFFFFFFFFull)
                throw std::bad_alloc();
            collecting_->data->reserve(static_cast<std::size_t>(expected_));
        } catch (const std::bad_alloc&) {
            return bad("no memory for " + std::to_string(expected_) + " bytes of data");
        }
        if (expected_ == 0) {  // nothing more follows
            ready_ = std::exchange(collecting_, std::nullopt);
        }
    } else if ((type == kData || type == kEndData) && commands) {
        if (!collecting_ && type == kEndData && body.size() == 4)
            return true;  // an empty last packet after all the data
        if (!collecting_ || !data_announced_ || body.size() < 4 || rd32(body, 0) != collecting_->message.transaction ||
            body.size() - 4 > expected_ - collecting_->data->size())
            return bad("data that does not fit its start");
        collecting_->data->insert(collecting_->data->end(), body.begin() + 4, body.end());
        if (collecting_->data->size() == expected_) {
            ready_ = std::exchange(collecting_, std::nullopt);
        } else if (type == kEndData) {
            return bad("data shorter than announced");
        }
    } else if (type == kCancel && commands) {
        collecting_.reset();  // the console has not heard of it yet
    } else {
        return bad("packet type " + std::to_string(type) + " where it does not belong");
    }
    channel.flush();
    return true;
}

bool QcmaBridge::command(ByteSpan body) {
    if (body.size() < 10 || body.size() > 30 || (body.size() - 10) % 4 != 0 || ready_) {
        retry_later(
            "bad packet from QCMA: a command of the wrong size or before the last was done; "
            "dropping the connection");
        return false;
    }
    Command next;
    next.message.code = rd16(body, 4);
    next.message.transaction = rd32(body, 6);
    for (std::size_t at = 10; at < body.size(); at += 4)
        next.message.parameters.push_back(rd32(body, at));
    transaction_ = next.message.transaction;
    op_ = next.message.code;
    collecting_.reset();  // QCMA gave up on a data phase
    data_announced_ = false;
    if (sends_data(next.message.code)) {
        next.data = std::make_shared<Bytes>();
        collecting_ = std::move(next);
    } else {
        ready_ = std::move(next);
    }
    return true;
}

void QcmaBridge::issue() {
    if (!ready_ || waiting_ || !response_.empty() || close_session_ || link_->busy())
        return;
    const Command sent = *ready_;
    ready_.reset();
    waiting_ = true;
    // The callback keeps the data alive for as long as the link may read it.
    link_->transact(sent.message, sent.data.get(),
                    [this, sent = sent, generation = generation_](MtpLink::Result result) {
                        if (generation == generation_) {
                            answered(sent, std::move(result));
                        } else if (sent.message.code == kOpenSession && result.response.code == kOk) {
                            close_session_ = session_open_ = true;  // opened for a PC that has gone
                        }
                    });
}

void QcmaBridge::answered(const Command& command, MtpLink::Result result) {
    waiting_ = false;
    const std::uint16_t op = command.message.code;
    const std::uint16_t code = result.response.code;
    if (op == kOpenSession && (code == kOk || code == kAlreadyOpen)) {
        session_open_ = true;
    } else if (op == kCloseSession) {
        session_open_ = false;
    }
    response_.clear();
    add_message(response_, kResponse, result.response, 5);
    // QCMA takes a response in place of the data as a failure, which it is.
    if (!result.data.empty() || (code == kOk && gets_data(op))) {
        if (result.data.size() > 0xFFFFFFFFull) {
            retry_later("more data from the console than the protocol can carry; dropping the connection");
            return;
        }
        incoming_ = std::move(result.data);
        incoming_at_ = 0;
        add_header(commands_.out, kStartData, 12);
        add32(commands_.out, command.message.transaction);
        add32(commands_.out, static_cast<std::uint32_t>(incoming_.size()));
        add32(commands_.out, 0);
        transaction_ = command.message.transaction;
    }
    pump();
}

void QcmaBridge::pump() {
    while (commands_.flush()) {
        if (incoming_at_ < incoming_.size()) {
            while (incoming_at_ < incoming_.size() && commands_.out.size() < kOutBatch) {
                const std::size_t n = std::min(kChunk, incoming_.size() - incoming_at_);
                add_header(commands_.out, incoming_at_ + n == incoming_.size() ? kEndData : kData, 4 + n);
                add32(commands_.out, transaction_);
                const auto from = incoming_.begin() + static_cast<std::ptrdiff_t>(incoming_at_);
                commands_.out.insert(commands_.out.end(), from, from + static_cast<std::ptrdiff_t>(n));
                incoming_at_ += n;
            }
        } else if (!response_.empty()) {
            incoming_ = {};
            incoming_at_ = 0;
            commands_.out = std::exchange(response_, {});
        } else {
            return;
        }
    }
}

void QcmaBridge::event(const MtpMessage& message) {
    if (stage_ != Stage::Session)
        return;                                    // nobody to tell
    add_message(events_.out, kEvent, message, 3);  // VitaMTP reads at most three
    events_.flush();
}

}  // namespace vitaemu
