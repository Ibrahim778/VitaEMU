// The network's adapter in the whole console: in and out of the connector, and what it leaves behind.
#include <stdexcept>
#include <vector>

#include "hw/usb/net_link.h"
#include "machine/vita_machine.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kMs = 1'000'000'000;
constexpr Addr kPort = armmap::usb_host[2];
constexpr std::uint32_t kThere = 1, kChanged = 2, kEnabled = 4;
constexpr Lan9500::Mac kMac = {2, 1, 2, 3, 4, 5};

struct FakeNetwork : NetLink {
    unsigned ins = 0, outs = 0;
    Scheduler* scheduler = nullptr;
    Turn turn;
    void attached(Scheduler& s, Turn t) override { ins++, scheduler = &s, turn = std::move(t); }
    void detached() override { outs++, scheduler->now(), scheduler = nullptr; }  // the clock is still there
    void send(ByteSpan) override {}
};

struct Rig {
    FakeNetwork network;
    std::unique_ptr<VitaMachine> m = std::make_unique<VitaMachine>(MachineOptions{.dram_bytes = 0x100000});
    explicit Rig(bool through_hub = false) {
        m->attach_network(network, kMac, through_hub);
        put(armmap::pervasive + 0x1090 + 8, 0);  // out of reset
        put(kPort + 0x10, 1);                    // it runs, has the port, and the port has power
        put(kPort + 0x50, 1);
        put(kPort + 0x54, 0x1000);
    }
    void put(Addr at, std::uint32_t value) { CHECK(m->arm_bus.write(at, 4, value)); }
    std::uint32_t port() {
        std::uint32_t v = 0;
        CHECK(m->arm_bus.read(kPort + 0x54, 4, v));
        return v;
    }
};

void plug() {
    Rig g;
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
    g.m->set_network_adapter(false);
    CHECK(!(g.port() & (kThere | kEnabled)) && (g.port() & kChanged) && g.network.outs == 1 && !g.network.on_frame);
    // A new adapter each time: the port has to be reset again.
    g.m->set_network_adapter(true);
    CHECK((g.port() & (kThere | kEnabled)) == kThere && g.network.ins == 2 && g.network.outs == 1);
    // The network outlives the machine, which lets go of it while its clock is there.
    g.m.reset();
    CHECK(g.network.outs == 2 && !g.network.on_frame);
}

// Behind a hub the adapter is the companion's.
void hub() {
    Rig g(true);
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

void refused() {
    Rig g;
    CHECK(throws<std::logic_error>([&] { g.m->attach_network(g.network, kMac); }));
    struct Program : MtpProgram {
        void attached(MtpLink&) override {}
        void detached() override {}
        void event(const MtpMessage&) override {}
    };
    g.m->attach_usb(std::make_unique<Program>(), [](const std::string&) {});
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

void register_network_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["network_plug"] = plug;
    tests["network_hub"] = hub;
    tests["network_refused"] = refused;
}
