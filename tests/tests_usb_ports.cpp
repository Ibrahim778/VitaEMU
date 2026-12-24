// The USB host controllers with nothing plugged in, driven as the kernel's driver does.
#include <string>
#include <vector>

#include "hw/usb/host_ports.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kMs = 1'000'000'000, kMicroframe = kMs / 8;

struct Rig {
    Diagnostics diag;
    Scheduler scheduler;
    Bus bus;
    UsbHostPorts p{"usb host 0", bus, diag, scheduler, [this] { return scheduler.now(); }};
    std::vector<bool> ehci, ohci;
    unsigned alarms = 0;
    Rig() {
        p.on_ehci_interrupt = [this](bool level) { ehci.push_back(level); };
        p.on_ohci_interrupt = [this](bool level) { ohci.push_back(level); };
        p.on_alarm_set = [this] { alarms++; };
        p.reset();
    }
    std::uint32_t r(Addr at) { return p.read(at, 4); }
    void w(Addr at, std::uint32_t value) { p.write(at, 4, value); }
};

void ehci_starts() {
    Rig g;
    CHECK(g.r(0x00) == 0x01000010 && (g.r(0x04) & 0xF) == 1 && (g.r(0x04) & 0x10));  // one port, with a power switch
    CHECK(g.r(0x14) == 0x1000 && g.r(0x50) == 0 && g.r(0x54) == 0x2000);             // halted; the companion's port
    g.w(0x94, 0x01000010);
    g.w(0x28, 0x40001000);
    g.w(0x24, 0x40002000);
    g.w(0x10, 0x00010008);
    g.w(0x10, g.r(0x10) | 0x31);
    CHECK(g.r(0x14) == 0xC000 && g.r(0x28) == 0x40001000 && g.r(0x24) == 0x40002000);
    g.w(0x18, 0x17);
    g.w(0x50, 1);
    g.w(0x54, g.r(0x54) | 0x1000);
    CHECK(g.r(0x54) == 0x1000);  // power, and nobody there
    g.scheduler.advance(3 * kMs + kMicroframe);
    CHECK(g.r(0x1C) == 25);
    g.scheduler.advance(2048 * kMs);
    CHECK(g.r(0x1C) == 25);  // 14 bits
    // The doorbell answers at once: nothing is in the ring.
    g.w(0x10, g.r(0x10) | 0x40);
    CHECK((g.r(0x14) & 0x20) && !(g.r(0x10) & 0x40) && g.ehci.empty());
    g.w(0x18, 0x20);
    CHECK(g.ehci == std::vector<bool>{true});
    g.w(0x14, 0x20);
    CHECK((g.ehci == std::vector<bool>{true, false}));
    // Rung while the list does not run, as after a sleep, it waits until the list does.
    g.w(0x10, g.r(0x10) & ~1u);
    g.w(0x10, g.r(0x10) | 0x40);
    CHECK((g.r(0x10) & 0x40) && !(g.r(0x14) & 0x20));
    g.w(0x10, (g.r(0x10) & ~0x60u) | 1);  // and stays though a 0 is written
    CHECK((g.r(0x10) & 0x40) && !(g.r(0x14) & 0x20));
    g.w(0x10, g.r(0x10) | 0x20);
    CHECK(!(g.r(0x10) & 0x40) && (g.r(0x14) & 0x20));
    g.w(0x14, 0x20);
    g.w(0x10, g.r(0x10) & ~1u);
    g.w(0x10, g.r(0x10) | 0x40);
    // Stopped, then reset: everything as at first.
    g.w(0x18, 0);
    g.w(0x10, g.r(0x10) & ~1u);
    CHECK(g.r(0x14) == 0x1000);
    g.w(0x10, g.r(0x10) | 2);
    CHECK(!(g.r(0x10) & 0x42) && g.r(0x50) == 0 && g.r(0x54) == 0x2000 && g.r(0x28) == 0);
    CHECK(!g.diag.stopped());
}

void ohci_starts() {
    Rig g;
    CHECK(g.r(0x200) == 0x10);
    g.w(0x214, 0xFFFFFFFF);
    g.w(0x204, g.r(0x204) & ~0x3Cu);
    g.w(0x208, 1);
    g.w(0x204, 0);
    CHECK(!(g.r(0x208) & 1));
    g.w(0x218, 0x40003000);
    g.w(0x220, 0x40003200);
    g.w(0x228, 0x40003210);
    g.w(0x248, g.r(0x248) | 0x900);
    g.w(0x24C, 0xFFFF0000);
    CHECK((g.r(0x248) & 0xFF) == 1);
    g.w(0x234, 0x27782EDF);
    g.w(0x240, 0x2A2F);
    // It runs, and says when a frame begins.
    g.w(0x210, 0x80000004);
    g.w(0x204, g.r(0x204) | 0x80);
    CHECK(g.ohci.empty());
    g.scheduler.advance(kMs);
    CHECK(g.ohci == std::vector<bool>{true} && g.r(0x20C) == 4 && g.r(0x23C) == 1);
    g.w(0x20C, 4);
    CHECK(g.ohci.size() == 2);
    g.scheduler.advance(kMs);
    CHECK(g.ohci.size() == 3 && g.r(0x23C) == 2);
    g.w(0x214, 0xFFFFFFFF);
    g.w(0x20C, 4);
    CHECK(g.r(0x210) == 0 && g.r(0x214) == 0 && !g.ohci.back());
    g.w(0x210, 0x80000053);
    CHECK(g.scheduler.until_next_event() == UINT64_MAX);  // nobody wants the frames any more
    g.w(0x204, g.r(0x204) | 0x3F);
    g.w(0x254, 0x100);
    CHECK(g.r(0x254) == 0x100 && g.ohci.size() == 4);
    // Whoever resets the empty port is told that nobody is there.
    g.w(0x254, 0x10);
    CHECK(g.r(0x254) == 0x10100 && g.r(0x20C) == 0x40 && g.ohci.back());
    g.w(0x20C, 0x40);
    g.w(0x254, 0x1F0000);
    CHECK(g.r(0x254) == 0x100 && !g.ohci.back());
    g.w(0x254, 0x200);
    CHECK(g.r(0x254) == 0 && !g.diag.stopped());
    // Without the master bit nobody hears of a frame. The controller's own reset leaves the port alone.
    g.w(0x210, 4);
    g.w(0x214, 0x80000000);
    const std::size_t told = g.ohci.size();
    g.scheduler.advance(kMs);
    CHECK(g.r(0x20C) == 4 && g.ohci.size() == told);
    g.w(0x254, 0x100);
    g.w(0x208, 1);
    CHECK(g.r(0x254) == 0x100 && g.r(0x204) == 0 && g.scheduler.until_next_event() == UINT64_MAX);
    // The line's reset ends it all.
    g.w(0x204, 0x80);
    g.alarms = 0;
    g.w(0x210, 4);
    CHECK(g.alarms == 1);
    CHECK(g.scheduler.until_next_event() != UINT64_MAX);
    g.p.reset();
    CHECK(g.scheduler.until_next_event() == UINT64_MAX && g.r(0x204) == 0 && g.r(0x210) == 0 && g.r(0x254) == 0);
}

void unknown_stops() {
    const auto stops = [](const std::vector<std::pair<Addr, std::uint32_t>>& writes) {
        Rig g;
        for (const auto& [at, value] : writes)
            g.w(at, value);
        return g.diag.stopped() && g.diag.report().detail.find("usb host 0") == 0;
    };
    CHECK(stops({{0x54, 0x100}}));               // reset of a port with nobody there
    CHECK(stops({{0x18, 8}}));                   // rollovers are not told
    CHECK(stops({{0x204, 0x80}, {0x208, 2}}));   // a transfer
    CHECK(stops({{0x204, 0x80}, {0x208, 4}}));
    Rig g;
    for (Addr at : {0x2Cu, 0x58u, 0x100u, 0x258u, 0xFFCu})
        CHECK(throws<UnmappedOffset>([&] { (void)g.r(at); }));
    CHECK(throws<UnmappedOffset>([&] { (void)g.p.read(0x10, 2); }));
    CHECK(throws<UnmappedOffset>([&] { g.w(0x04, 0); }));
}

}  // namespace

void register_usb_ports_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["usb_ports_ehci"] = ehci_starts;
    tests["usb_ports_ohci"] = ohci_starts;
    tests["usb_ports_unknown"] = unknown_stops;
}
