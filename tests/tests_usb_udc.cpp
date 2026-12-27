// The USB device controller (docs/hardware/usb.md). The test plays the ARM's driver,
// register by register in the real driver's order, and the host at the end of the cable.
// The descriptors are made up.
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "hw/usb/udc.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

using Answer = UsbLink::Answer;
constexpr Addr kRam = 0x40000000, kDescriptors = kRam, kBuffers = kRam + 0x10000;
constexpr Addr status_of(unsigned n) { return 0x234 + 0x10 * n; }
constexpr Addr size_of(unsigned n) { return 0x230 + 0x10 * n; }
constexpr Addr dma(unsigned n) { return 0x500 + 0x100 * (n - 1); }  // 0x400 for endpoint 0
constexpr Addr dma_at(unsigned n, Addr reg) { return 0x400 + 0x100 * n + reg; }
constexpr std::uint32_t kMask = 0xD800;  // what the driver masks: ZLP, SOF, endpoints, NAK

Bytes pattern(std::size_t size, unsigned seed = 1) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + seed);
    return out;
}

const Bytes kDevice = {18, 1, 0, 2, 0, 0, 0, 64, 0x4C, 0x05, 0xE4, 0x04, 0, 1, 1, 2, 3, 1};
Bytes config_descriptor() {
    Bytes d = {9, 2, 39, 0, 1, 1, 0, 0xC0, 0, 9, 4, 0, 0, 3, 6, 1, 1, 0};
    for (const Bytes& e :
         {Bytes{7, 5, 0x81, 2, 0, 2, 0}, Bytes{7, 5, 0x02, 2, 0, 2, 0}, Bytes{7, 5, 0x83, 3, 28, 0, 6}})
        d.insert(d.end(), e.begin(), e.end());
    return d;
}

struct Rig {
    Diagnostics diag;
    Bus bus;
    std::shared_ptr<Udc> udc;
    bool line = false, dma_line = false;
    unsigned changes = 0;

    // The driver's state.
    Bytes reply;  // endpoint 0: what is still to be written
    bool replying = false;
    Bytes received;  // endpoint 0: a data stage from the host
    std::array<std::uint32_t, 4> packet{};
    unsigned request = 0, setups = 0, statuses = 0, frames_seen = 0, resets = 0;
    std::uint32_t mask = kMask;
    bool configured = false, high_speed = false;

    Rig() {
        bus.map_ram(kRam, std::make_shared<Ram>(0x20000), 0, 0x20000, "ram");
        udc = std::make_shared<Udc>(bus, diag);
        udc->on_interrupt = [this](bool level) { line = level; };
        udc->on_dma_interrupt = [this](bool level) { dma_line = level; };
        udc->on_change = [this] { changes++; };
    }
    std::uint32_t r(Addr at) { return udc->read(at, 4); }
    void w(Addr at, std::uint32_t v) { udc->write(at, 4, v); }
    void command(unsigned n, unsigned code) { w(0x20C, n << 4 | code); }

    // Before a cable: the registers as the driver sets them up once the PHY is ready.
    void start() {
        w(0x02C, 0);
        w(0x030, 0);
        w(0x010, 0xFFFFFFFE);
        w(0x014, 1);
        w(0x028, 0x380000);
        w(0x220, mask | 0x10);
        w(size_of(0), 64);
        command(0, 0xA);
    }
    void open(unsigned n, bool to_host, unsigned type, unsigned size) {
        const std::uint32_t config = (n ? 0xC000u : 0) | (n ? type << 2 : 0) | (to_host ? 0x80u : 0);
        w(status_of(n), config);
        w(size_of(n), size);
        w(dma_at(n, 0), size);
        command(n, 7);
        CHECK(r(status_of(n)) & 0x100);
        command(n, 3);
        CHECK(!(r(status_of(n)) & 0xF00));
        w(dma_at(n, 0x10), 0x10000);
    }

    // One packet's worth of the reply into the FIFO.
    void feed() {
        CHECK(!(r(0x038) & 2) && r(0x238) == 0);
        const std::size_t chunk = std::min<std::size_t>(reply.size(), 64);
        std::size_t i = 0;
        for (; i + 2 <= chunk; i += 2)
            w(0x23C, reply[i] | reply[i + 1] << 8);
        if (i < chunk)
            udc->write(0x23C, 1, reply[i]);
        const bool last = reply.size() < 64;
        reply.erase(reply.begin(), reply.begin() + static_cast<std::ptrdiff_t>(chunk));
        if (last)
            command(0, 0xC);
    }
    void answer(const Bytes& data) {
        const std::size_t asked = packet[3];
        reply.assign(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(std::min(data.size(), asked)));
        replying = true;
        feed();
    }
    void stall() {
        command(0, 4);
        CHECK((r(status_of(0)) & 0xE00) == 0x600);
    }
    static bool immediate(unsigned request) {
        return request == 1 || request == 3 || request == 5 || request == 9 || request == 11;
    }

    void handle_setup() {
        const unsigned type = packet[0] & 0xFF, value = packet[1];
        replying = false;
        reply.clear();
        received.clear();
        if (type == 0x80 && request == 6 && value >> 8 == 1)
            answer(kDevice);
        else if (type == 0x80 && request == 6 && value >> 8 == 2)
            answer(config_descriptor());
        else if (type == 0x80 && request == 6 && value >> 8 == 3)
            answer(pattern(value & 0xFF));
        else if (type == 0 && request == 5)
            w(0x200, (value & 0x7F) | 0x200);
        else if (type == 0 && request == 9 && value == 1) {
            w(0x200, (r(0x200) & 0x7F) | 0x400);
            open(1, true, 2, 512);
            open(2, false, 2, 512);
            open(3, true, 3, 28);
            configured = true;
        } else if (type == 0x02 && request == 1) {  // clear halt
            command(packet[2] & 0xF, 3);
        } else if ((type & 0x60) == 0x20) {
            // A class request: a read is answered, data of a write comes through the FIFO.
            if (type & 0x80)
                answer(pattern(packet[3], 9));
        } else
            stall();
    }

    // The controller's interrupt handler.
    void isr() {
        for (int i = 0; line; i++) {
            CHECK(i < 20);
            const std::uint32_t e = r(0x024);
            if (e & 0x80)
                w(0x220, mask | 0x80);
            if (e & 0x20) {
                w(0x220, mask | 0x20);
                if (r(0x238) && !replying) {  // a data stage from the host
                    while (const std::uint32_t count = r(0x238)) {
                        const std::uint32_t v = r(0x23C);
                        received.push_back(static_cast<std::uint8_t>(v));
                        if (count > 1)
                            received.push_back(static_cast<std::uint8_t>(v >> 8));
                    }
                } else if (replying && !reply.empty())
                    feed();
                else
                    replying = false;
            }
            if (e & 0x01) {
                setups++;
                w(0x220, mask | 1);
                for (unsigned k = 0; k < 4; k++)
                    packet[k] = r(0x210 + 4 * k);
                request = packet[0] >> 8;
                command(0, 0xB);
                handle_setup();
                if (immediate(request))
                    command(0, 1);
            }
            if (e & 0x02) {
                w(0x220, mask | 2);
                if (r(0x238) == 0 && !immediate(request))
                    command(0, 1);
            }
            if (e & 0x04) {
                statuses++;
                w(0x220, mask | 4);
            }
            if (e & 0x10) {
                frames_seen++;
                mask |= 0x1000;
                w(0x220, mask | 0x10);
            }
            if (e & 0x10000) {
                resets++;
                w(0x024, 0x10000);
                configured = false;
            }
            if (e & 0x20000) {
                w(0x024, 0x20000);
                high_speed = (r(0x200) & 0x3000) == 0x2000;
                w(0x228, 0xFF);
            }
        }
    }

    // ---- the host. After a NAK it tries again only if the device called on_change.
    Answer retried(const std::function<Answer()>& send) {
        for (int i = 0; i < 20; i++) {
            const unsigned before = changes;
            const Answer a = send();
            isr();
            if (a != Answer::Nak)
                return a;
            CHECK(changes != before);
        }
        CHECK(!"the device never stops saying NAK");
        return Answer::Nak;
    }
    static std::array<std::uint8_t, 8> packet_of(unsigned type, unsigned req, unsigned value, unsigned index,
                                                 unsigned length) {
        return {static_cast<std::uint8_t>(type),   static_cast<std::uint8_t>(req),
                static_cast<std::uint8_t>(value),  static_cast<std::uint8_t>(value >> 8),
                static_cast<std::uint8_t>(index),  static_cast<std::uint8_t>(index >> 8),
                static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8)};
    }
    Answer send_setup(unsigned type, unsigned req, unsigned value, unsigned index, unsigned length) {
        const Answer a = udc->setup(packet_of(type, req, value, index, length));
        isr();
        return a;
    }
    // A control read; Stall if the device refuses.
    Answer control_in(unsigned type, unsigned req, unsigned value, unsigned index, unsigned length, Bytes& data) {
        data.clear();
        CHECK(send_setup(type, req, value, index, length) == Answer::Ack);
        while (data.size() < length) {
            Bytes part;
            const Answer a = retried([&] { return udc->in(0, part); });
            if (a != Answer::Ack)
                return a;
            data.insert(data.end(), part.begin(), part.end());
            if (part.size() < 64)
                break;
        }
        return retried([&] { return udc->out(0, {}); });
    }
    Answer control_out(unsigned type, unsigned req, unsigned value, unsigned index, const Bytes& data = {}) {
        CHECK(send_setup(type, req, value, index, static_cast<unsigned>(data.size())) == Answer::Ack);
        for (std::size_t at = 0; at < data.size(); at += 64) {
            const std::size_t n = std::min<std::size_t>(64, data.size() - at);
            const Answer a = retried([&] { return udc->out(0, ByteSpan(data).subspan(at, n)); });
            if (a != Answer::Ack)
                return a;
        }
        Bytes part;
        const Answer a = retried([&] { return udc->in(0, part); });
        CHECK(part.empty());
        return a;
    }

    void plug() {
        start();
        open(0, false, 0, 64);
        udc->set_cable(true);
        CHECK(udc->pulled_up());
        udc->begin_bus_reset();
        isr();
        udc->end_bus_reset();
        isr();
    }
    void enumerate() {
        plug();
        CHECK(control_out(0, 5, 7, 0) == Answer::Ack);
        CHECK(control_out(0, 9, 1, 0) == Answer::Ack);
        CHECK(configured);
    }

    // ---- DMA, as the driver builds it
    void descriptor(unsigned slot, std::uint32_t control, Addr buffer, std::uint32_t size, std::uint32_t next) {
        const Addr at = kDescriptors + 16 * slot;
        Bytes raw(16);
        wr32(raw, 0, control);
        wr32(raw, 4, buffer);
        wr32(raw, 8, size);
        wr32(raw, 12, next);
        CHECK(bus.write_block(at, raw));
    }
    std::uint32_t control_word(unsigned slot) {
        Bytes raw(4);
        CHECK(bus.read_block(kDescriptors + 16 * slot, raw));
        return rd32(raw, 0);
    }
    void kick(unsigned n, unsigned slot) {
        w(dma(n) + 0x18, kDescriptors + 16 * slot);
        w(dma(n) + 0x08, 1);
    }
    // An IN transfer as the driver builds it: with `empty`, a second descriptor when the
    // size is a multiple of the packet.
    void send(const Bytes& data, bool empty) {
        CHECK(bus.write_block(kBuffers, data));
        if (empty && data.size() % 512 == 0 && !data.empty()) {
            descriptor(0, 0x20, kBuffers, static_cast<std::uint32_t>(data.size()), kDescriptors + 16);
            descriptor(1, 0x2C, 0, 0, 0xFFFFFFFF);
        } else
            descriptor(0, 0x2C, kBuffers, static_cast<std::uint32_t>(data.size()), 0xFFFFFFFF);
        kick(1, 0);
    }
    void receive(std::uint32_t size) {
        descriptor(2, 0x0D, kBuffers + 0x8000, size, 0xFFFFFFFF);
        kick(2, 2);
    }
    // The DMA's interrupt handler: which bits endpoint n had.
    std::uint32_t took(unsigned n) {
        CHECK(dma_line && (r(0x004) >> n & 1));
        const std::uint32_t bits = r(dma(n) + 0x0C);
        w(dma(n) + 0x0C, bits);
        CHECK(!dma_line && !r(0x004));
        return bits;
    }
    Bytes memory(Addr at, std::size_t size) {
        Bytes out(size);
        CHECK(bus.read_block(at, out));
        return out;
    }
};

void unknown_stops() {
    Rig rig;
    for (const Addr at : {0x000u, 0x008u, 0x03Cu, 0x20Cu, 0x22Cu, 0x23Cu + 0x10, 0x2B0u, 0x408u, 0x514u, 0xC00u})
        CHECK(throws<UnmappedOffset>([&] { rig.r(at); }));
    for (const Addr at : {0x004u, 0x038u, 0x204u, 0x210u, 0x238u, 0x23Cu + 0x10, 0x408u, 0x504u, 0x528u})
        CHECK(throws<UnmappedOffset>([&] { rig.w(at, 0); }));
    CHECK(throws<UnmappedOffset>([&] { rig.udc->read(0x200, 2); }));
    CHECK(!rig.diag.stopped());
    const auto stops = [](const std::function<void(Rig&)>& act) {
        Rig one;
        act(one);
        return one.diag.stopped();
    };
    CHECK(stops([](Rig& x) { x.command(0, 6); }));
    CHECK(stops([](Rig& x) { x.command(0, 0xF); }));
    CHECK(stops([](Rig& x) { x.command(1, 0xC); }));
    CHECK(stops([](Rig& x) { x.command(8, 3); }));
    CHECK(stops([](Rig& x) { x.w(status_of(1), 0x100); }));
    CHECK(stops([](Rig& x) { x.w(0x510, 0x20000); }));
    CHECK(stops([](Rig& x) { x.w(0x508, 3); }));
    CHECK(stops([](Rig& x) { x.w(0x508, 1); }));  // not configured
    CHECK(stops([](Rig& x) { x.w(0x034, 1); }));
    CHECK(stops([](Rig& x) { x.w(0x208, 4); }));
    CHECK(stops([](Rig& x) { x.r(0x23C); }));
    // Descriptors: an isochronous one, a chain towards the device, too much for the buffer.
    for (const std::uint32_t control : {0x3Cu, 0x30u, 0x0Du}) {
        CHECK(stops([control](Rig& x) {
            x.enumerate();
            x.descriptor(0, control, kBuffers, 512, 0xFFFFFFFF);
            x.kick(1, 0);
            Bytes part;
            x.udc->in(1, part);
        }));
    }
    for (const std::uint32_t control : {0x1Du, 0x2Cu}) {
        CHECK(stops([control](Rig& x) {
            x.enumerate();
            x.descriptor(2, control, kBuffers, 512, 0xFFFFFFFF);
            x.kick(2, 2);
            x.udc->out(2, pattern(12));
        }));
    }
    CHECK(stops([](Rig& x) {
        x.enumerate();
        x.receive(8);
        x.udc->out(2, pattern(12));
    }));
}

void commands() {
    Rig rig;
    rig.start();
    CHECK((rig.r(status_of(1)) & 0xE00) == 0xE00);
    rig.open(1, true, 2, 512);
    CHECK(rig.r(status_of(1)) == 0xC088);  // FIFO side, bulk, IN, ready
    rig.command(1, 4);
    CHECK((rig.r(status_of(1)) & 0xE00) == 0x600);
    rig.command(1, 5);
    CHECK((rig.r(status_of(1)) & 0xE00) == 0xE00);
    rig.command(1, 7);
    CHECK(rig.r(status_of(1)) & 0x100);
    rig.command(1, 8);
    CHECK(!(rig.r(status_of(1)) & 0x100));
    rig.command(1, 7);
    rig.command(1, 3);
    CHECK(!(rig.r(status_of(1)) & 0x1F00));
    for (unsigned n = 2; n < 8; n++)
        rig.command(n, 3);
    rig.command(0, 9);
    for (unsigned n = 1; n < 8; n++)
        CHECK((rig.r(status_of(n)) & 0xE00) == 0xE00);
    CHECK(!(rig.r(status_of(0)) & 0xE00));
    rig.command(1, 0xD);
    CHECK(rig.r(0x248) == 0 && !(rig.r(0x240) & 0x9000));
    // The pull-up is the device's wish; the cable decides whether anyone sees it.
    CHECK(!rig.udc->pulled_up());
    const unsigned before = rig.changes;
    rig.udc->set_cable(true);
    CHECK(rig.udc->pulled_up() && rig.changes == before + 1);
    CHECK(!rig.diag.stopped());
}

void enumerates() {
    Rig rig;
    rig.udc->set_cable(true);
    CHECK(!rig.udc->pulled_up());
    CHECK(rig.udc->setup(Rig::packet_of(0x80, 6, 0x100, 0, 18)) == Answer::Stall);  // no bus reset yet
    const unsigned before = rig.changes;
    rig.start();
    CHECK(rig.udc->pulled_up() && rig.changes > before);
    rig.open(0, false, 0, 64);
    rig.udc->begin_bus_reset();
    CHECK(rig.line);
    rig.isr();
    CHECK(rig.resets == 1 && !rig.udc->wants_frames());
    rig.udc->end_bus_reset();
    rig.isr();
    // The driver masks start of frame from the beginning: nobody listens.
    CHECK(rig.high_speed && !rig.udc->wants_frames());
    rig.udc->start_of_frame(0x122);
    CHECK(!rig.line && rig.r(0x204) == 0 && !(rig.r(0x024) & 0x10));
    // After a resume it unmasks it, takes one, and masks it again.
    const unsigned listened = rig.changes;
    rig.mask &= ~0x1000u;
    rig.w(0x220, rig.mask);
    CHECK(rig.udc->wants_frames() && rig.changes > listened);
    rig.udc->start_of_frame(0x123);
    CHECK(rig.line && rig.r(0x204) == 0x123);
    const unsigned masked = rig.changes;
    rig.isr();
    CHECK(rig.frames_seen == 1 && !rig.udc->wants_frames() && rig.changes > masked);
    rig.udc->start_of_frame(0x124);
    CHECK(!rig.line);

    Bytes data;
    CHECK(rig.control_in(0x80, 6, 0x100, 0, 64, data) == Answer::Ack && data == kDevice);
    CHECK(rig.statuses == 1);
    CHECK(rig.control_out(0, 5, 7, 0) == Answer::Ack);
    CHECK((rig.r(0x200) & 0x7F) == 7 && (rig.r(0x200) & 0x700) == 0x200);
    CHECK(rig.control_in(0x80, 6, 0x200, 0, 9, data) == Answer::Ack && data.size() == 9);
    CHECK(rig.control_in(0x80, 6, 0x200, 0, 255, data) == Answer::Ack && data == config_descriptor());
    // Several packets, an odd last byte, and all of a 64-byte one.
    CHECK(rig.control_in(0x80, 6, 0x300 | 201, 0, 255, data) == Answer::Ack && data == pattern(201));
    CHECK(rig.control_in(0x80, 6, 0x300 | 64, 0, 64, data) == Answer::Ack && data == pattern(64));
    CHECK(rig.control_out(0, 9, 1, 0) == Answer::Ack && rig.configured);
    CHECK((rig.r(0x200) & 0x700) == 0x400);
    // A class request with data towards the device, and one that is read.
    CHECK(rig.control_out(0x21, 0x64, 0, 0, pattern(70, 3)) == Answer::Ack && rig.received == pattern(70, 3));
    CHECK(rig.control_in(0xA1, 0x67, 0, 0, 4, data) == Answer::Ack && data == pattern(4, 9));
    // A request the driver refuses.
    CHECK(rig.control_in(0x80, 0x33, 0, 0, 2, data) == Answer::Stall);
    CHECK(rig.control_in(0x80, 6, 0x100, 0, 18, data) == Answer::Ack && data == kDevice);
    CHECK(!rig.line && !rig.diag.stopped());
}

void bulk_in() {
    Rig rig;
    rig.enumerate();
    Bytes part;
    CHECK(rig.udc->in(1, part) == Answer::Nak);
    const unsigned before = rig.changes;
    const Bytes data = pattern(1100);
    rig.send(data, true);
    CHECK(rig.changes > before);
    Bytes got;
    for (const std::size_t size : {512u, 512u, 76u}) {
        CHECK(!rig.dma_line);
        CHECK(rig.udc->in(1, part) == Answer::Ack && part.size() == size);
        got.insert(got.end(), part.begin(), part.end());
    }
    CHECK(got == data && rig.took(1) == 1 && rig.r(0x528) == 1100);
    CHECK(rig.udc->in(1, part) == Answer::Nak);
    // An exact multiple with the empty packet after it, and one without.
    for (const bool empty : {true, false}) {
        rig.send(pattern(1024, 5), empty);
        CHECK(rig.udc->in(1, part) == Answer::Ack && part.size() == 512 && !rig.dma_line);
        CHECK(rig.udc->in(1, part) == Answer::Ack && part.size() == 512);
        if (empty) {
            CHECK(!rig.dma_line);
            CHECK(rig.udc->in(1, part) == Answer::Ack && part.empty());
        }
        CHECK(rig.took(1) == 1 && rig.r(0x528) == 1024);
        CHECK(rig.udc->in(1, part) == Answer::Nak);
    }
    rig.send({}, true);
    CHECK(rig.udc->in(1, part) == Answer::Ack && part.empty() && rig.took(1) == 1);
    // The interrupt endpoint, with packets of its own size.
    CHECK(rig.bus.write_block(kBuffers, pattern(24, 8)));
    rig.descriptor(0, 0x2C, kBuffers, 24, 0xFFFFFFFF);
    rig.kick(3, 0);
    CHECK(rig.udc->in(3, part) == Answer::Ack && part == pattern(24, 8) && rig.took(3) == 1);
    CHECK(!rig.diag.stopped());
}

void bulk_out() {
    Rig rig;
    rig.enumerate();
    const Addr at = kBuffers + 0x8000;
    CHECK(rig.udc->out(2, pattern(12)) == Answer::Nak);
    // A short packet ends a transfer, and is not marked.
    const unsigned before = rig.changes;
    rig.receive(512);
    CHECK(rig.changes > before);
    CHECK(rig.udc->out(2, pattern(12)) == Answer::Ack);
    CHECK(rig.took(2) == 5 && rig.r(0x628) == 12 && rig.memory(at, 12) == pattern(12) && rig.control_word(2) == 0x0D);
    CHECK(rig.udc->out(2, pattern(12)) == Answer::Nak);
    // A buffer filled exactly is done; the empty packet waits for the next transfer.
    rig.receive(1024);
    CHECK(rig.udc->out(2, pattern(512, 2)) == Answer::Ack && !rig.dma_line);
    CHECK(rig.udc->out(2, pattern(512, 3)) == Answer::Ack);
    CHECK(rig.took(2) == 1 && rig.r(0x628) == 1024 && rig.memory(at + 512, 512) == pattern(512, 3));
    CHECK(rig.udc->out(2, {}) == Answer::Nak);
    rig.receive(1024);
    CHECK(rig.udc->out(2, {}) == Answer::Ack);
    CHECK(rig.took(2) == 5 && rig.r(0x628) == 0 && rig.control_word(2) == 0x0D);
    // Data that an empty packet ends is marked.
    rig.receive(4096);
    CHECK(rig.udc->out(2, pattern(512)) == Answer::Ack);
    CHECK(rig.udc->out(2, pattern(512)) == Answer::Ack);
    CHECK(rig.udc->out(2, {}) == Answer::Ack);
    CHECK(rig.took(2) == 5 && rig.r(0x628) == 1024 && rig.control_word(2) == 0x4000D);
    CHECK(!rig.diag.stopped());
}

void stall_and_reset() {
    Rig rig;
    rig.enumerate();
    Bytes part;
    rig.send(pattern(600), false);
    CHECK(rig.udc->in(1, part) == Answer::Ack);
    CHECK((rig.r(status_of(1)) & 0x3000) == 0x1000);
    // The driver halts: it takes the DMA back first.
    rig.w(dma(1) + 0x08, 2);
    CHECK(rig.r(dma(1) + 0x08) == 2 && rig.r(dma(1) + 0x04) == 0);
    rig.w(dma(1) + 0x08, 0);
    rig.command(1, 0xD);
    rig.command(1, 4);
    CHECK(rig.udc->in(1, part) == Answer::Stall);
    rig.command(2, 4);
    CHECK(rig.udc->out(2, pattern(4)) == Answer::Stall);
    // The host clears the halt: ready again, at DATA0, with nothing queued.
    const unsigned before = rig.changes;
    CHECK(rig.control_out(0x02, 1, 0, 0x81) == Answer::Ack);
    CHECK(rig.changes > before && !(rig.r(status_of(1)) & 0x3E00));
    CHECK(rig.udc->in(1, part) == Answer::Nak);
    rig.send(pattern(8), false);
    CHECK(rig.udc->in(1, part) == Answer::Ack && part == pattern(8));
    // A SETUP ends a stall of endpoint 0.
    CHECK(rig.control_in(0x80, 0x33, 0, 0, 2, part) == Answer::Stall);
    CHECK(rig.udc->out(0, {}) == Answer::Stall);
    CHECK(rig.control_in(0x80, 6, 0x100, 0, 18, part) == Answer::Ack);
    // A bus reset: address 0, high speed, the endpoints gone until configured again.
    rig.udc->begin_bus_reset();
    rig.isr();
    CHECK(rig.udc->setup(Rig::packet_of(0x80, 6, 0x100, 0, 18)) == Answer::Stall);
    rig.udc->end_bus_reset();
    rig.isr();
    CHECK(rig.resets == 2 && (rig.r(0x200) & 0x7F) == 0 && (rig.r(0x200) & 0x3000) == 0x2000);
    CHECK((rig.r(status_of(1)) & 0xE00) == 0xE00);
    CHECK(rig.control_out(0, 9, 1, 0) == Answer::Ack && !(rig.r(status_of(1)) & 0x3E00));
    // The unit's reset drops the pull-up and the lines.
    rig.send(pattern(8), false);
    CHECK(rig.udc->in(1, part) == Answer::Ack && rig.dma_line);
    const unsigned pulled = rig.changes;
    rig.udc->reset();
    CHECK(!rig.udc->pulled_up() && !rig.line && !rig.dma_line && rig.changes == pulled + 1);
    CHECK(rig.r(0x200) == 0 && rig.r(0x004) == 0 && !rig.diag.stopped());
}

void unplug() {
    for (int phase = 0; phase < 4; phase++) {
        Rig rig;
        Bytes part;
        if (phase == 0) {  // before the bus reset
            rig.start();
            rig.udc->set_cable(true);
        } else if (phase == 1) {  // in a control read
            rig.plug();
            CHECK(rig.send_setup(0x80, 6, 0x300 | 200, 0, 255) == Answer::Ack);
        } else {
            rig.enumerate();
            if (phase == 2) {  // in the middle of a transfer, each way
                rig.send(pattern(2048), false);
                CHECK(rig.udc->in(1, part) == Answer::Ack);
            } else {
                rig.receive(2048);
                CHECK(rig.udc->out(2, pattern(512)) == Answer::Ack);
            }
        }
        const unsigned before = rig.changes;
        rig.udc->set_cable(false);
        CHECK(!rig.udc->pulled_up() && !rig.udc->wants_frames() && rig.changes == before + 1);
        CHECK(!rig.line && rig.r(0x024) == 0 && rig.r(0x200) >> 12 == 0 && rig.r(0x238) == 0);
        CHECK(rig.udc->setup(Rig::packet_of(0x80, 6, 0x100, 0, 18)) == Answer::Stall);
        CHECK(rig.udc->in(0, part) == Answer::Nak && rig.udc->in(1, part) == Answer::Nak);
        CHECK(rig.udc->out(2, {}) == Answer::Nak);
        rig.udc->begin_bus_reset();
        rig.udc->end_bus_reset();
        CHECK(!rig.line);
        // The driver acknowledges whatever it had read, takes the DMA back and resets
        // the unit; then the cable can go in again.
        rig.w(0x024, 0x70027);
        rig.w(dma(1) + 0x08, 2);
        rig.w(dma(2) + 0x08, 2);
        rig.udc->reset();
        rig.mask = kMask;
        rig.enumerate();
        CHECK(rig.udc->in(1, part) == Answer::Nak && !rig.diag.stopped());
    }
}

}  // namespace

void register_usb_udc_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["udc_unknown_stops"] = unknown_stops;
    tests["udc_commands"] = commands;
    tests["udc_enumerates"] = enumerates;
    tests["udc_bulk_in"] = bulk_in;
    tests["udc_bulk_out"] = bulk_out;
    tests["udc_stall_and_reset"] = stall_and_reset;
    tests["udc_unplug"] = unplug;
}
