// The bridge to QCMA, against a made-up QCMA on loopback sockets and a made-up console.
// Every port is the system's choice: the user may be running the real QCMA.
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/scheduler.h"
#include "host/usb/qcma_bridge.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

using namespace std::chrono_literals;
constexpr Picoseconds kMs = 1'000'000'000;

// Calls `step` until `done`; fails after a few seconds of host time.
void until(const std::function<bool()>& done, const std::function<void()>& step) {
    const auto limit = std::chrono::steady_clock::now() + 8s;
    while (!done()) {
        CHECK(std::chrono::steady_clock::now() < limit);
        step();
        std::this_thread::sleep_for(100us);
    }
}

struct FakeConsole : MtpLink {
    struct Seen {
        MtpMessage command;
        std::optional<Bytes> data;
    };
    std::vector<Seen> seen;
    std::function<void(Result)> done;

    void transact(const MtpMessage& command, const Bytes* data, std::function<void(Result)> d) override {
        CHECK(!busy());
        seen.push_back({command, data ? std::optional<Bytes>(*data) : std::nullopt});
        done = std::move(d);
    }
    bool busy() const override { return static_cast<bool>(done); }
    void answer(std::uint16_t code, std::vector<std::uint32_t> parameters = {}, Bytes data = {}) {
        const std::uint32_t id = seen.back().command.transaction;
        auto d = std::exchange(done, {});
        d({{code, id, std::move(parameters)}, std::move(data)});
    }
};

struct Packet {
    std::uint32_t type = 0;
    Bytes body;
};

void add(Bytes& out, std::uint32_t v, int bytes = 4) {
    for (int i = 0; i < bytes; i++)
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

Bytes packet(std::uint32_t type, const Bytes& body = {}) {
    Bytes out;
    add(out, static_cast<std::uint32_t>(8 + body.size()));
    add(out, type);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

Bytes command(std::uint16_t code, std::uint32_t id, const std::vector<std::uint32_t>& parameters = {}) {
    Bytes body;
    add(body, 1);  // "no data to the console", whatever follows
    add(body, code, 2);
    add(body, id);
    for (std::uint32_t p : parameters)
        add(body, p);
    return packet(6, body);
}

Bytes start_data(std::uint32_t id, std::uint64_t size) {
    Bytes body;
    add(body, id);
    add(body, static_cast<std::uint32_t>(size));
    add(body, static_cast<std::uint32_t>(size >> 32));
    return packet(9, body);
}

Bytes data_packet(std::uint32_t type, std::uint32_t id, ByteSpan data) {
    Bytes body;
    add(body, id);
    body.insert(body.end(), data.begin(), data.end());
    return packet(type, body);
}

struct World {
    Scheduler scheduler;
    FakeConsole console;
    std::vector<std::string> log;
    NetListener qcma;  // QCMA's port
    std::optional<NetStream> control;
    NetStream commands, events;
    Bytes control_in, commands_in, events_in;
    std::uint16_t qcma_port = 0, device_port = 0;
    std::optional<QcmaBridge> bridge;

    explicit World(bool listening = true) {
        CHECK(qcma.listen_loopback(0));
        qcma_port = qcma.port();
        if (!listening)
            qcma.close();
        bridge.emplace(scheduler, [this](const std::string& line) { log.push_back(line); },
                       QcmaBridge::Ports{qcma_port, 0});
    }

    void step() { scheduler.advance(kMs); }
    void run(const std::function<bool()>& done) {
        until(done, [this] { step(); });
    }
    bool said(const std::string& part) const {
        return std::any_of(log.begin(), log.end(),
                           [&](const std::string& l) { return l.find(part) != std::string::npos; });
    }

    std::string read_line(NetStream& stream, Bytes& in) {
        std::string line;
        run([&] {
            stream.receive(in, 4096);
            const std::string text(in.begin(), in.end());
            const std::size_t end = text.rfind("\r\n");
            if (end == std::string::npos)
                return false;
            line = text.substr(0, end + 2);
            in.clear();
            return true;
        });
        return line;
    }

    void send(NetStream& stream, const Bytes& bytes) {
        std::size_t sent = 0;
        run([&] {
            sent += stream.send(ByteSpan(bytes).subspan(sent));
            return sent == bytes.size();
        });
    }
    void send(const Bytes& bytes) { send(commands, bytes); }

    Packet read(NetStream& stream, Bytes& in) {
        const auto whole = [&] { return in.size() >= 8 && in.size() >= rd32(in, 0); };
        run([&] {
            if (!whole())
                stream.receive(in, 1 << 20);
            return whole();
        });
        const std::uint32_t length = rd32(in, 0);
        Packet p{rd32(in, 4), Bytes(in.begin() + 8, in.begin() + length)};
        in.erase(in.begin(), in.begin() + length);
        return p;
    }
    Packet read() { return read(commands, commands_in); }

    // QCMA's side up to STANDBY; `status` is what it answers to CONNECT.
    void greet(const std::string& status = "210 OK") {
        run([&] {
            control = qcma.accept();
            return control.has_value();
        });
        const std::string connect = read_line(*control, control_in);
        const std::string head = "CONNECT * HTTP/1.1\r\ndevice-id:";
        CHECK(connect.rfind(head, 0) == 0);
        const std::size_t id_end = connect.find("\r\n", head.size());
        const std::string id = connect.substr(head.size(), id_end - head.size());
        CHECK(id.size() <= 32 && id.find("BRIDGE") != std::string::npos && id.find(' ') == std::string::npos);
        const std::string port_key = "\r\ndevice-port:";
        CHECK(connect.compare(id_end, port_key.size(), port_key) == 0);
        device_port = static_cast<std::uint16_t>(std::stoi(connect.substr(id_end + port_key.size())));
        Bytes reply;
        for (char c : "HTTP/1.1 " + status + "\r\n")
            reply.push_back(static_cast<std::uint8_t>(c));
        reply.push_back(0);  // VitaMTP sends the text's end too
        send(*control, reply);
    }

    void handshake() {
        greet();
        CHECK(read_line(*control, control_in) == "STANDBY * HTTP/1.1\r\n");
        run([&] {
            control->receive(control_in, 16);
            return control->state() == NetStream::State::Closed;
        });
        control.reset();
        commands = NetStream::connect_loopback(device_port);
        run([&] { return commands.state() == NetStream::State::Open; });
        events = NetStream::connect_loopback(device_port);
        run([&] { return events.state() == NetStream::State::Open; });
        send(packet(1, Bytes(16, 0)));
        const Packet ack = read();
        CHECK(ack.type == 2 && ack.body.size() >= 20);
        Bytes id(ack.body.begin(), ack.body.begin() + 4);
        send(events, packet(3, id));
        CHECK(read(events, events_in).type == 4);
        CHECK(said("connected to QCMA"));
    }

    void connect() {
        bridge->attached(console);
        handshake();
    }

    // QCMA's next command reaches the console.
    void forwarded(std::size_t count) {
        run([&] { return console.seen.size() == count; });
    }

    void response(std::uint16_t code, std::uint32_t id, const std::vector<std::uint32_t>& parameters = {}) {
        const Packet p = read();
        CHECK(p.type == 7 && p.body.size() == 6 + 4 * parameters.size());
        CHECK(rd16(p.body, 0) == code && rd32(p.body, 2) == id);
        for (std::size_t i = 0; i < parameters.size(); i++)
            CHECK(rd32(p.body, 6 + 4 * i) == parameters[i]);
    }

    // The data phase the other way, without its response.
    Bytes data_from_console(std::uint32_t id) {
        const Packet start = read();
        CHECK(start.type == 9 && start.body.size() == 12 && rd32(start.body, 0) == id);
        const std::size_t size = rd32(start.body, 4);
        Bytes data;
        while (data.size() < size) {
            const Packet p = read();
            CHECK(p.body.size() >= 4 && p.body.size() - 4 <= 32756 && rd32(p.body, 0) == id);
            data.insert(data.end(), p.body.begin() + 4, p.body.end());
            CHECK(p.type == (data.size() == size ? 12u : 10u));
        }
        return data;
    }

    void closed(NetStream& stream) {
        Bytes rest;
        run([&] {
            stream.receive(rest, 4096);
            return stream.state() == NetStream::State::Closed;
        });
    }
};

void net_socket_loopback() {
    NetListener listener;
    CHECK(listener.listen_loopback(0) && listener.port() != 0);
    NetListener second;
    CHECK(!second.listen_loopback(listener.port()));
    CHECK(!listener.accept());
    NetStream client = NetStream::connect_loopback(listener.port());
    std::optional<NetStream> server;
    const auto nothing = [] {};
    until([&] { return (server || (server = listener.accept())) && client.state() == NetStream::State::Open; },
          nothing);
    Bytes in;
    CHECK(server->receive(in, 100) == 0 && server->state() == NetStream::State::Open);  // does not wait

    // Nobody reads: send takes less and less, and returns.
    const Bytes block(1 << 20, 0x5A);
    std::size_t sent = 0, took = 1;
    for (int i = 0; i < 256 && took; i++)
        sent += took = client.send(block);
    CHECK(took == 0 && sent > 0);
    client.finish_sending();
    until([&] {
        server->receive(in, 65536);
        return server->state() == NetStream::State::Closed;
    }, nothing);
    CHECK(in.size() == sent);

    const std::uint16_t port = listener.port();
    listener.close();
    NetStream refused = NetStream::connect_loopback(port);
    until([&] { return refused.state() == NetStream::State::Closed; }, nothing);
    CHECK(refused.send(block) == 0 && refused.receive(in, 1) == 0);
}

void qcma_bridge_session() {
    World w;
    CHECK(w.scheduler.until_next_event() == UINT64_MAX);
    w.connect();

    w.send(command(0x9513, 1, {7, 8}));
    w.forwarded(1);
    CHECK(w.console.seen[0].command.code == 0x9513 && w.console.seen[0].command.transaction == 1);
    CHECK((w.console.seen[0].command.parameters == std::vector<std::uint32_t>{7, 8}));
    CHECK(!w.console.seen[0].data);
    w.console.answer(0x2001, {5, 6, 9});
    w.response(0x2001, 1, {5, 6, 9});

    // Data to the console: nothing reaches it before the last byte.
    const Bytes text = {1, 2, 3, 4, 5, 6, 7};
    w.send(command(0x951C, 2));
    w.send(start_data(2, text.size()));
    w.send(data_packet(10, 2, ByteSpan(text).subspan(0, 3)));
    for (int i = 0; i < 20; i++)
        w.step();
    CHECK(w.console.seen.size() == 1);
    w.send(data_packet(12, 2, ByteSpan(text).subspan(3)));
    w.forwarded(2);
    CHECK(w.console.seen[1].data && *w.console.seen[1].data == text);
    w.console.answer(0x2001);
    w.response(0x2001, 2);

    // Empty data is data.
    w.send(command(0x9533, 3));
    w.send(start_data(3, 0));
    w.forwarded(3);
    CHECK(w.console.seen[2].data && w.console.seen[2].data->empty());
    w.console.answer(0x2001);
    w.response(0x2001, 3);

    w.send(command(0x9511, 4));
    w.forwarded(4);
    CHECK(!w.console.seen[3].data);
    w.console.answer(0x2001, {}, text);
    CHECK(w.data_from_console(4) == text);
    w.response(0x2001, 4);

    w.send(command(0x9524, 5));
    w.forwarded(5);
    w.console.answer(0x2001);
    CHECK(w.data_from_console(5).empty());
    w.response(0x2001, 5);

    w.send(command(0x9524, 6));  // refused: a response in place of the data
    w.forwarded(6);
    w.console.answer(0xA002);
    w.response(0xA002, 6);

    w.send(packet(13));
    CHECK(w.read().type == 14);

    w.bridge->event({0xC104, 9, {10, 11, 12, 13}});
    const Packet e = w.read(w.events, w.events_in);
    CHECK(e.type == 8 && e.body.size() == 18);
    CHECK(rd16(e.body, 0) == 0xC104 && rd32(e.body, 2) == 9 && rd32(e.body, 6) == 10 && rd32(e.body, 14) == 12);

    w.bridge->detached();
    w.closed(w.commands);
    w.closed(w.events);
    CHECK(w.scheduler.until_next_event() == UINT64_MAX);  // no cable, nothing to do
}

void qcma_bridge_refused() {
    {
        World w(false);
        w.bridge->attached(w.console);
        w.run([&] { return w.said("not running"); });
        CHECK(w.said("Disable Wi-Fi monitoring"));
        const Picoseconds before = w.scheduler.now();
        w.step();
        CHECK(w.scheduler.now() == before + kMs);
        CHECK(w.qcma.listen_loopback(w.qcma_port));  // QCMA is started
        w.handshake();                               // and found on a later try
        CHECK(std::count_if(w.log.begin(), w.log.end(), [](const std::string& l) {
                  return l.find("not running") != std::string::npos;
              }) == 1);
    }
    {
        World w;
        w.bridge->attached(w.console);
        w.greet("605 NG");
        w.run([&] { return w.said("605"); });
        w.closed(*w.control);
        const auto limit = std::chrono::steady_clock::now() + 2500ms;
        while (std::chrono::steady_clock::now() < limit) {
            w.step();
            CHECK(!w.qcma.accept());
            std::this_thread::sleep_for(1ms);
        }
        CHECK(w.log.size() == 1);
    }
    {
        // QCMA goes away while the console works on a command.
        World w;
        w.connect();
        w.send(command(0x1002, 0, {1}));
        w.forwarded(1);
        w.console.answer(0x2001);
        w.response(0x2001, 0);
        w.send(command(0x9511, 1));
        w.forwarded(2);
        w.commands.close();
        w.events.close();
        w.run([&] { return w.said("closed the connection"); });
        w.handshake();                  // it starts over, the console still busy
        w.send(command(0x1002, 0, {1}));
        for (int i = 0; i < 20; i++)
            w.step();
        CHECK(w.console.seen.size() == 2);
        w.console.answer(0x2001, {}, Bytes(100, 1));  // nobody's now
        w.forwarded(3);
        CHECK(w.console.seen[2].command.code == 0x1003);  // the old session is closed first
        w.console.answer(0x2001);
        w.forwarded(4);
        CHECK(w.console.seen[3].command.code == 0x1002);
        w.console.answer(0x2001);
        w.response(0x2001, 0);
    }
}

Bytes pattern(std::size_t size, unsigned seed) {
    Bytes data(size);
    for (std::size_t i = 0; i < size; i++)
        data[i] = static_cast<std::uint8_t>((i * 31 + (i >> 11) + seed) & 0xFF);
    return data;
}

void qcma_bridge_large() {
    World w;
    w.connect();
    const Bytes to = pattern(5'000'000, 1), from = pattern(6'000'001, 2);

    w.send(command(0x100D, 1));
    w.send(start_data(1, to.size()));
    for (std::size_t at = 0; at < to.size(); at += 32756) {
        const std::size_t n = std::min<std::size_t>(32756, to.size() - at);
        w.send(data_packet(at + n == to.size() ? 12u : 10u, 1, ByteSpan(to).subspan(at, n)));
    }
    w.forwarded(1);
    CHECK(w.console.seen[0].data && *w.console.seen[0].data == to);
    w.console.answer(0x2001);
    w.response(0x2001, 1);

    w.send(command(0x1009, 2, {3}));
    w.forwarded(2);
    w.console.answer(0x2001, {}, from);
    for (int i = 0; i < 100; i++)
        w.step();  // QCMA is not reading: the socket fills and the machine goes on
    CHECK(w.data_from_console(2) == from);
    w.response(0x2001, 2);
}

void qcma_bridge_malformed() {
    const auto refuses = [](const std::vector<Bytes>& packets, const std::string& why) {
        World w;
        w.connect();
        for (const Bytes& p : packets)
            w.send(p);
        w.closed(w.commands);
        CHECK(w.said("bad packet from QCMA"));
        CHECK(w.said(why));
        CHECK(w.console.seen.size() <= 1);
        w.step();
    };
    refuses({Bytes{3, 0, 0, 0, 6, 0, 0, 0}}, "length 3");
    refuses({Bytes{0, 0, 0, 0x40, 6, 0, 0, 0}}, "length");
    refuses({packet(99)}, "type 99");
    refuses({packet(6, Bytes(9, 0))}, "wrong size");
    refuses({command(0x9513, 1), start_data(1, 4)}, "0x9513");
    refuses({command(0x951C, 1), start_data(2, 4)}, "start of data");
    refuses({command(0x951C, 1), start_data(1, 1ull << 40)}, "no memory");
    refuses({command(0x951C, 1), start_data(1, 2), data_packet(10, 1, Bytes(3, 0))}, "does not fit");
    refuses({command(0x951C, 1), start_data(1, 4), data_packet(12, 1, Bytes(3, 0))}, "shorter");
}

}  // namespace

void register_usb_bridge_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["net_socket_loopback"] = net_socket_loopback;
    tests["qcma_bridge_session"] = qcma_bridge_session;
    tests["qcma_bridge_refused"] = qcma_bridge_refused;
    tests["qcma_bridge_large"] = qcma_bridge_large;
    tests["qcma_bridge_malformed"] = qcma_bridge_malformed;
}
