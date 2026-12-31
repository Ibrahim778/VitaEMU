// The network's adapter in the whole console: in and out of the connector, and what it leaves behind.
#include <stdexcept>
#include <vector>

#include "hw/usb/net_link.h"
#include "machine/vita_machine.h"
#include "test_util.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kMs = 1'000'000'000;
constexpr Addr kPort = armmap::usb_host[2];
constexpr std::uint32_t kThere = 1, kChanged = 2, kEnabled = 4;
constexpr NetAdapter::Mac kMac = {2, 1, 2, 3, 4, 5};

struct FakeNetwork : NetLink {
    unsigned ins = 0, outs = 0;
    Scheduler* scheduler = nullptr;
    Turn turn;
    void attached(Scheduler& s, Turn t) override {
        ins++;
        scheduler = &s;
        turn = std::move(t);
    }
    void detached() override {
        outs++;
        scheduler->now();
        scheduler = nullptr;
    }  // the clock is still there
    void send(ByteSpan /*frame*/) override {}
};

struct Rig {
    FakeNetwork network;
    std::unique_ptr<VitaMachine> m = std::make_unique<VitaMachine>(MachineOptions{.dram_bytes = 0x100000});
    explicit Rig(NetAdapter::Kind kind = NetAdapter::Kind::Smsc, bool through_hub = false) {
        m->attach_network(network, kMac, through_hub, kind);
        put(armmap::pervasive + 0x1090 + 8, 0);  // out of reset
        put(kPort + 0x10, 1);                    // it runs, has the port, and the port has power
        put(kPort + 0x50, 1);
        put(kPort + 0x54, 0x1000);
    }
    void put(Addr at, std::uint32_t value) const { CHECK(m->arm_bus.write(at, 4, value)); }
    std::uint32_t port() const {
        std::uint32_t v = 0;
        CHECK(m->arm_bus.read(kPort + 0x54, 4, v));
        return v;
    }
    // The vendor and the product, asked for as the host controller does: one queue head, a SETUP and an IN.
    std::uint32_t who() const {
        constexpr Addr kHead = armmap::dram + 0x1000;
        constexpr Addr kFirst = kHead + 0x80;
        constexpr Addr kSecond = kHead + 0xC0;
        constexpr Addr kLast = kHead + 0x100;
        constexpr Addr kAsked = kHead + 0x200;
        constexpr Addr kData = kHead + 0x300;
        const auto transfer = [&](Addr at, Addr next, std::uint32_t token, Addr buffer) {
            put(at, next);
            put(at + 4, 1);
            put(at + 8, token);
            put(at + 12, buffer);
            for (unsigned i = 1; i < 5; i++)
                put(at + 12 + 4 * i, 0);
        };
        put(kAsked, 0x01000680);
        put(kAsked + 4, 0x00120000);
        transfer(kFirst, kSecond, 8u << 16 | 0xE80, kAsked);
        transfer(kSecond, kLast, 0x80000000 | 18u << 16 | 0xD80, kData);
        transfer(kLast, 1, 0x80000000 | 0x8C80, 0);
        put(kHead, kHead | 2);
        put(kHead + 4, 64u << 16 | 0xE000);
        put(kHead + 8, 0x40000000);
        put(kHead + 12, 0);
        put(kHead + 16, kFirst);
        put(kHead + 20, 1);
        for (unsigned i = 6; i < 12; i++)
            put(kHead + 4 * i, 0);
        put(kPort + 0x28, kHead);
        put(kPort + 0x10, 0x21);
        m->scheduler.advance(10 * kMs);
        std::uint32_t token = 0;
        std::uint32_t out = 0;
        CHECK((m->arm_bus.read(kLast + 8, 4, token) && !(token & 0xC0)));
        CHECK(m->arm_bus.read(kData + 8, 4, out));
        return out;
    }
};

void plug_kind(NetAdapter::Kind kind, std::uint32_t who) {
    Rig g(kind);
    CHECK(!(g.port() & kThere) && g.network.ins == 0);
    g.m->set_network_adapter(true);
    g.m->set_network_adapter(true);  // it is in already
    CHECK((g.port() & 0xF) == (kThere | kChanged) && g.network.ins == 1 && g.network.on_frame);
    CHECK(g.network.scheduler == &g.m->scheduler && g.network.turn.now && g.network.turn.on_alarm_set);
    g.put(kPort + 0x54, 0x1000 | kChanged);
    CHECK((g.port() & 0xF) == kThere);
    g.put(kPort + 0x54, 0x1100);  // the port's reset
    g.m->scheduler.advance(20 * kMs);
    g.put(kPort + 0x54, 0x1000);
    g.m->scheduler.advance(2 * kMs);
    CHECK((g.port() & (kThere | kEnabled)) == (kThere | kEnabled));
    CHECK(g.who() == who);
    g.m->set_network_adapter(false);
    CHECK(!(g.port() & (kThere | kEnabled)) && (g.port() & kChanged) && g.network.outs == 1 && !g.network.on_frame);
    // A new adapter each time: the port has to be reset again.
    g.m->set_network_adapter(true);
    CHECK((g.port() & (kThere | kEnabled)) == kThere && g.network.ins == 2 && g.network.outs == 1);
    // The network outlives the machine, which lets go of it while its clock is there.
    g.m.reset();
    CHECK(g.network.outs == 2 && !g.network.on_frame);
}

// The kernel's crash path wipes the DRAM and has the console restarted, and stops no device before. The controller then
// finds lists that lead to address 0, the secure memory that this path runs from, which is not for it to read.
TEST(network_lists_wiped) {
    Rig g;
    g.m->set_network_adapter(true);
    g.put(kPort + 0x54, 0x1100);
    g.m->scheduler.advance(20 * kMs);
    g.put(kPort + 0x54, 0x1000);
    constexpr Addr kList = armmap::dram + 0x4000;
    for (unsigned i = 0; i < 1024; i++)
        g.put(kList + 4 * i, 1);
    g.put(kPort + 0x24, kList);
    CHECK(g.who() == 0x95000424);
    g.put(kPort + 0x10, 0x31);
    g.m->scheduler.advance(5 * kMs);
    const auto status = [&] {
        std::uint32_t v = 0;
        CHECK(g.m->arm_bus.read(kPort + 0x14, 4, v));
        return v;
    };
    CHECK(!(status() & 0x1010));
    for (Addr at = 0; at < 0x40; at += 4)
        g.put(armmap::scratch + at, 0xF3BF'B677);
    for (Addr at = armmap::dram; at < armmap::dram + 0x8000; at += 4)
        g.put(at, 0);
    g.m->scheduler.advance(5 * kMs);
    CHECK(!g.m->cmep.diag.stopped() && (status() & 0x1010) == 0x1010);
}

TEST(network_plug) {
    plug_kind(NetAdapter::Kind::Smsc, 0x95000424);
    plug_kind(NetAdapter::Kind::Realtek, 0x81520BDA);
}

// Behind a hub the adapter is the companion's.
void hub_kind(NetAdapter::Kind kind) {
    Rig g(kind, true);
    g.m->set_network_adapter(true);
    CHECK((g.port() & 0xC03) == (kThere | kChanged | 0x800) && g.network.ins == 1);
    g.put(kPort + 0x54, 0x3000);
    g.put(kPort + 0x254, 0x100);
    g.put(kPort + 0x254, 0x10);
    g.m->scheduler.advance(10 * kMs);
    std::uint32_t slow = 0;
    CHECK(g.m->arm_bus.read(kPort + 0x254, 4, slow) && (slow & 0x303) == 0x103 && !(g.port() & kThere));
    g.m->set_network_adapter(false);
    CHECK(g.m->arm_bus.read(kPort + 0x254, 4, slow) && !(slow & 3) && g.network.outs == 1);
    g.m->set_network_adapter(true);
    CHECK((g.port() & kThere) && g.network.ins == 2);
    g.m.reset();
    CHECK(g.network.outs == 2);
}

TEST(network_hub) {
    hub_kind(NetAdapter::Kind::Smsc);
    hub_kind(NetAdapter::Kind::Realtek);
}

TEST(network_refused) {
    Rig g;
    CHECK(throws<std::logic_error>([&] { g.m->attach_network(g.network, kMac); }));
    struct Idle : UsbDriver {
        void attached(UsbLink& /*link*/, const UsbDescriptors& /*device*/, Port /*port*/) override {}
        void detached() override {}
        Step step() override { return Step::Idle; }
        std::size_t moved() const override { return 0; }
    };
    g.m->attach_usb(std::make_unique<Idle>(), [](const std::string&) {});
    g.m->set_usb_cable(true);
    CHECK(throws<std::logic_error>([&] { g.m->set_network_adapter(true); }));
    CHECK(g.network.ins == 0);
    g.m->set_usb_cable(false);
    g.m->set_network_adapter(true);
    CHECK(throws<std::logic_error>([&] { g.m->set_usb_cable(true); }));
    CHECK(g.network.ins == 1 && g.network.outs == 0);

    VitaMachine none(MachineOptions{.dram_bytes = 0x100000});
    CHECK(throws<std::logic_error>([&] { none.set_network_adapter(true); }));
}

}  // namespace

}  // namespace vitaemu
