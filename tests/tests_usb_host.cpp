// The PC's end of the USB cable (src/host/usb/usb_host, mtp_pipe), against a made-up console.
#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "host/usb/usb_host.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kUs = 1'000'000, kMs = 1000 * kUs;
constexpr unsigned kIn = 1, kOut = 2, kEventEp = 3;

Bytes device_descriptor(std::uint16_t vendor = 0x054C, std::uint16_t product = 0x04E4) {
    Bytes d = {18, 1, 0, 2, 0, 0, 0, 64, 0, 0, 0, 0, 0, 1, 0, 2, 3, 1};
    wr16(d, 8, vendor);
    wr16(d, 10, product);
    return d;
}

Bytes config_descriptor(bool interrupt = true) {
    Bytes d = {9,  2, 0, 0,    1, 1, 0, 0xC0, 1,    9, 4,    0,
               0,  3, 0, 0,    0, 0, 7, 5,    0x81, 2, 0,    2,
               0,  7, 5, 0x02, 2, 0, 2, 0,    7,    5, 0x83, static_cast<std::uint8_t>(interrupt ? 3 : 2),
               64, 0, 4};
    wr16(d, 2, static_cast<std::uint16_t>(d.size()));
    return d;
}

// A container as it goes over the wire; `length` other than the truth when a test wants that.
Bytes container(std::uint16_t type, std::uint16_t code, std::uint32_t transaction, const Bytes& payload = {},
                std::optional<std::uint32_t> length = {}) {
    Bytes out(12);
    wr32(out, 0, length ? *length : static_cast<std::uint32_t>(12 + payload.size()));
    wr16(out, 4, type);
    wr16(out, 6, code);
    wr32(out, 8, transaction);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Bytes words(std::initializer_list<std::uint32_t> values) {
    Bytes out;
    for (const std::uint32_t v : values) {
        out.resize(out.size() + 4);
        wr32(out, out.size() - 4, v);
    }
    return out;
}

Bytes pattern(std::size_t size) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + i / 512);
    return out;
}

struct Console : UsbLink {
    Scheduler* scheduler = nullptr;
    bool plugged = false;
    Bytes device = device_descriptor(), config = config_descriptor();
    bool stall_descriptors = false, hold_ep0 = false, hold_out = false;
    bool frames_wanted = false;
    long long unplug_after = -1;  // calls left before the cable comes out

    // What happened.
    int calls = 0, calls_unplugged = 0, resets = 0, ep0_reads = 0;
    Picoseconds reset_at = 0, pulled_at = 0;
    std::vector<unsigned> frame_numbers;
    std::vector<std::array<std::uint8_t, 8>> setups;
    std::vector<Bytes> received;  // whole transfers of the bulk OUT endpoint
    std::function<void(const Bytes&)> on_transfer;

    // Bulk and interrupt state.
    std::deque<Bytes> in_packets, events;
    Bytes out_transfer;
    bool in_halted = false, out_halted = false;
    int halt_out_after = -1;  // packets
    std::uint16_t status_code = 0x2001;
    int busy_answers = 0;
    std::vector<unsigned> status_params, cleared;

    Bytes control;
    std::size_t control_at = 0;
    bool control_in = false;

    void changed() {
        if (on_change)
            on_change();
    }
    void plug(bool in) {
        plugged = in;
        if (!in && scheduler)
            pulled_at = scheduler->now();
        // Nothing is left over on either side of a pulled cable.
        in_packets.clear();
        events.clear();
        out_transfer.clear();
        in_halted = out_halted = false;
        changed();
    }
    void count() {
        // Calls in a later event than the pull: the host had its chance to look.
        if (!plugged && scheduler->now() > pulled_at)
            calls_unplugged++;
        calls++;
        if (unplug_after > 0 && !--unplug_after)
            plug(false);
    }

    // A transfer: cut into packets, with an empty one after a full last one.
    void send(const Bytes& data, bool zlp = true) {
        for (std::size_t at = 0; at < data.size(); at += 512)
            in_packets.emplace_back(data.begin() + static_cast<std::ptrdiff_t>(at),
                                    data.begin() + static_cast<std::ptrdiff_t>(std::min(data.size(), at + 512)));
        if (data.empty() || (zlp && data.size() % 512 == 0))
            in_packets.emplace_back();
        changed();
    }
    void packet(const Bytes& p) {
        in_packets.push_back(p);
        changed();
    }
    void event(const Bytes& p) {
        events.push_back(p);
        changed();
    }

    bool pulled_up() const override { return plugged; }
    void begin_bus_reset() override {
        count();
        resets++;
        reset_at = scheduler->now();
    }
    void end_bus_reset() override { count(); }
    bool wants_frames() const override { return frames_wanted; }
    void start_of_frame(unsigned number) override {
        count();
        frame_numbers.push_back(number);
    }
    Answer setup(std::span<const std::uint8_t, 8> p) override {
        count();
        std::array<std::uint8_t, 8> s;
        std::copy(p.begin(), p.end(), s.begin());
        setups.push_back(s);
        const unsigned value = s[2] | s[3] << 8, index = s[4] | s[5] << 8, length = s[6] | s[7] << 8;
        control.clear();
        control_at = 0;
        control_in = (s[0] & 0x80) != 0;
        if (s[0] == 0x80 && s[1] == 6) {
            if (stall_descriptors)
                return Answer::Stall;
            control = value >> 8 == 1 ? device : config;
        } else if (s[0] == 0xA1 && s[1] == 0x67) {
            control = {0, 0, 0, 0};
            wr16(control, 2, busy_answers > 0 ? std::uint16_t(0x2019) : status_code);
            if (busy_answers > 0)
                busy_answers--;
            for (const unsigned e : status_params) {
                control.resize(control.size() + 4);
                wr32(control, control.size() - 4, e);
            }
            wr16(control, 0, static_cast<std::uint16_t>(control.size()));
            status_params.clear();  // the console forgets a halt once it has told of it
        } else if (s[0] == 0x02 && s[1] == 1) {
            cleared.push_back(index);
            if (index == 0x81)
                in_halted = false;
            if (index == 0x02) {
                out_halted = false;
                out_transfer.clear();
            }
        }
        control.resize(std::min<std::size_t>(control.size(), length));
        return Answer::Ack;
    }
    Answer in(unsigned endpoint, Bytes& p) override {
        count();
        if (endpoint == 0) {
            ep0_reads++;
            if (hold_ep0 && control_in)
                return Answer::Nak;
            const std::size_t size = std::min<std::size_t>(64, control.size() - control_at);
            p.assign(control.begin() + static_cast<std::ptrdiff_t>(control_at),
                     control.begin() + static_cast<std::ptrdiff_t>(control_at + size));
            control_at += size;
            return Answer::Ack;
        }
        std::deque<Bytes>& queue = endpoint == kEventEp ? events : in_packets;
        if (endpoint == kIn && in_halted)
            return Answer::Stall;
        if (queue.empty())
            return Answer::Nak;
        p = std::move(queue.front());
        queue.pop_front();
        return Answer::Ack;
    }
    Answer out(unsigned endpoint, ByteSpan p) override {
        count();
        if (endpoint == 0)
            return Answer::Ack;
        CHECK(endpoint == kOut && p.size() <= 512);
        if (out_halted)
            return Answer::Stall;
        if (hold_out)
            return Answer::Nak;
        if (halt_out_after >= 0 && !halt_out_after--) {
            out_halted = true;
            return Answer::Stall;
        }
        out_transfer.insert(out_transfer.end(), p.begin(), p.end());
        if (p.size() < 512) {
            received.push_back(std::move(out_transfer));
            out_transfer.clear();
            if (on_transfer)
                on_transfer(received.back());
        }
        return Answer::Ack;
    }
};

struct Program : MtpProgram {
    MtpLink* link = nullptr;
    int attaches = 0, detaches = 0;
    std::vector<MtpMessage> events;
    void attached(MtpLink& l) override {
        link = &l;
        attaches++;
    }
    void detached() override {
        link = nullptr;
        detaches++;
    }
    void event(const MtpMessage& m) override { events.push_back(m); }
};

struct World {
    Scheduler scheduler;
    Console console;
    Program program;
    std::vector<std::string> log;
    std::optional<MtpLink::Result> result;
    Picoseconds done_at = 0;
    std::unique_ptr<UsbHost> host;

    World() {
        console.scheduler = &scheduler;
        host = std::make_unique<UsbHost>(console, scheduler, program,
                                         [this](const std::string& line) { log.push_back(line); });
    }
    void run(Picoseconds time) { scheduler.advance(time); }
    bool quiet() const { return scheduler.until_next_event() == UINT64_MAX; }
    void configure() {
        console.plug(true);
        run(200 * kMs);
        CHECK(program.link && program.attaches - program.detaches == 1);
    }
    void begin(std::uint16_t code, std::uint32_t transaction, const Bytes* data = nullptr,
               std::vector<std::uint32_t> parameters = {}) {
        result.reset();
        program.link->transact({code, transaction, std::move(parameters)}, data, [this](MtpLink::Result r) {
            result = std::move(r);
            done_at = scheduler.now();
        });
        CHECK(!result);  // never from inside transact
    }
    bool logged(const std::string& part) const {
        return std::any_of(log.begin(), log.end(),
                           [&](const std::string& l) { return l.find(part) != std::string::npos; });
    }
};

void enumerates() {
    World w;
    CHECK(w.quiet());
    w.run(kMs);
    w.console.plug(true);
    w.run(99 * kMs);
    CHECK(w.console.resets == 0);  // debounce
    w.run(101 * kMs);
    CHECK(w.console.resets == 1 && w.console.reset_at >= 101 * kMs);
    CHECK(w.log == std::vector<std::string>{"usb: a console at high speed, 054C:04E4, configured"});
    CHECK(w.program.attaches == 1 && w.program.detaches == 0 && w.program.link && !w.program.link->busy());
    CHECK(w.console.frame_numbers.empty() && w.quiet());
    // Device 8, address, device 18, configuration 9 and whole, set configuration; no strings.
    const auto& s = w.console.setups;
    CHECK(s.size() == 6);
    CHECK(s[0][1] == 6 && s[0][3] == 1 && s[0][6] == 8);
    CHECK(s[1][1] == 5 && s[1][2] == 1);
    CHECK(s[2][1] == 6 && s[2][3] == 1 && s[2][6] == 18);
    CHECK(s[3][3] == 2 && s[3][6] == 9);
    CHECK(s[4][3] == 2 && s[4][6] == 39);
    CHECK(s[5][0] == 0 && s[5][1] == 9 && s[5][2] == 1);

    // Plugged in before the host exists, and the host destroyed in the middle.
    World x;
    x.host.reset();
    x.console.plugged = true;
    x.host = std::make_unique<UsbHost>(x.console, x.scheduler, x.program, [](const std::string&) {});
    x.run(105 * kMs);
    CHECK(x.console.resets == 1);
    x.host.reset();
    CHECK(x.quiet() && !x.console.on_change);
    w.host.reset();
    CHECK(w.quiet() && w.program.detaches == 1);
}

void nak() {
    World w;
    w.console.hold_ep0 = true;
    w.console.plug(true);
    w.run(200 * kMs);
    CHECK(w.console.ep0_reads == 1 && w.quiet());
    const int calls = w.console.calls;
    w.run(10'000 * kMs);
    CHECK(w.console.calls == calls && w.quiet());
    w.console.hold_ep0 = false;
    w.console.changed();
    w.run(100 * kMs);
    CHECK(w.program.link);

    // A command the console does not take, then an answer that does not come.
    w.console.hold_out = true;
    w.begin(0x1001, 1);
    w.run(kMs);
    CHECK(w.quiet() && !w.result);
    w.console.hold_out = false;
    w.console.changed();
    w.run(10'000 * kMs);
    CHECK(w.quiet() && !w.result && w.program.link->busy() && w.console.received.size() == 1);
    CHECK(throws<std::logic_error>([&] { w.program.link->transact({}, nullptr, [](MtpLink::Result) {}); }));
    w.console.send(container(3, 0x2001, 1));
    w.run(kMs);
    CHECK(w.result && w.result->response.code == 0x2001 && !w.program.link->busy() && w.quiet());
}

// 64 KiB from the console: 128 packets and an empty one at 10 us each, or by their bytes, 55 and 512 of the 7500 that
// a microframe holds.
void packets_take_time() {
    const auto takes = [](bool by_bytes) {
        World w;
        if (by_bytes)
            w.host->time_packets();
        w.configure();
        w.begin(0x1009, 1);
        w.run(kMs);
        const Picoseconds began = w.scheduler.now();
        w.console.send(container(2, 0x1009, 1, pattern(0x10000 - 12)));
        w.console.send(container(3, 0x2001, 1));
        w.run(10 * kMs);
        CHECK(w.result && w.result->response.code == 0x2001 && w.result->data.size() == 0x10000 - 12);
        return w.done_at - began;
    };
    constexpr Picoseconds kMicrosecond = 1'000'000;
    CHECK(takes(false) == 130 * 10 * kMicrosecond);
    const Picoseconds timed = takes(true);  // the first look, 128 full packets, the empty one
    CHECK(timed / kMicrosecond == (55 + 128 * (55 + 512) + 55) * 125 / 7500);
}

void stranger() {
    for (int which = 0; which < 3; which++) {
        World w;
        if (which == 0)
            w.console.device = device_descriptor(0x1234, 0x5678);
        if (which == 1)
            w.console.stall_descriptors = true;
        if (which == 2)
            w.console.config = config_descriptor(false);
        w.console.plug(true);
        w.run(300 * kMs);
        CHECK(w.program.attaches == 0 && w.log.size() == 1 && w.quiet());
        CHECK(w.logged(which == 0 ? "1234:5678" : which == 1 ? "stalled" : "MTP endpoints"));
        const int calls = w.console.calls;
        w.console.changed();
        w.run(300 * kMs);
        CHECK(w.console.calls == calls && w.log.size() == 1);
        // A console in its place is taken.
        w.console.plug(false);
        w.run(kMs);
        w.console.device = device_descriptor();
        w.console.config = config_descriptor();
        w.console.stall_descriptors = false;
        w.configure();
    }
}

// A console that answers: data for command 0x1009, "OK" for everything.
void answer_commands(Console& c, const Bytes& data) {
    c.on_transfer = [&c, data](const Bytes& t) {
        const std::uint16_t type = rd16(t, 4), code = rd16(t, 6);
        const std::uint32_t id = rd32(t, 8);
        if (type == 1 && code == 0x100C)
            return;  // its data follows
        if (type == 1 && code == 0x1009)
            c.send(container(2, code, id, data));
        c.send(container(3, 0x2001, id, words({7, 8})));
    };
}

void full_use(World& w) {
    const Bytes data = pattern(1500);
    answer_commands(w.console, data);
    w.begin(0x1009, 1);
    w.run(10 * kMs);
    CHECK(w.result && w.result->data == data);
    w.begin(0x100C, 2, &data);
    w.run(10 * kMs);
    CHECK(w.result && w.result->response.code == 0x2001);
    w.console.event(container(4, 0x4002, 0, words({5})));
    w.run(kMs);
}

void unplug() {
    int total;
    {
        World w;
        w.console.plug(true);
        w.run(200 * kMs);
        full_use(w);
        total = w.console.calls;
    }
    CHECK(total > 20);
    // By the calls made to the console, then by time (debounce, reset, recovery).
    std::vector<std::pair<int, Picoseconds>> cases;
    for (int k = 1; k <= total; k++)
        cases.emplace_back(k, 0);
    for (const Picoseconds at : {50 * kUs, 50 * kMs, 105 * kMs, 115 * kMs})
        cases.emplace_back(-1, at);
    for (const auto& [k, at] : cases) {
        World w;
        const Bytes data = pattern(1500);
        answer_commands(w.console, data);
        w.console.unplug_after = k;
        w.console.plug(true);
        if (at) {
            w.run(at);
            w.console.plug(false);
        }
        w.run(200 * kMs);
        if (w.program.link) {  // go on until the cable goes
            w.begin(0x1009, 1);
            w.run(10 * kMs);
        }
        if (w.program.link) {
            w.begin(0x100C, 2, &data);
            w.run(10 * kMs);
        }
        if (w.program.link)
            w.console.event(container(4, 0x4002, 0, words({5})));
        w.run(100 * kMs);
        CHECK(!w.console.plugged && !w.program.link && w.program.attaches == w.program.detaches);
        CHECK(w.quiet() && w.console.calls_unplugged == 0);
        // And in again.
        w.console.unplug_after = -1;
        w.console.received.clear();
        w.configure();
        full_use(w);
    }
}

void frames() {
    World w;
    w.console.frames_wanted = true;
    w.console.plug(true);
    w.run(99 * kMs);
    CHECK(w.console.frame_numbers.empty());  // none before the reset
    w.run(101 * kMs);
    CHECK(w.program.link);
    const std::size_t before = w.console.frame_numbers.size();
    w.run(10 * kMs);
    CHECK(w.console.frame_numbers.size() == before + 80);
    CHECK(w.console.frame_numbers.back() - w.console.frame_numbers[before] == 9 ||
          w.console.frame_numbers.back() - w.console.frame_numbers[before] == 10);
    w.run(2100 * kMs);  // the number wraps at 2048
    CHECK(*std::max_element(w.console.frame_numbers.begin(), w.console.frame_numbers.end()) == 2047);
    w.console.frames_wanted = false;
    w.run(kMs);
    CHECK(w.quiet());
    const std::size_t stopped = w.console.frame_numbers.size();
    w.run(10 * kMs);
    CHECK(w.console.frame_numbers.size() == stopped);
    w.console.frames_wanted = true;
    w.console.changed();
    w.run(kMs);
    CHECK(w.console.frame_numbers.size() > stopped);
    w.console.plug(false);
    w.run(kMs);
    CHECK(w.quiet());
}

void split() {
    for (const std::size_t size : {0u, 1u, 499u, 500u, 501u, 512u, 1012u, 1024u, 100000u, 4u << 20}) {
        const Bytes data = pattern(size);
        // From the console: header and data together, apart, and with the length not said.
        for (int shape = 0; shape < 4; shape++) {
            // A header alone with no length said is the same thing as data that follows.
            if (shape == 2 && !size)
                continue;
            World w;
            w.configure();
            w.console.on_transfer = [&](const Bytes&) {
                const std::optional<std::uint32_t> length =
                    shape >= 2 ? std::optional<std::uint32_t>(0xFFFFFFFF) : std::nullopt;
                if (shape == 0 || shape == 2) {
                    w.console.send(container(2, 0x1009, 3, data, length));
                } else {
                    w.console.packet(
                        container(2, 0x1009, 3, {}, length ? length : static_cast<std::uint32_t>(12 + size)));
                    if (size || shape == 3)
                        w.console.send(data);
                }
                w.console.send(container(3, 0x2001, 3, words({1, 2, 3, 4, 5})));
            };
            w.begin(0x1009, 3, nullptr, {0x10, 0x20});
            w.run(200 * kMs);
            CHECK(w.result && w.result->data == data && w.console.in_packets.empty() && w.log.size() == 1);
            CHECK((w.result->response.parameters == std::vector<std::uint32_t>{1, 2, 3, 4, 5}));
            CHECK(w.result->response.code == 0x2001 && w.result->response.transaction == 3 && w.quiet());
            CHECK(w.console.received == std::vector<Bytes>{container(1, 0x1009, 3, words({0x10, 0x20}))});
        }
        // To the console.
        World w;
        w.configure();
        w.console.on_transfer = [&](const Bytes& t) {
            if (rd16(t, 4) == 2)
                w.console.send(container(3, 0x2001, 4));
        };
        w.begin(0x100C, 4, &data);
        w.run(200 * kMs);
        CHECK(w.result && w.console.received.size() == 2 && w.console.out_transfer.empty());
        CHECK(w.console.received[0] == container(1, 0x100C, 4));
        CHECK(w.console.received[1] == container(2, 0x100C, 4, data));
    }
}

void event() {
    World w;
    w.configure();
    w.console.event(container(4, 0xC108, 9, words({1, 2, 3})));
    w.run(kMs);
    CHECK(w.program.events.size() == 1 && w.quiet());
    CHECK(w.program.events[0].code == 0xC108 && w.program.events[0].transaction == 9);
    CHECK((w.program.events[0].parameters == std::vector<std::uint32_t>{1, 2, 3}));
    // In the middle of a transaction.
    const Bytes data = pattern(5000);
    w.console.on_transfer = [&](const Bytes&) {
        w.console.send(container(2, 0x1009, 1, data));
        w.console.event(container(4, 0x4002, 0));
        w.console.send(container(3, 0x2001, 1));
    };
    w.begin(0x1009, 1);
    w.run(10 * kMs);
    CHECK(w.result && w.result->data == data && w.program.events.size() == 2);
    CHECK(w.program.events[1].code == 0x4002 && w.program.events[1].parameters.empty());
}

void stall() {
    // The console gives up data it is being sent; it is busy for a while, then says so.
    {
        World w;
        w.configure();
        w.console.halt_out_after = 3;
        w.console.status_code = 0x201F;
        w.console.status_params = {kOut};
        w.console.busy_answers = 3;
        const Bytes data = pattern(5000);
        w.begin(0x100C, 6, &data);
        w.run(50 * kMs);
        CHECK(w.result && w.result->response.code == 0x201F && w.result->response.transaction == 6);
        CHECK(w.console.cleared == std::vector<unsigned>{0x02} && !w.console.out_halted && w.quiet());
        CHECK(w.console.setups.back()[0] == 0xA1 && w.console.setups.back()[1] == 0x67);
        CHECK(w.logged("halted"));
        // The next transaction goes through.
        w.console.halt_out_after = -1;
        w.console.busy_answers = 0;
        answer_commands(w.console, data);
        w.begin(0x1009, 7);
        w.run(10 * kMs);
        CHECK(w.result && w.result->data == data);
    }
    // Data it was sending, given up.
    {
        World w;
        w.configure();
        w.console.status_code = 0x201F;
        w.console.on_transfer = [&](const Bytes&) { w.console.packet(container(2, 0x1009, 1, pattern(500), 5000)); };
        w.begin(0x1009, 1);
        w.run(5 * kMs);
        w.console.in_halted = true;
        w.console.changed();
        w.run(10 * kMs);
        CHECK(w.result && w.result->response.code == 0x201F && w.result->data.empty());
        CHECK(w.console.cleared == std::vector<unsigned>{0x81} && w.quiet());
    }
    // An answer while the data is still going out, without a halt.
    {
        World w;
        w.configure();
        w.console.on_transfer = [&](const Bytes& t) {
            if (rd16(t, 4) == 1) {
                w.console.hold_out = true;
                w.console.send(container(3, 0x200C, 2));
            }
        };
        const Bytes data = pattern(2000);
        w.begin(0x100C, 2, &data);
        w.run(10 * kMs);
        CHECK(w.result && w.result->response.code == 0x200C && w.logged("before taking all") && w.quiet());
    }
}

void malformed() {
    using Send = std::function<void(Console&)>;
    const Bytes ok = container(3, 0x2001, 1);
    const std::vector<Send> bad = {
        [](Console& c) { c.packet(Bytes(8, 0)); },
        [](Console& c) { c.packet(container(1, 0x2001, 1)); },
        [](Console& c) { c.packet(container(3, 0x2001, 1, {}, 16)); },
        [](Console& c) { c.packet(container(3, 0x2001, 1, Bytes(3, 0))); },
        [](Console& c) { c.packet(container(3, 0x2001, 1, Bytes(24, 0))); },
        [](Console& c) { c.packet(container(2, 0x1008, 1, Bytes(4, 0))); },
        [](Console& c) { c.packet(container(2, 0x1009, 2, Bytes(4, 0))); },
        [](Console& c) { c.packet(container(2, 0x1009, 1, {}, 8)); },
        [](Console& c) { c.packet(container(2, 0x1009, 1, Bytes(40, 0), 20)); },
        [ok](Console& c) {  // no empty packet
            c.send(container(2, 0x1009, 1, pattern(500)), false);
            c.packet(ok);
        },
        [ok](Console& c) {  // cut short, and then "OK"
            c.send(container(2, 0x1009, 1, pattern(600), 9000));
            c.packet(ok);
        },
        [](Console& c) { c.packet(Bytes(600, 0)); },
        [](Console& c) {  // a second data container
            c.packet(container(2, 0x1009, 1, Bytes(4, 0)));
            c.packet(container(2, 0x1009, 1, Bytes(4, 0)));
        },
        [](Console& c) { c.event(container(3, 0x4002, 0)); },
        [](Console& c) { c.event(Bytes(4, 0)); },
    };
    for (const Send& send : bad) {
        World w;
        w.configure();
        w.console.on_transfer = [&](const Bytes&) { send(w.console); };
        MtpLink* link = w.program.link;
        w.begin(0x1009, 1);
        w.run(20 * kMs);
        CHECK(!w.result && w.program.detaches == 1 && w.logged("MTP stopped") && w.quiet());
        // Nothing more goes over the pipes.
        const int calls = w.console.calls;
        link->transact({0x1001, 2, {}}, nullptr, [](MtpLink::Result) { throw TestFailure("done on a dead pipe"); });
        w.console.changed();
        w.run(20 * kMs);
        CHECK(w.console.calls == calls && w.quiet());
        w.console.plug(false);
        w.run(kMs);
        CHECK(w.program.detaches == 1);
        w.console.on_transfer = nullptr;
        w.configure();
    }
    // Not faults: an empty packet that ends a transfer nobody began, the late answer to an
    // earlier transaction, and data cut short before an error.
    World w;
    w.configure();
    w.console.on_transfer = [&](const Bytes&) {
        w.console.packet({});
        w.console.send(container(3, 0x2001, 0));
        w.console.send(container(2, 0x1009, 1, pattern(600), 9000));
        w.console.send(container(3, 0x2007, 1));
    };
    w.begin(0x1009, 1);
    w.run(20 * kMs);
    CHECK(w.result && w.result->response.code == 0x2007 && w.result->data == pattern(600));
    CHECK(w.program.detaches == 0 && w.logged("late response"));
}

void repeatable() {
    Picoseconds first = 0;
    int calls = 0;
    for (int run = 0; run < 2; run++) {
        World w;
        w.console.plug(true);
        w.run(200 * kMs);
        full_use(w);
        if (run == 0) {
            first = w.done_at;
            calls = w.console.calls;
        } else {
            CHECK(w.done_at == first && w.console.calls == calls);
        }
    }
    // 100 MB of the machine's memory takes its time at about 10 us a packet, and no longer.
    World w;
    w.configure();
    const Bytes data = pattern(100u << 20);
    w.console.on_transfer = [&](const Bytes& t) {
        if (rd16(t, 4) == 1) {
            w.console.send(container(2, 0x1009, 1, data));
            w.console.send(container(3, 0x2001, 1));
        }
    };
    const Picoseconds start = w.scheduler.now();
    w.begin(0x1009, 1);
    w.run(10'000 * kMs);
    CHECK(w.result && w.result->data == data);
    const Picoseconds packets = (data.size() + 12) / 512 + 2;
    CHECK(w.done_at - start >= packets * 10 * kUs && w.done_at - start <= (packets + 4) * 10 * kUs);
}

}  // namespace

void register_usb_host_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["usb_host_enumerates"] = enumerates;
    tests["usb_host_nak"] = nak;
    tests["usb_host_packets_take_time"] = packets_take_time;
    tests["usb_host_stranger"] = stranger;
    tests["usb_host_unplug"] = unplug;
    tests["usb_host_frames"] = frames;
    tests["mtp_pipe_split"] = split;
    tests["mtp_pipe_event"] = event;
    tests["mtp_pipe_stall"] = stall;
    tests["mtp_pipe_malformed"] = malformed;
    tests["mtp_pipe_repeatable"] = repeatable;
}
