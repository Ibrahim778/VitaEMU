// GDB's end of the machine: the protocol with a target of ours, and the kernel's structures in a memory of ours. The
// port itself is in tests_machine.cpp.
#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "host/debug/gdb_server.h"
#include "host/debug/programs.h"
#include "test_util.h"

namespace vitaemu {

namespace {

struct FakeTarget : GdbTarget {
    GdbRegisters regs;
    Bytes memory = Bytes(64);  // at 0x1000
    std::vector<std::string> done;
    std::vector<Thread> threads() override { return {{0x40010003, "main <1>", "running"}, {0x40010005, "other", ""}}; }
    std::optional<GdbRegisters> registers(std::uint32_t thread) override {
        GdbRegisters r = regs;
        r.r[0] = thread;
        r.wide = thread != 0x40010005;
        return r;
    }
    bool set_registers(std::uint32_t thread, const GdbRegisters& all) override {
        done.push_back(std::format("set {:x} r1 {:x} d2 {:x}", thread, all.r[1], all.d[2]));
        regs = all;
        return true;
    }
    Bytes read(std::uint32_t address, std::uint32_t size) override {
        if (address < 0x1000 || address >= 0x1040)
            return {};
        const auto from = memory.begin() + (address - 0x1000);
        return {from, from + std::min<std::ptrdiff_t>(size, memory.end() - from)};
    }
    bool write(std::uint32_t address, ByteSpan data) override {
        if (address < 0x1000 || address + data.size() > 0x1040)
            return false;
        std::ranges::copy(data, memory.begin() + (address - 0x1000));
        return true;
    }
    bool stop_at(std::uint32_t address, bool on) override {
        done.push_back(std::format("stop {:x} {}", address, on));
        return address != 0;
    }
    bool watch(std::uint32_t address, std::uint32_t size, Watch what, bool on) override {
        done.push_back(std::format("watch {:x} {} {} {}", address, size, static_cast<int>(what), on));
        return true;
    }
    void go(std::optional<std::uint32_t> step) override {
        done.push_back(step ? std::format("step {:x}", *step) : "go");
    }
    void stop() override { done.emplace_back("halt"); }
    void leave() override { done.emplace_back("leave"); }
    std::vector<Library> libraries() override { return {{"os0:us/libkernel.suprx", {0xE000CF30, 0xE0028440}}}; }
    std::vector<std::uint32_t> program() override { return {0x81041000, 0x84500000}; }
    std::string command(std::string_view line) override { return "said " + std::string(line) + "\n"; }
};

// What is in the packets of `out`, without the acknowledgements.
std::vector<std::string> bodies(const std::string& out) {
    std::vector<std::string> all;
    for (std::size_t at = out.find('$'); at != std::string::npos; at = out.find('$', at + 1))
        all.push_back(out.substr(at + 1, out.find('#', at) - at - 1));
    return all;
}

struct Talk {
    FakeTarget target;
    GdbServer server{target};
    std::string ask(const std::string& body) {
        std::string out;
        server.take(GdbServer::packet(body), out);
        const auto all = bodies(out);
        return all.empty() ? "nothing" : all.back();
    }
    std::vector<std::string> did() { return std::exchange(target.done, {}); }
};

std::string hexed(std::string_view text) {
    std::string out;
    for (const char c : text)
        out += std::format("{:02x}", static_cast<unsigned char>(c));
    return out;
}

using Did = std::vector<std::string>;

TEST(gdb_words) {
    Talk t;
    std::string out;
    // In pieces, with a wrong sum, and with two in one
    CHECK(GdbServer::packet("OK") == "$OK#9a" && GdbServer::packet("a}#") == "$a}]}\x03#bb");
    CHECK(t.server.take("+$qSuppor", out) && out.empty());
    CHECK(t.server.take("ted:x#", out) && t.server.take("00", out) && out == "-");
    out.clear();
    CHECK(t.server.take("$?#3f$qC#b4", out));
    CHECK(out == "+$T02thread:40010003;#" + out.substr(22, 2) + "+$QC40010003#" + out.substr(out.size() - 2));
    CHECK(t.ask("qSupported:multiprocess+").find("qXfer:features:read+") != std::string::npos);
    CHECK(t.ask("QStartNoAckMode") == "OK");
    out.clear();
    t.server.take("$qAttached#8f", out);
    CHECK(out == "$1#31");
    CHECK(t.ask("vMustReplyEmpty").empty() && t.ask("qTStatus").empty());

    // Registers: 17 words, 32 double words, one word
    t.target.regs.r[15] = 0x81041234;
    t.target.regs.d[2] = 0x1122334455667788;
    const std::string all = t.ask("g");
    CHECK(all.size() == 2 * (17 * 4 + 32 * 8 + 4) && all.starts_with("03000140") && all.substr(120, 8) == "34120481");
    CHECK(t.ask("p13") == "8877665544332211" && t.ask("pf") == "34120481" && t.ask("p32") == "E01");
    CHECK(t.ask("Hg40010005") == "OK" && t.ask("g").substr(136) == std::string(2 * (32 * 8 + 4), 'x'));
    CHECK(t.ask("p13") == std::string(16, 'x') && t.ask("p0") == "05000140");
    CHECK(t.ask("P1=efbeadde") == "OK" && t.did() == Did{"set 40010005 r1 deadbeef d2 1122334455667788"});
    CHECK(t.ask("Hg40010003") == "OK" && t.ask("G" + all) == "OK" && t.did().size() == 1 &&
          t.target.regs.r[15] == 0x81041234);

    // Memory
    CHECK(t.ask("M1002,3:010203") == "OK" && t.ask("m1000,6") == "000001020300");
    CHECK(t.ask("m103e,10") == "0000" && t.ask("m2000,4") == "E14" && t.ask("M103f,2:0102") == "E14");
    out.clear();
    std::string body = "X1000,3:";
    body += "a#}";
    CHECK(t.ask(body) == "OK" && t.ask("m1000,3") == "61237d");

    // Stops
    CHECK(t.ask("Z0,81041234,2") == "OK" && t.ask("z1,81041234,4") == "OK" && t.ask("Z0,0,2") == "E01");
    CHECK(t.ask("Z2,1000,4") == "OK" && t.ask("Z3,1000,2") == "OK" && t.ask("z4,1000,1") == "OK" &&
          t.ask("Z9,0,0").empty());
    CHECK(t.did() == Did({"stop 81041234 true", "stop 81041234 false", "stop 0 true", "watch 1000 4 0 true",
                          "watch 1000 2 1 true", "watch 1000 1 2 false"}));

    // On, and what is told when it stops
    CHECK(t.ask("vCont?") == "vCont;c;C;s;S");
    CHECK(t.ask("vCont;s:40010005;c") == "nothing" && t.did() == Did{"step 40010005"});
    out.clear();
    t.server.take("\x03", out);
    CHECK(out.empty() && t.did() == Did{"halt"});
    t.server.stopped({GdbStop::Why::Write, 0x40010005, 0x1004}, out);
    CHECK(bodies(out) == Did{"T05thread:40010005;watch:1004;"} && t.ask("qC") == "QC40010005");
    out.clear();
    t.server.stopped({GdbStop::Why::Crash, 0x40010003, 0}, out);  // nobody waits for it
    CHECK(out.empty() && t.ask("?") == "T0bthread:40010003;");
    CHECK(t.ask("c") == "nothing" && t.ask("vCont;s") == "nothing" && t.did() == Did({"go", "step 40010003"}));

    // What else is asked
    CHECK(t.ask("qfThreadInfo") == "nothing");  // it runs
    t.server.stopped({GdbStop::Why::Step, 0x40010003, 0}, out);
    CHECK(t.ask("qfThreadInfo") == "m40010003,40010005" && t.ask("qsThreadInfo") == "l");
    CHECK(t.ask("T40010005") == "OK" && t.ask("T5") == "E01");
    CHECK(t.ask("qThreadExtraInfo,40010003") == hexed("main <1> running"));
    CHECK(t.ask("qXfer:threads:read::0,1000").find("name=\"main &lt;1&gt;\"") != std::string::npos);
    CHECK(t.ask("qXfer:libraries:read::0,1000").find("<segment address=\"0xe000cf30\"/>") != std::string::npos);
    const std::string first = t.ask("qXfer:features:read:target.xml:0,10");
    CHECK(first.size() == 17 && first[0] == 'm' && t.ask("qXfer:features:read:target.xml:ffff,10") == "l");
    CHECK(t.ask("qOffsets") == "TextSeg=81041000;DataSeg=84500000");
    CHECK(t.ask("qRcmd," + hexed("where")) == hexed("said where\n"));
    t.did();
    out.clear();
    CHECK(!t.server.take(GdbServer::packet("D"), out) && bodies(out) == Did{"OK"} && t.did() == Did{"leave"});
}

// What a page in a browser can send to the port has a packet in it, and is not GDB.
TEST(gdb_not_a_browser) {
    Talk t;
    std::string out;
    CHECK(!t.server.take("POST / HTTP/1.1\r\nHost: 127.0.0.1:2159\r\n\r\n" + GdbServer::packet("Z0,1000,2"), out));
    CHECK(out.empty() && t.did().empty());
    t.server.begin();
    CHECK(t.server.take("+-+" + GdbServer::packet("Z0,1000,2"), out) && t.did() == Did{"stop 1000 true"});
}

// 1 MiB of memory at 0x40000000, with the kernel's first megabyte and the process's at 0x81000000 mapped to it.
struct Kernel {
    static constexpr std::uint32_t kAt = 0x40000000, kKernelTable = 0x4000'8000, kTable = 0x4000'4000;
    Bytes ram = Bytes(0x100000);
    Programs programs{[this](std::uint32_t at) { return at - kAt < ram.size() ? &ram[at - kAt] : nullptr; }};
    void put(std::uint32_t at, std::uint32_t value) { std::memcpy(&ram[at], &value, 4); }
    void put(std::uint32_t at, const char* text) { std::memcpy(&ram[at], text, std::strlen(text) + 1); }
    Kernel() {
        put(0x8000, 0x4000'0402);              // 0x000xxxxx: a section
        put(0x4000 + 0x810 * 4, 0x4000'C001);  // 0x810xxxxx: a table,
        put(0xC000 + 0x41 * 4, 0x4003'0032);   // 0x81041000: with a small page
        for (std::uint32_t n = 0; n < 16; n++)
            put(0xC000 + (0x50 + n) * 4, 0x4004'0031);  // 0x8105xxxx: and a large one
        thread(0x10000, 0x52A21, 0x40010003, 1, 0x20000);
        thread(0x10200, 0x52A31, 0x40010261, 8, 0x21000);
        // The process is in the ring too.
        put(0x10090, 0x10290);
        put(0x10290, 0x12000);
        put(0x12000, 0x10090);
        // The table of all objects
        put(0x14040, 0x10000 - 0x28);
        put(0x14050, 0x52A21);
        put(0x1405C, 0x15000);
        put(0x15000, "main");
        // One module
        const std::uint32_t m = 0x16100;
        put(m + 0x18, 0x40010001);
        put(m + 0x1C, 0x325F9);
        put(m + 0x24, 0x15010);
        put(0x15010, "game");
        put(m + 0x70, 0x15020);
        put(0x15020, "ux0:/app/GAME00001/eboot.bin");
        put(m + 0x74, 2);
        put(m + 0x7C, 0x1000);
        put(m + 0x84, 0x81041000);
        put(m + 0x90, 0x2000);
        put(m + 0x98, 0x81050000);
    }
    void thread(std::uint32_t at, std::uint32_t kernel_id, std::uint32_t id, std::uint32_t state, std::uint32_t top) {
        put(at + 0x08, kernel_id);
        put(at + 0x30, top);
        put(at + 0x38, 0x325F9);
        put(at + 0x44, state == 1 ? 0 : top - 0x60);
        put(at + 0x98, id);
        put(at + 0x9C, state);
        put(at + 0xB8, 0x80);
        put(at + 0xD4, 0x84F81000);
        put(at + 0xD8, 0x40000);
    }
};

TEST(gdb_programs) {
    Kernel k;
    Programs& p = k.programs;
    CHECK(!p.look({Kernel::kKernelTable | 0x4A, Kernel::kTable | 0x4A, 0x52A2305, 0x10000}));  // not its context
    CHECK(p.processes().empty());
    const auto on = p.look({Kernel::kKernelTable | 0x4A, Kernel::kTable | 0x4A, 0x52A2105, 0x10000});
    CHECK(on && on->id == 0x40010003 && on->process == 0x325F9 && on->state == 1 && !on->saved);
    CHECK(p.processes() == std::vector<std::uint32_t>{0x325F9} && p.table(0x325F9) == Kernel::kTable);
    CHECK(p.process_of(Kernel::kTable | 0x4A) == 0x325F9u && !p.process_of(0x4000'0000));
    std::vector<ProgramThread> all = p.threads(0x325F9);
    CHECK(all.size() == 2 && all[1].id == 0x40010261 && all[1].saved == 0x21000 - 0x60 && all[1].state == 8);
    p.name(all);
    CHECK(all[0].name == "main" && all[1].name.empty());
    const std::vector<ProgramModule> modules = p.modules(0x325F9);
    CHECK(modules.size() == 1 && modules[0].name == "game" && modules[0].path == "ux0:/app/GAME00001/eboot.bin");
    CHECK(modules[0].segments.size() == 2 && modules[0].segments[1].from == 0x81050000 &&
          modules[0].segments[1].size == 0x2000);
    CHECK(p.modules(0x1).empty() && p.threads(0x1).empty());
    // The registers of one that waits in the kernel, of one that was interrupted, and of one that has not begun
    for (std::uint32_t n = 0; n < 17; n++)
        k.put(0x21000 - 0x60 + Programs::frame_register(n), n == 16 ? 0x60000030 : 100 + n);
    auto r = p.registers(all[1]);
    CHECK(r && (*r)[0] == 100 && (*r)[12] == 112 && (*r)[13] == 113 && (*r)[15] == 115 && (*r)[16] == 0x60000030);
    ProgramThread ready;
    CHECK(!p.registers(ready));
    ready.context = 0x18000;
    ready.entry = 0x81041001;
    ready.stack = 0x84000000;
    ready.stack_size = 0x1000;
    for (std::uint32_t n = 0; n < 0x40; n += 4)
        k.put(0x18000 + n, n / 4);
    k.put(0x180C0, 0x81041234);
    k.put(0x180C4, 0xFF);
    r = p.registers(ready);
    CHECK(r && (*r)[0] == 0 && (*r)[13] == 0x84001000 && (*r)[15] == 0x81041000 && (*r)[16] == 0x30);
    k.put(0x180C4, 0x20000010);
    r = p.registers(ready);
    CHECK(r && (*r)[0] == 1 && (*r)[12] == 13 && (*r)[13] == 14 && (*r)[14] == 15 && (*r)[15] == 0x81041234 &&
          (*r)[16] == 0x20000010);
    // Sections, small and large pages, and what is nowhere
    CHECK(p.physical(0x12345, 0) == 0x4001'2345u && p.physical(0x81041234, Kernel::kTable) == 0x4003'0234u &&
          p.physical(0x81053456, Kernel::kTable) == 0x4004'3456u);
    CHECK(!p.physical(0x81042000, Kernel::kTable) && !p.physical(0x90000000, Kernel::kTable) &&
          !p.physical(0x81041000, 0));
    k.put(0x30FFC, 0x1234);
    CHECK(p.read(0x81041FFC, 8, Kernel::kTable) == Bytes({0x34, 0x12, 0, 0}));  // as far as there is something
    // A ring that does not close, or leads into nothing
    k.put(0x10290, 0x10290);
    CHECK(p.threads(0x325F9).size() < 1000);
    k.put(0x10290, 0x7FFFFFF0);
    CHECK(p.threads(0x325F9).size() == 2);
    p.forget();
    CHECK(p.processes().empty() && p.threads(0x325F9).empty());
}

}  // namespace

}  // namespace vitaemu
