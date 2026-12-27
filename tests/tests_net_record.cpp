// A run's network traffic kept and played back. Recordings are made against the real router; the same
// console is then run against the file. The file is also read here by hand, byte by byte.
#include <algorithm>
#include <fstream>
#include <memory>
#include <random>
#include <vector>

#include "host/net/net_record.h"
#include "host/net/packets.h"
#include "host/net/router.h"
#include "test_util.h"

using namespace vitaemu;
namespace fs = std::filesystem;

namespace {

constexpr Picoseconds kUs = 1'000'000, kMs = 1000 * kUs;
const net::Mac kMine = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE};

Bytes arp_ask() {
    return net::make_ethernet(net::kBroadcastMac, kMine, net::kTypeArp,
                              net::make_arp({1, kMine, {}, Router::kConsole, Router::kGateway}));
}

Bytes udp_frame(std::uint32_t from, std::uint32_t to, std::uint16_t from_port, std::uint16_t to_port, ByteSpan data) {
    net::Ipv4 ip;
    ip.protocol = net::kUdp;
    ip.from = from;
    ip.to = to;
    return net::make_ethernet(Router::kGatewayMac, kMine, net::kTypeIpv4,
                              net::make_ipv4(ip, net::make_udp({from_port, to_port, data}, from, to)));
}

Bytes echo(const std::string& text) {
    return udp_frame(Router::kConsole, Router::kTestHost, 4000, 7, Bytes(text.begin(), text.end()));
}

Bytes discover() {
    net::Dhcp ask;
    ask.xid = 0x1234;
    ask.hardware = kMine;
    ask.options = {{53, {1}}};
    return udp_frame(0, 0xFFFFFFFF, 68, 67, net::make_dhcp(ask));
}

struct Temp {
    fs::path dir;
    explicit Temp(const std::string& name) : dir(scratch_dir("net_record_" + name)) {}
    ~Temp() { fs::remove_all(dir); }
    fs::path operator/(const char* file) const { return dir / file; }
};

Bytes slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

void spill(const fs::path& path, const Bytes& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    CHECK(out.good());
}

// The console's end of a link.
struct Console {
    Scheduler scheduler;
    NetLink& link;
    Picoseconds ahead = 0, base = 0;  // the asking processor's lead, and when the cable went in
    int alarms = 0;
    std::vector<std::pair<Picoseconds, Bytes>> got;  // moments from `base`

    explicit Console(NetLink& to, Picoseconds late = 0) : link(to) {
        link.on_frame = [this](ByteSpan f) { got.emplace_back(scheduler.now() - base, Bytes(f.begin(), f.end())); };
        scheduler.advance(late);
        attach();
    }
    ~Console() { link.detached(); }  // before the clock goes
    void attach() {
        base = scheduler.now();
        link.attached(scheduler, {[this] { return scheduler.now() + ahead; }, [this] { alarms++; }});
    }
    void until(Picoseconds moment) {
        CHECK(base + moment >= scheduler.now());
        scheduler.advance(base + moment - scheduler.now());
    }
    // Sent at `moment` by a processor that is `lead` beyond the scheduler, as far as the clock allows.
    void send(Picoseconds moment, const Bytes& frame, Picoseconds lead = 0) {
        const Picoseconds at = base + moment;
        CHECK(at >= scheduler.now());
        if (at - std::min(at, lead) > scheduler.now())
            scheduler.advance(at - std::min(at, lead) - scheduler.now());
        ahead = at - scheduler.now();
        link.send(frame);
        ahead = 0;
    }
};

struct Step {
    Picoseconds at;
    Bytes frame;
};
using Script = std::vector<Step>;

// Three questions, each with its answer before the next.
Script plain() { return {{1000 * kUs, arp_ask()}, {2000 * kUs, discover()}, {3000 * kUs, echo("secret-words")}}; }

// Several answers on their way at once, and frames at the very moment one comes in
// (the answers to the first two are due at 1200 and 1250 us).
Script crowded() {
    return {{1000 * kUs, arp_ask()},
            {1050 * kUs, discover()},
            {1100 * kUs, echo("a")},
            {1200 * kUs, echo("b")},
            {1250 * kUs, arp_ask()},
            {1250 * kUs, echo("c")},
            {5000 * kUs, echo(std::string(1400, 'x'))}};
}

// `leads` in turn for the frames.
void play(Console& console, const Script& script, const std::vector<Picoseconds>& leads = {0}) {
    for (std::size_t i = 0; i < script.size(); i++)
        console.send(script[i].at, script[i].frame, leads[i % leads.size()]);
}

std::unique_ptr<Router> router() {
    return std::make_unique<Router>([](const std::string&) {});
}

using Frames = std::vector<std::pair<Picoseconds, Bytes>>;

// One session against the router, kept in `file`. What came back is returned.
Frames record(const fs::path& file, const Script& script, const std::vector<Picoseconds>& leads = {0},
              Picoseconds end = 10 * kMs) {
    const auto link = make_net_recorder(router(), file);
    Console console(*link);
    play(console, script, leads);
    console.until(end);
    link->detached();
    return console.got;
}

struct Replay {
    std::vector<std::string> whys;
    std::unique_ptr<NetLink> link;
    explicit Replay(const fs::path& file)
        : link(make_net_replay(file, [this](const std::string& why) { whys.push_back(why); })) {}
};

struct Rec {
    Picoseconds at;
    unsigned kind;
    Bytes data;
    unsigned set = 0;  // events set while a frame of the console's was taken
};
enum : unsigned { kIn = 1, kOut = 2, kFrom = 3, kTo = 4 };  // kinds: attached, detached, from and to the console

const Bytes kHead = {'V', 'i', 't', 'a', 'N', 'e', 't', 0, 1, 0, 0, 0};

Bytes file_of(const std::vector<Rec>& records) {
    Bytes out = kHead;
    for (const Rec& r : records) {
        Bytes head(15);
        wr64(head, 0, r.at);
        head[8] = static_cast<std::uint8_t>(r.kind);
        wr16(head, 9, static_cast<std::uint16_t>(r.set));
        wr32(head, 11, static_cast<std::uint32_t>(r.data.size()));
        out.insert(out.end(), head.begin(), head.end());
        out.insert(out.end(), r.data.begin(), r.data.end());
    }
    return out;
}

std::vector<Rec> records_of(const Bytes& file) {
    CHECK(file.size() >= kHead.size() && std::equal(kHead.begin(), kHead.end(), file.begin()));
    std::vector<Rec> out;
    for (std::size_t at = kHead.size(); at < file.size();) {
        CHECK(at + 15 <= file.size());
        const std::size_t length = rd32(file, at + 11);
        CHECK(at + 15 + length <= file.size());
        out.push_back({rd64(file, at), file[at + 8], Bytes(file.begin() + at + 15, file.begin() + at + 15 + length),
                       rd16(file, at + 9)});
        at += 15 + length;
    }
    return out;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void test_file() {
    Temp temp("file");
    const fs::path file = temp / "run.net";
    const auto link = make_net_recorder(router(), file);
    CHECK(slurp(file) == kHead);  // made at once
    Console console(*link, 7 * kMs);
    CHECK(records_of(slurp(file)).size() == 1);
    console.send(1000 * kUs, arp_ask(), 300 * kUs);
    std::vector<Rec> records = records_of(slurp(file));  // whole while the run goes on
    CHECK(records.size() == 2);
    CHECK(records[0].kind == kIn && records[0].at == 0 && records[0].data.empty());
    CHECK(records[1].kind == kFrom && records[1].at == 1000 * kUs && records[1].data == arp_ask() &&
          records[1].set == 1);
    console.until(1200 * kUs);
    records = records_of(slurp(file));
    CHECK(records.size() == 3);
    CHECK(records[2].kind == kTo && records[2].at == 1200 * kUs);
    CHECK(console.got.size() == 1 && console.got[0].first == 1200 * kUs && console.got[0].second == records[2].data);
    console.until(2000 * kUs);
    link->detached();
    link->detached();       // said once
    link->send(arp_ask());  // the cable is out: nothing
    records = records_of(slurp(file));
    CHECK(records.size() == 4 && records[3].kind == kOut && records[3].at == 2000 * kUs && records[3].data.empty());
}

// A recorder that goes with its cable still in says so in the file.
void test_end() {
    Temp temp("end");
    const fs::path file = temp / "run.net";
    Scheduler scheduler;
    {
        const auto link = make_net_recorder(router(), file);
        link->attached(scheduler, {});
        link->send(arp_ask());
    }
    const std::vector<Rec> records = records_of(slurp(file));
    CHECK(records.size() == 3 && records[2].kind == kOut);
    scheduler.advance(kMs);  // nothing of it is left to happen
}

void test_replay() {
    Temp temp("replay");
    const fs::path file = temp / "run.net";
    const std::vector<Picoseconds> none = {0}, some = {0, 50 * kUs, 10 * kUs, 120 * kUs, 0, 0, 900 * kUs};
    const std::vector<Picoseconds> other = {700 * kUs, 0, 100 * kUs, 0, 250 * kUs, 30 * kUs, 0}, far = {3 * kMs};
    Frames first;
    // Whatever the slices were when it was recorded, and are when it is played.
    for (const auto& recorded : {none, some, other, far}) {
        fs::remove(file);
        const Frames got = record(file, crowded(), recorded);
        CHECK(got.size() == 7);
        CHECK(first.empty() || got == first);
        first = got;
        for (const auto& replayed : {none, some, other, far}) {
            Replay replay(file);
            Console console(*replay.link);
            play(console, crowded(), replayed);
            console.until(10 * kMs);
            replay.link->detached();
            CHECK(replay.whys.empty());
            CHECK(console.got == got);
        }
    }
}

Bytes tcp_frame(std::uint32_t seq, std::uint32_t ack, std::uint8_t flags, const std::string& text = {}) {
    const Bytes data(text.begin(), text.end());
    net::Tcp tcp;
    tcp.from = 5000;
    tcp.to = 80;
    tcp.seq = seq;
    tcp.ack = ack;
    tcp.flags = flags;
    tcp.window = 8000;
    tcp.payload = data;
    net::Ipv4 ip;
    ip.protocol = net::kTcp;
    ip.from = Router::kConsole;
    ip.to = Router::kTestHost;
    return net::make_ethernet(Router::kGatewayMac, kMine, net::kTypeIpv4,
                              net::make_ipv4(ip, net::make_tcp(tcp, ip.from, ip.to)));
}

// The test host's page: what comes from it is set in the router's ticks, not by the console's frames. The
// router counts its numbers from its clock, which is 0 here as the cable goes in.
Script page() {
    const std::uint32_t theirs = static_cast<std::uint32_t>(1000 * kUs / 4'000'000);
    return {{1000 * kUs, tcp_frame(100, 0, net::kTcpSyn)},
            {2500 * kUs, tcp_frame(101, theirs + 1, net::kTcpAck)},
            {2600 * kUs, tcp_frame(101, theirs + 1, net::kTcpAck | net::kTcpPsh, "GET / HTTP/1.0\r\n\r\n")},
            {4000 * kUs, arp_ask()}};
}

// The events of a replay are those of the run that was recorded: each answer is set when its question
// is sent, or in the same tick, and whoever runs is told. So the slices are the same.
void test_alarms() {
    Temp temp("alarms");
    const fs::path file = temp / "run.net";
    for (const Script& script : {plain(), crowded(), page()}) {
        fs::remove(file);
        const auto recorder = make_net_recorder(router(), file);
        std::vector<std::pair<Picoseconds, int>> first;
        const auto session = [&](NetLink& link, std::vector<std::pair<Picoseconds, int>>& seen) {
            Console console(link);
            const auto look = [&] {
                seen.push_back({std::min(console.scheduler.until_next_event(), 2 * kMs), console.alarms});
            };
            look();
            for (const Step& step : script) {
                console.send(step.at, step.frame);
                look();
            }
            for (Picoseconds t = 5100 * kUs; t <= 8000 * kUs; t += 50 * kUs) {
                console.until(t);
                look();
            }
            link.detached();
        };
        const auto run = [&](NetLink& link) {
            std::vector<std::pair<Picoseconds, int>> seen;
            session(link, seen);
            session(link, seen);                                           // nothing of the first time is left over
            CHECK(seen.back().second >= static_cast<int>(script.size()));  // the page too has come
            return seen;
        };
        first = run(*recorder);
        Replay replay(file);
        CHECK(run(*replay.link) == first);
        CHECK(replay.whys.empty());
    }
}

// Plays `script` against the recording and returns the one complaint, made by `until`.
std::string differs(const fs::path& file, const Script& script, Picoseconds until = 10 * kMs,
                    std::size_t* delivered = nullptr) {
    Replay replay(file);
    Console console(*replay.link);
    play(console, script);
    console.until(until);
    if (replay.whys.size() != 1)
        throw TestFailure("no complaint for a script of " + std::to_string(script.size()) + " frames, first at " +
                          std::to_string(script.empty() ? 0 : script[0].at));
    CHECK(replay.whys.size() == 1);
    const std::size_t got = console.got.size();
    console.send(until + kMs, echo("more"));
    console.until(until + 5 * kMs);
    replay.link->detached();
    console.attach();
    console.send(kMs, arp_ask());
    console.until(5 * kMs);
    CHECK(replay.whys.size() == 1);    // said once
    CHECK(console.got.size() == got);  // and nothing more is played
    if (delivered)
        *delivered = got;
    CHECK(!has(replay.whys[0], "secret"));
    return replay.whys[0];
}

void test_differences() {
    Temp temp("differences");
    const fs::path file = temp / "run.net";
    record(file, plain());  // records: 1 in, then out and answer in turn (2..7), 8 out of the connector
    std::size_t got = 0;

    Script script = plain();
    script[2].frame[50] ^= 1;
    std::string why = differs(file, script, 10 * kMs, &got);
    CHECK(has(why, "record 6") && has(why, std::to_string(script[2].frame.size()) + " bytes") && got == 2);

    script = plain();
    script[1].frame.push_back(0);
    why = differs(file, script);
    CHECK(has(why, "record 4") && has(why, std::to_string(script[1].frame.size()) + " bytes") &&
          has(why, std::to_string(script[1].frame.size() - 1) + " bytes"));

    for (const Picoseconds at : {2000 * kUs + 1, 2000 * kUs - 1}) {
        script = plain();
        script[1].at = at;
        why = differs(file, script, 10 * kMs, &got);
        CHECK(has(why, "record 4") && has(why, std::to_string(at) + " ps") && has(why, "2000000000 ps") && got == 1);
    }

    // A frame too many: in the middle and behind the last.
    script = plain();
    script.insert(script.begin() + 1, {1500 * kUs, arp_ask()});
    why = differs(file, script);
    CHECK(has(why, "record 4"));
    script = plain();
    script.push_back({4000 * kUs, arp_ask()});
    why = differs(file, script, 10 * kMs, &got);
    CHECK(has(why, "record 8") && got == 3);

    // Wrong order.
    script = plain();
    std::swap(script[0].frame, script[1].frame);
    why = differs(file, script);
    CHECK(has(why, "record 2") && has(why, "from the console"));

    // A frame that never comes, and nothing else either.
    for (std::size_t n : {0u, 2u}) {
        script = plain();
        script.resize(n);
        why = differs(file, script);
        CHECK(has(why, "record " + std::to_string(2 + 2 * n)) && has(why, "did not send"));
    }
    // One left out, with others following.
    script = plain();
    script.erase(script.begin() + 1);
    CHECK(has(differs(file, script), "record 4"));
}

// An answer of a later moment shows that a frame is missing: at once, and the answer is not played.
void test_missing() {
    Temp temp("missing");
    const fs::path file = temp / "run.net";
    record(file, crowded());
    Replay replay(file);
    Console console(*replay.link);
    console.send(1000 * kUs, arp_ask());
    console.until(1200 * kUs - 1);
    CHECK(replay.whys.empty());
    console.until(1200 * kUs);
    CHECK(replay.whys.size() == 1 && has(replay.whys[0], "did not send") && has(replay.whys[0], "1050000000 ps"));
    CHECK(console.got.empty());
}

void test_sessions() {
    Temp temp("sessions");
    const fs::path file = temp / "run.net";
    const Script again = {{500 * kUs, discover()}};
    std::vector<Frames> got;
    {
        const auto link = make_net_recorder(router(), file);
        Console first(*link, 3 * kMs);  // plugged in during the run
        play(first, plain());
        first.until(9 * kMs);
        link->detached();
        got.push_back(first.got);
        first.got.clear();
        first.until(12 * kMs);
        first.attach();  // and again, in the same machine
        play(first, again);
        first.until(2 * kMs);
        got.push_back(first.got);
        // A new machine, its clock at 0, without a word about the old one's cable.
        Console next(*link);
        play(next, crowded());
        next.until(8 * kMs);
        link->detached();
        got.push_back(next.got);
    }
    const std::vector<Rec> records = records_of(slurp(file));
    CHECK(std::count_if(records.begin(), records.end(), [](const Rec& r) { return r.kind == kIn && r.at == 0; }) == 3);
    CHECK(std::count_if(records.begin(), records.end(), [](const Rec& r) { return r.kind == kOut; }) == 3);

    Replay replay(file);
    Console first(*replay.link);  // at another time of the run: the moments count from the cable
    play(first, plain());
    first.until(9 * kMs);
    replay.link->detached();
    CHECK(first.got == got[0]);
    first.got.clear();
    first.attach();
    play(first, again, {100 * kUs});
    first.until(2 * kMs);
    CHECK(first.got == got[1]);
    Console next(*replay.link, 40 * kMs);
    play(next, crowded());
    next.until(8 * kMs);
    replay.link->detached();
    CHECK(next.got == got[2]);
    CHECK(replay.whys.empty());
    // The file is at its end: silence is fine, a frame is not.
    next.attach();
    next.until(20 * kMs);
    replay.link->detached();
    next.attach();
    CHECK(replay.whys.empty());
    next.send(kMs, arp_ask());
    CHECK(replay.whys.size() == 1 && has(replay.whys[0], "no more"));
}

// The cable out, or in again, where the recording still has frames to come.
void test_order() {
    Temp temp("order");
    const fs::path file = temp / "run.net";
    record(file, plain());
    for (const bool in_again : {false, true}) {
        Replay replay(file);
        Console console(*replay.link);
        console.send(1000 * kUs, arp_ask());
        console.until(1100 * kUs);  // the answer is on its way
        if (in_again)
            console.attach();
        else
            replay.link->detached();
        CHECK(replay.whys.size() == 1 && has(replay.whys[0], "record 3") && has(replay.whys[0], "cable"));
        console.until(5 * kMs);
        CHECK(console.got.empty());
        CHECK(console.scheduler.until_next_event() == UINT64_MAX);
    }
    // All of it, and the cable stays in longer than it did: a frame then is one too many.
    Replay replay(file);
    Console console(*replay.link);
    play(console, plain());
    console.until(30 * kMs);
    replay.link->detached();
    replay.link->send(arp_ask());
    CHECK(replay.whys.empty());
    CHECK(console.scheduler.until_next_event() == UINT64_MAX);
}

// A run that was killed: no word about the cable, and the recording plays.
void test_killed() {
    Temp temp("killed");
    const fs::path file = temp / "run.net";
    record(file, plain());
    std::vector<Rec> records = records_of(slurp(file));
    records.pop_back();
    spill(file, file_of(records));
    Replay replay(file);
    Console console(*replay.link);
    play(console, plain());
    console.until(10 * kMs);
    CHECK(console.got.size() == 3);
    replay.link->detached();
    console.attach();
    CHECK(replay.whys.empty());
    console.send(kMs, arp_ask());
    CHECK(replay.whys.size() == 1);
    // A file with nothing in it yet.
    spill(file, kHead);
    Replay empty(file);
    Console quiet(*empty.link);
    quiet.until(kMs);
    CHECK(empty.whys.empty());
}

// A network that says things nobody asked for, and tells nobody that it set them.
struct Talker : NetLink {
    Scheduler* scheduler = nullptr;
    void attached(Scheduler& s, Turn) override {
        scheduler = &s;
        for (const Picoseconds at : {500 * kUs, 700 * kUs})
            s.schedule(at, [this] { on_frame(arp_ask()); });
    }
    void detached() override {}
    void send(ByteSpan) override {}
};

// The console answers each at the very moment it comes: that answer is not waited for before it.
void test_unasked() {
    Temp temp("unasked");
    const fs::path file = temp / "run.net";
    const auto run = [](NetLink& link) {
        Console console(link);
        link.on_frame = [&](ByteSpan) {
            console.got.emplace_back(console.scheduler.now(), Bytes());
            link.send(echo("at once"));
        };
        console.until(kMs);
        console.until(5 * kMs);
        link.detached();
        return console.got;
    };
    const auto recorder = make_net_recorder(std::make_unique<Talker>(), file);
    const Frames got = run(*recorder);
    CHECK(got.size() == 2);
    Replay replay(file);
    CHECK(run(*replay.link) == got);
    CHECK(replay.whys.empty());
}

// The cable comes out while answers are on their way: what is known of them does not go to those of the next time.
// By turns the last one is an answer to a frame and one that a tick set.
void test_cut() {
    struct Late : NetLink {
        Scheduler* scheduler = nullptr;
        Turn turn;
        bool by_tick = false;
        std::vector<std::uint64_t> ids;
        void set(Picoseconds in) {
            ids.push_back(scheduler->schedule(in, [this] { on_frame(arp_ask()); }));
            turn.on_alarm_set();
        }
        void attached(Scheduler& s, Turn t) override {
            scheduler = &s;
            turn = std::move(t);
            if (by_tick)
                ids.push_back(s.schedule(500 * kUs, [this] { set(400 * kUs); }));
        }
        void detached() override {
            if (scheduler)
                for (const std::uint64_t id : ids)
                    scheduler->cancel(id);
            ids.clear();
            scheduler = nullptr;
        }
        void send(ByteSpan) override { set(200 * kUs); }
    };
    Temp temp("cut");
    const fs::path file = temp / "run.net";
    for (const bool first_by_tick : {false, true}) {
        fs::remove(file);
        {
            auto owned = std::make_unique<Late>();
            Late& late = *owned;
            late.by_tick = first_by_tick;
            const auto recorder = make_net_recorder(std::move(owned), file);
            Console console(*recorder);
            if (!first_by_tick)
                console.send(550 * kUs, echo("a"));
            console.until(600 * kUs);  // one is on its way
            recorder->detached();
            late.by_tick = !first_by_tick;
            console.attach();
            if (first_by_tick)
                console.send(100 * kUs, echo("b"));
            console.until(2 * kMs);
            recorder->detached();
        }
        const std::vector<Rec> records = records_of(slurp(file));
        const auto last = std::find_if(records.begin(), records.end(), [](const Rec& r) { return r.kind == kTo; });
        CHECK(last != records.end());
        CHECK(last->set == (first_by_tick ? 0u : 1u));
    }
}

void test_trace() {
    Temp temp("trace");
    const fs::path file = temp / "run.net";
    record(file, plain());
    std::vector<std::string> lines;
    const auto link =
        make_net_replay(file, [](const std::string&) {}, [&](const std::string& s) { lines.push_back(s); });
    Console console(*link);
    play(console, plain());
    console.until(10 * kMs);
    CHECK(lines.size() == 6);
    CHECK(has(lines[0], "out") && has(lines[0], "60 bytes") && has(lines[1], "in") && !has(lines[4], "secret"));
}

bool refused(const fs::path& file) {
    try {
        Replay replay(file);
        return false;
    } catch (const std::runtime_error&) {
        return true;
    }
}

void test_broken() {
    Temp temp("broken");
    const fs::path file = temp / "run.net", bad = temp / "bad.net";
    record(file, plain());
    const Bytes good = slurp(file);
    // Cut anywhere but between two records, it is refused.
    std::vector<std::size_t> whole = {kHead.size()};
    for (const Rec& r : records_of(good))
        whole.push_back(whole.back() + 15 + r.data.size());
    for (std::size_t size = 0; size < good.size(); size++) {
        spill(bad, Bytes(good.begin(), good.begin() + size));
        CHECK(refused(bad) == (std::find(whole.begin(), whole.end(), size) == whole.end()));
    }
    for (std::size_t at = 0; at < kHead.size(); at++) {  // magic and version
        Bytes other = good;
        other[at] ^= 1;
        spill(bad, other);
        CHECK(refused(bad));
    }
    const Rec in = {0, kIn, {}}, out = {kMs, kOut, {}}, from = {kUs, kFrom, arp_ask()}, to = {kUs, kTo, arp_ask()};
    spill(bad, file_of({in, from, to, out, in, out}));
    CHECK(!refused(bad));
    for (const std::vector<Rec>& records :
         std::vector<std::vector<Rec>>{{from},
                                       {to},
                                       {out},
                                       {in, in},
                                       {in, out, out},
                                       {in, out, from},
                                       {in, out, to},
                                       {{0, 0, {}}},
                                       {{0, 5, {}}},
                                       {in, {0, 200, {}}},
                                       {{0, kIn, {1}}},
                                       {in, {0, kOut, {1}}},
                                       {in, {(Picoseconds{1} << 62) + 1, kTo, arp_ask()}},
                                       {in, {UINT64_MAX, kFrom, arp_ask()}},
                                       {{0, kIn, {}, 1}},
                                       {in, {0, kOut, {}, 1}},
                                       {in, {0, kTo, arp_ask(), 2}}}) {
        spill(bad, file_of(records));
        CHECK(refused(bad));
    }
    for (const std::uint32_t length : {100u, 0x7FFFFFFFu, 0xFFFFFFFFu}) {
        Bytes huge = file_of({in, from});
        wr32(huge, kHead.size() + 15 + 11, length);
        spill(bad, huge);
        CHECK(refused(bad));
    }
}

// Any bytes may be in the file: it is read or refused, and a run with it goes its way.
void test_garbage() {
    Temp temp("garbage");
    const fs::path file = temp / "run.net", bad = temp / "bad.net";
    record(file, crowded());
    const Bytes good = slurp(file);
    std::mt19937 random(1);
    int read = 0;
    for (int i = 0; i < 1500; i++) {
        Bytes data = good;
        if (i % 3 == 0) {
            data.resize(random() % 200);
            for (auto& b : data)
                b = static_cast<std::uint8_t>(random());
            if (i % 6 == 0)
                put(data, 0, kHead);
        } else if (i % 3 == 1) {
            for (unsigned n = 1 + random() % 4; n--;)
                data[random() % data.size()] = static_cast<std::uint8_t>(random());
        } else {
            std::vector<Rec> records = records_of(good);
            for (unsigned n = 1 + random() % 3; n--;) {
                Rec& r = records[random() % records.size()];
                if (random() % 2)
                    r.at = random() % (4 * kMs);
                else
                    std::swap(r, records[random() % records.size()]);
            }
            data = file_of(records);
        }
        spill(bad, data);
        try {
            Replay replay(bad);
            Console console(*replay.link);
            for (const Step& step : crowded()) {
                console.until(std::max(step.at, console.scheduler.now()));
                replay.link->send(step.frame);
            }
            console.scheduler.advance(20 * kMs);
            replay.link->detached();
            console.attach();
            console.scheduler.advance(20 * kMs);
            replay.link->send(arp_ask());
            CHECK(replay.whys.size() <= 1);
            replay.link->detached();  // before the console and its clock go
            read++;
        } catch (const TestFailure&) {
            throw;
        } catch (const std::runtime_error&) {
        }
    }
    CHECK(read > 100);
}

void test_paths() {
    Temp temp("paths");
    const fs::path file = temp / "mine.txt";
    spill(file, hex("0102030405"));
    CHECK(throws<std::runtime_error>([&] { make_net_recorder(router(), file); }));
    CHECK(slurp(file) == hex("0102030405"));
    CHECK(throws<std::runtime_error>([&] { make_net_recorder(router(), temp.dir); }));
    CHECK(throws<std::runtime_error>([&] { make_net_recorder(router(), temp.dir / "no" / "run.net"); }));
    CHECK(throws<std::runtime_error>([&] { make_net_recorder(router(), {}); }));
    CHECK(refused(temp / "not there"));
    CHECK(refused(temp.dir));
    CHECK(refused(file));
    // A name outside the code page is a name like another.
    const fs::path wide = temp.dir / L"\u7db2.net";
    record(wide, plain());
    CHECK(!refused(wide));
}

}  // namespace

void register_net_record_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["net_record_file"] = test_file;
    tests["net_record_end"] = test_end;
    tests["net_replay"] = test_replay;
    tests["net_replay_alarms"] = test_alarms;
    tests["net_replay_differences"] = test_differences;
    tests["net_replay_missing"] = test_missing;
    tests["net_replay_sessions"] = test_sessions;
    tests["net_replay_order"] = test_order;
    tests["net_replay_killed"] = test_killed;
    tests["net_record_cut"] = test_cut;
    tests["net_replay_trace"] = test_trace;
    tests["net_replay_unasked"] = test_unasked;
    tests["net_record_broken"] = test_broken;
    tests["net_record_garbage"] = test_garbage;
    tests["net_record_paths"] = test_paths;
}
