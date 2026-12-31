// The router's TCP, against a peer built here by hand. Segments are made and read byte by byte, so
// that a fault in the router's own reading and writing does not hide itself.
#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "host/net/packets.h"
#include "host/net/router.h"
#include "host/net/router_tcp.h"
#include "host/net/test_host.h"
#include "test_util.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kMs = 1'000'000'000, kSecond = 1000 * kMs;
constexpr std::uint32_t kMe = 0x0A560002, kFar = 0x5DB8D822, kHost = 0x0A560050;
constexpr unsigned kFin = 1, kSyn = 2, kRst = 4, kPsh = 8, kAck = 16;

Bytes b16(unsigned v) { return {static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)}; }
Bytes b32(std::uint32_t v) {
    return {static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8),
            static_cast<std::uint8_t>(v)};
}
Bytes join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& p : parts)
        out.insert(out.end(), p.begin(), p.end());
    return out;
}
std::uint32_t u16(const Bytes& b, std::size_t at) { return b.at(at) << 8 | b.at(at + 1); }
std::uint32_t u32(const Bytes& b, std::size_t at) { return u16(b, at) << 16 | u16(b, at + 2); }
Bytes text(const std::string& s) { return {s.begin(), s.end()}; }
Bytes slice(const Bytes& b, std::size_t at, std::size_t size) {
    CHECK(at + size <= b.size());
    return {b.data() + at, b.data() + at + size};
}

std::uint16_t sum16(const Bytes& data) {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < data.size(); i++) {
        sum += (i & 1) ? data[i] : data[i] << 8;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum);
}

Bytes pattern(std::size_t size, unsigned seed = 0) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(i * 31 + i / 253 + seed);
    return out;
}

struct Random {
    std::uint64_t state = 0x9E3779B97F4A7C15;
    std::size_t operator()(std::size_t below) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::size_t>(state % below);
    }
};

struct Segment {
    std::uint16_t from = 0, to = 0;
    std::uint32_t seq = 0, ack = 0;
    unsigned flags = 0, window = 65535;
    Bytes data, options;
};

Bytes tcp_bytes(const Segment& s, std::uint32_t from, std::uint32_t to) {
    Bytes t =
        join({b16(s.from), b16(s.to), b32(s.seq), b32(s.ack),
              Bytes{static_cast<std::uint8_t>((5 + s.options.size() / 4) << 4), static_cast<std::uint8_t>(s.flags)},
              b16(s.window), b16(0), b16(0), s.options, s.data});
    put(t, 16, b16(sum16(join({b32(from), b32(to), b16(6), b16(static_cast<unsigned>(t.size())), t}))));
    return t;
}

Segment tcp_read(const Bytes& t, std::uint32_t from, std::uint32_t to) {
    CHECK(t.size() >= 20);
    CHECK(sum16(join({b32(from), b32(to), b16(6), b16(static_cast<unsigned>(t.size())), t})) == 0);
    const std::size_t header = (t[12] >> 4) * 4u;
    CHECK(header >= 20 && header <= t.size());
    Segment s;
    s.from = static_cast<std::uint16_t>(u16(t, 0));
    s.to = static_cast<std::uint16_t>(u16(t, 2));
    s.seq = u32(t, 4);
    s.ack = u32(t, 8);
    s.flags = t[13];
    s.window = u16(t, 14);
    s.options = slice(t, 20, header - 20);
    s.data = slice(t, header, t.size() - header);
    return s;
}

// The other half of a connection, as the test holds it.
struct Far {
    Outside::Stream::State state = Outside::Stream::State::Open;
    Bytes got;                           // what the console's side has handed out
    std::size_t room = ~std::size_t{0};  // how much more it takes
    Bytes give;                          // what it sends, from `given` on
    std::size_t given = 0;
    bool end = false, finished = false, gone = false;
    bool got_after_finish = false;
};

class FakeStream : public Outside::Stream {
public:
    explicit FakeStream(std::shared_ptr<Far> far) : far_(std::move(far)) {}
    FakeStream(const FakeStream&) = delete;
    FakeStream& operator=(const FakeStream&) = delete;
    FakeStream(FakeStream&&) = delete;
    FakeStream& operator=(FakeStream&&) = delete;
    ~FakeStream() override { far_->gone = true; }
    State state() override { return far_->state; }
    std::size_t send(ByteSpan data) override {
        CHECK(far_->state == State::Open);
        const std::size_t n = std::min(data.size(), far_->room);
        far_->room -= n;
        const ByteSpan taken = data.first(n);
        far_->got.insert(far_->got.end(), taken.begin(), taken.end());
        far_->got_after_finish |= far_->finished && n;
        return n;
    }
    std::size_t receive(Bytes& in, std::size_t max) override {
        const std::size_t n = std::min(max, far_->give.size() - far_->given);
        const ByteSpan part = ByteSpan(far_->give).subspan(far_->given, n);
        in.insert(in.end(), part.begin(), part.end());
        far_->given += n;
        return n;
    }
    bool ended() override { return far_->end && far_->given == far_->give.size(); }
    void finish_sending() override { far_->finished = true; }

private:
    std::shared_ptr<Far> far_;
};

// A RouterTcp with its router played by the test.
struct Tcp {
    Picoseconds now = 0;
    std::vector<std::pair<std::uint32_t, Segment>> out;  // from which address, and what
    std::map<std::string, int> drops;
    std::vector<std::shared_ptr<Far>> fars;
    std::vector<std::pair<std::uint32_t, std::uint16_t>> opened;
    Outside::Stream::State next = Outside::Stream::State::Open;
    bool refuse_open = false;
    net::RouterTcp tcp{{[this] { return now; },
                        [this](std::uint8_t protocol, std::uint32_t from, std::uint32_t to, ByteSpan payload) {
                            CHECK(protocol == 6);
                            CHECK(to == kMe);
                            CHECK(payload.size() <= 1480);
                            out.emplace_back(from, tcp_read(Bytes(payload.begin(), payload.end()), from, to));
                        },
                        [this](const std::string& kind) { drops[kind]++; }, [](const std::string&) {}},
                       [this](std::uint32_t address, std::uint16_t port) -> std::unique_ptr<Outside::Stream> {
                           opened.emplace_back(address, port);
                           if (refuse_open)
                               return {};
                           fars.push_back(std::make_shared<Far>());
                           fars.back()->state = next;
                           return std::make_unique<FakeStream>(fars.back());
                       }};

    void raw(const Bytes& segment, std::uint32_t to = kFar) {
        net::Ipv4 ip;
        ip.protocol = 6;
        ip.from = kMe;
        ip.to = to;
        // A buffer of just this size, so that a sanitizer sees a read past its end.
        const auto exact = std::make_unique_for_overwrite<std::uint8_t[]>(segment.size());
        std::ranges::copy(segment, exact.get());
        ip.payload = ByteSpan(exact.get(), segment.size());
        tcp.packet(ip);
    }
    void send(const Segment& s, std::uint32_t to = kFar) { raw(tcp_bytes(s, kMe, to), to); }
    std::vector<Segment> take() {
        std::vector<Segment> segments;
        segments.reserve(out.size());
        for (const auto& [from, s] : out)
            segments.push_back(s);
        out.clear();
        return segments;
    }
    Segment one() {
        const auto segments = take();
        CHECK(segments.size() == 1);
        return segments[0];
    }
    // As the router does it: a tick each millisecond while there is anything.
    void run(Picoseconds time) {
        for (const Picoseconds end = now + time; now < end;) {
            now += std::min(kMs, end - now);
            if (tcp.busy())
                tcp.tick();
        }
    }
    void tick() { run(kMs); }
};

// The console's end of one connection, as far as a test wants it done for it.
struct Peer {
    Tcp& t;
    std::uint16_t port = 50000, to_port = 80;
    std::uint32_t seq = 1000;  // the next of the console's numbers
    std::uint32_t ack = 0;     // the next expected of ours
    unsigned window = 65535;
    std::uint32_t isn = 0, far_isn = 0;

    Segment make(unsigned flags, const Bytes& data = {}) const {
        return {port, to_port, seq, ack, flags, window, data, {}};
    }
    void send(unsigned flags, const Bytes& data = {}) {
        t.send(make(flags, data));
        seq += static_cast<std::uint32_t>(data.size()) + ((flags & kFin) ? 1 : 0);
    }
    void syn(unsigned mss = 1460) {
        isn = seq;
        Segment s{port, to_port, seq, 0, kSyn, window, {}, {}};
        if (mss)
            s.options = join({Bytes{1, 3, 3, 6, 4, 2}, Bytes{2, 4}, b16(mss), Bytes{0, 0}});
        t.send(s);
    }
    // Handshake done; `far` is the other half.
    std::shared_ptr<Far> connect(unsigned mss = 1460) {
        t.take();
        const std::size_t before = t.fars.size();
        syn(mss);
        t.tick();
        const Segment s = t.one();
        CHECK(s.flags == (kSyn | kAck));
        CHECK(s.ack == seq + 1);
        CHECK(t.fars.size() == before + 1);
        far_isn = s.seq;
        ack = s.seq + 1;
        seq++;
        send(kAck);
        CHECK(t.out.empty());
        return t.fars.back();
    }
    // Takes what has come in order and returns the data. It acknowledges nothing by itself.
    Bytes collect() {
        Bytes data;
        for (const Segment& s : t.take()) {
            if (s.to != port || s.from != to_port)
                continue;
            CHECK(!(s.flags & (kRst | kSyn)));
            if (s.seq != ack)
                continue;
            data.insert(data.end(), s.data.begin(), s.data.end());
            ack += static_cast<std::uint32_t>(s.data.size()) + ((s.flags & kFin) ? 1 : 0);
        }
        return data;
    }
};

bool is_reset(const Segment& s) { return (s.flags & kRst) != 0; }

TEST(router_tcp_open) {
    Tcp t;
    CHECK(!t.tcp.busy());
    t.next = Outside::Stream::State::Connecting;
    Peer p{t};
    p.syn();
    CHECK(t.tcp.busy());
    CHECK(t.opened.size() == 1 && t.opened[0].first == kFar && t.opened[0].second == 80);
    // No answer until the outside is there, and a repeated SYN opens nothing.
    t.run(3 * kSecond);
    p.syn();
    t.run(3 * kSecond);
    CHECK(t.out.empty() && t.fars.size() == 1);
    t.fars[0]->state = Outside::Stream::State::Open;
    t.tick();
    CHECK(t.out.size() == 1 && t.out[0].first == kFar);
    Segment s = t.one();
    CHECK(s.flags == (kSyn | kAck) && s.from == 80 && s.to == 50000 && s.ack == 1001);
    CHECK(s.options == (Bytes{2, 4, 0x05, 0xB4}));
    CHECK(s.window == 65535 && s.data.empty());
    const std::uint32_t isn = s.seq;
    // A repeated SYN gets the same answer again.
    p.syn();
    s = t.one();
    CHECK(s.flags == (kSyn | kAck) && s.seq == isn && s.ack == 1001);
    // Unanswered, it comes again after 1, 2, 4, 8, 8... s and then the connection is given up.
    std::vector<Picoseconds> when;
    const Picoseconds start = t.now;
    while (t.tcp.busy()) {
        t.tick();
        CHECK(t.now < start + 100 * kSecond);
        while (when.size() < t.out.size())
            when.push_back(t.now - start);
    }
    CHECK(when.size() == 9);
    Picoseconds expected = 0;
    for (int i = 0; i < 9; i++) {
        expected += std::min(1 << i, 8) * kSecond;
        CHECK(when[i] + 10 * kMs >= expected && when[i] <= expected + 10 * kMs);
        if (i < 8)
            CHECK(t.out[i].second.flags == (kSyn | kAck) && t.out[i].second.seq == isn);
    }
    CHECK(is_reset(t.out[8].second));
    CHECK(t.fars[0]->gone);

    // Refused outside: a reset inside.
    Tcp r;
    r.next = Outside::Stream::State::Connecting;
    Peer q{r};
    q.syn();
    r.tick();
    r.fars[0]->state = Outside::Stream::State::Refused;
    r.tick();
    s = r.one();
    CHECK(s.flags == (kRst | kAck) && s.seq == 0 && s.ack == 1001);
    CHECK(!r.tcp.busy() && r.fars[0]->gone);

    // Refused at once: nothing to open.
    r.refuse_open = true;
    q.syn();
    s = r.one();
    CHECK(s.flags == (kRst | kAck) && s.seq == 0 && s.ack == 1001);
    CHECK(!r.tcp.busy());

    // Never answered outside: never answered inside. The console's repeats open nothing.
    Tcp l;
    l.next = Outside::Stream::State::Connecting;
    Peer k{l};
    k.syn();
    l.tick();
    l.fars[0]->state = Outside::Stream::State::Lost;
    l.tick();
    CHECK(l.out.empty() && l.fars[0]->gone);
    for (int i = 0; i < 4; i++) {
        l.run(3 * kSecond);
        k.syn();
    }
    CHECK(l.out.empty() && l.fars.size() == 1);
    // Another attempt is another connection.
    k.seq = 90000;
    k.syn();
    CHECK(l.fars.size() == 2);
    // And the same numbers again, once the old attempt is long past.
    l.fars[1]->state = Outside::Stream::State::Lost;
    l.run(80 * kSecond);
    CHECK(!l.tcp.busy());
    k.syn();
    CHECK(l.fars.size() == 3);

    // A new SYN with other numbers takes the place of one that waits.
    Tcp n;
    n.next = Outside::Stream::State::Connecting;
    Peer m{n};
    m.syn();
    m.seq = 5000;
    m.syn();
    CHECK(n.fars.size() == 2 && n.fars[0]->gone && !n.fars[1]->gone);
    n.fars[1]->state = Outside::Stream::State::Open;
    n.tick();
    CHECK(n.one().ack == 5001);

    // A wrong acknowledgement of the SYN-ACK is reset, and the connection waits on.
    Tcp w;
    Peer v{w};
    v.syn();
    w.tick();
    const std::uint32_t ours = w.one().seq;
    v.seq++;
    v.ack = ours + 2;
    v.send(kAck);
    s = w.one();
    CHECK(s.flags == kRst && s.seq == ours + 2);
    v.ack = ours;
    v.send(kAck);
    CHECK(is_reset(w.one()));
    v.ack = ours + 1;
    v.send(kAck);
    CHECK(w.out.empty() && !w.fars[0]->gone);
    w.run(20 * kSecond);
    CHECK(w.out.empty());

    // Data may come with the last part of the handshake.
    Tcp x;
    Peer y{x};
    y.syn();
    x.tick();
    y.ack = x.one().seq + 1;
    y.seq++;
    y.send(kAck | kPsh, text("hello"));
    CHECK(x.one().ack == y.seq);
    CHECK(x.fars[0]->got == text("hello"));
}

TEST(router_tcp_data) {
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    // To the outside, and acknowledged at once.
    p.send(kAck | kPsh, pattern(100));
    Segment s = t.one();
    CHECK(s.flags == kAck && s.seq == p.ack && s.ack == p.seq && s.data.empty());
    CHECK(far->got == pattern(100));
    // To the console, in segments of the MSS, in order, with PSH on the last.
    far->give = pattern(4000, 1);
    t.tick();
    CHECK(t.out.size() == 3);
    for (std::size_t i = 0; i < 3; i++) {
        s = t.out[i].second;
        CHECK(s.seq == p.ack + 1460 * i && s.ack == p.seq);
        CHECK(s.flags == (i == 2 ? kAck | kPsh : kAck));
        CHECK(s.data == slice(far->give, 1460 * i, i == 2 ? 4000 - 2920 : 1460));
    }
    CHECK(p.collect() == far->give);
    p.send(kAck);
    t.run(20 * kSecond);
    CHECK(t.out.empty());

    // A smaller MSS is kept to, a larger one not used.
    for (const auto [mss, used] : {std::pair{100u, 100u}, {9000u, 1460u}, {0u, 536u}, {1u, 1u}}) {
        Tcp u;
        Peer q{u};
        auto other = q.connect(mss);
        other->give = pattern(used * 3);
        u.tick();
        CHECK(u.out.size() == 3 && u.out[0].second.data.size() == used);
        CHECK(q.collect() == other->give);
    }

    // What is lost comes again from the last acknowledged byte, later each time.
    Tcp u;
    Peer q{u};
    far = q.connect(1000);
    far->give = pattern(3000, 2);
    u.tick();
    CHECK(u.take().size() == 3);
    u.run(kSecond - 3 * kMs);
    CHECK(u.out.empty());
    u.run(6 * kMs);
    auto again = u.take();
    CHECK(again.size() == 3 && again[0].seq == q.ack && again[0].data == slice(far->give, 0, 1000));
    u.run(2 * kSecond - 6 * kMs);
    CHECK(u.out.empty());
    u.run(12 * kMs);
    CHECK(u.take().size() == 3);
    // A part acknowledged: the timer starts over at 1 s, from the new place.
    q.ack += 1000;
    q.send(kAck);
    CHECK(u.out.empty());
    u.run(kSecond - 3 * kMs);
    CHECK(u.out.empty());
    u.run(6 * kMs);
    again = u.take();
    CHECK(again.size() == 2 && again[0].seq == q.ack && again[0].data == slice(far->give, 1000, 1000));
    // An acknowledgement of what was sent before going back still counts.
    q.ack += 2000;
    q.send(kAck);
    u.run(60 * kSecond);
    CHECK(u.out.empty() && !far->gone);
    // One of what was never sent is answered and ignored.
    q.ack += 50;
    q.send(kAck);
    Segment a = u.one();
    CHECK(a.flags == kAck && a.seq == q.ack - 50);
    q.ack -= 50;

    // An acknowledgement may pass the place we went back to: what follows it is sent at once.
    Tcp g;
    Peer h{g};
    far = h.connect(100);
    far->give = pattern(3000, 7);
    g.run(10 * kMs);
    CHECK(g.take().size() == 30);
    g.run(kSecond - 9 * kMs);
    CHECK(g.take().size() == 8);  // the first of them again
    h.ack += 3000;
    h.send(kAck);
    far->give = pattern(3100, 7);
    g.tick();
    CHECK(g.one().data == slice(far->give, 3000, 100));

    // A window that shuts on what is on its way, and opens: from the oldest again, without waiting.
    Tcp s2;
    Peer j{s2};
    far = j.connect(1000);
    far->give = pattern(2000, 8);
    s2.tick();
    CHECK(s2.take().size() == 2);
    j.window = 0;
    j.send(kAck);
    s2.tick();
    CHECK(s2.out.empty());
    j.window = 65535;
    j.send(kAck);
    s2.tick();
    CHECK(j.collect() == far->give);

    // No more in flight than the console's window.
    Tcp w;
    Peer r{w};
    r.window = 2500;
    far = r.connect(1000);
    far->give = pattern(10'000, 3);
    w.tick();
    auto segments = w.take();
    CHECK(segments.size() == 3 && segments[2].data.size() == 500);
    w.run(100 * kMs);
    CHECK(w.out.empty());
    r.ack += 1000;
    r.send(kAck);
    w.tick();
    CHECK(w.one().data == slice(far->give, 2500, 1000));
    // A window that has shrunk below what is in flight: nothing more.
    r.window = 1;
    r.ack += 1000;
    r.send(kAck);
    w.run(100 * kMs);
    CHECK(w.out.empty());
    // An old segment does not bring back an old window.
    Segment old = r.make(kAck);
    old.seq--;
    old.window = 65535;
    w.send(old);
    w.take();
    w.run(100 * kMs);
    CHECK(w.out.empty());

    // What is not acknowledged does not pile up: 64 KB is taken from the outside at most.
    Tcp x;
    Peer v{x};
    far = v.connect();
    far->give = pattern(300'000, 4);
    x.run(100 * kMs);
    CHECK(far->given <= 65536);
    Bytes all;
    for (int i = 0; i < 200 && all.size() < far->give.size(); i++) {
        const Bytes part = v.collect();
        all.insert(all.end(), part.begin(), part.end());
        v.send(kAck);
        x.run(10 * kMs);
    }
    CHECK(all == far->give);
}

TEST(router_tcp_receive) {
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    const Bytes data = pattern(3000);
    const std::uint32_t start = p.seq;
    const auto part = [&](std::size_t at, std::size_t size) {
        Segment s = p.make(kAck, slice(data, at, size));
        s.seq = start + static_cast<std::uint32_t>(at);
        t.send(s);
        return t.one();
    };
    CHECK(part(0, 500).ack == start + 500);
    CHECK(part(1000, 500).ack == start + 500);  // ahead: dropped, and the gap said again
    CHECK(part(0, 500).ack == start + 500);     // doubled
    CHECK(part(200, 500).ack == start + 700);   // overlapping
    CHECK(part(100, 100).ack == start + 700);   // inside what is there
    CHECK(part(700, 800).ack == start + 1500);
    CHECK(far->got == slice(data, 0, 1500));
    // A broken one is not looked at.
    Segment s = p.make(kAck, slice(data, 1500, 100));
    s.seq = start + 1500;
    Bytes bad = tcp_bytes(s, kMe, kFar);
    bad.back() ^= 1;
    t.raw(bad);
    t.raw(slice(tcp_bytes(s, kMe, kFar), 0, 19));
    t.raw({});
    for (const unsigned words : {4u, 15u}) {  // too small, and past the end
        Bytes wrong = slice(tcp_bytes(s, kMe, kFar), 0, 40);
        wrong[12] = static_cast<std::uint8_t>(words << 4);
        put(wrong, 16, b16(0));
        put(wrong, 16, b16(sum16(join({b32(kMe), b32(kFar), b16(6), b16(40), wrong}))));
        t.raw(wrong);
    }
    for (const Bytes& options : {Bytes{2, 0, 0, 0}, Bytes{2, 9, 0, 0}, Bytes{1, 1, 1, 8}}) {
        Segment o = s;
        o.options = options;
        t.send(o);
    }
    CHECK(t.out.empty() && t.drops["a broken TCP segment"] == 8);
    CHECK(far->got.size() == 1500);
    // Without an acknowledgement nothing counts.
    s.flags = kPsh;
    t.send(s);
    CHECK(t.out.empty() && far->got.size() == 1500);

    // A keep-alive, with a byte of the past or with none.
    s = p.make(kAck);
    s.seq = start + 1499;
    t.send(s);
    CHECK(t.one().ack == start + 1500);
    s.data = {0};
    t.send(s);
    CHECK(t.one().ack == start + 1500);
    CHECK(far->got.size() == 1500);

    // The outside takes no more: the window goes down to nothing.
    far->room = 0;
    p.seq = start + 1500;
    std::size_t sent = 0;
    Segment last;
    for (int i = 0; i < 100; i++) {
        p.send(kAck, pattern(1460, 9));
        sent += 1460;
        last = t.one();
        if (last.window == 0)
            break;
        CHECK(last.ack == p.seq);
        CHECK(last.window == 65535 - sent);
    }
    CHECK(last.window == 0 && last.ack == start + 1500 + 65535);
    p.seq = last.ack;
    // A probe of the closed window is answered, its byte not taken.
    s = p.make(kAck, {7});
    t.send(s);
    Segment a = t.one();
    CHECK(a.window == 0 && a.ack == p.seq);
    // A FIN behind a shut window is not taken either.
    t.send(p.make(kAck | kFin));
    CHECK(t.one().ack == p.seq);
    s = p.make(kAck | kFin, {7});
    t.send(s);
    CHECK(t.one().ack == p.seq);
    t.run(10 * kSecond);
    CHECK(t.out.empty());
    // A little room is not worth saying; room for a segment is.
    far->room = 100;
    t.tick();
    CHECK(t.out.empty());
    far->room = 5000;
    t.tick();
    a = t.one();
    CHECK(a.flags == kAck && a.window == 5100 && a.ack == p.seq);
    far->room = ~std::size_t{0};
    t.tick();
    CHECK(t.one().window == 65535);
    CHECK(far->got.size() == 1500 + 65535 && !far->finished);
    t.run(kSecond);
    CHECK(t.out.empty());
}

TEST(router_tcp_zero_window) {
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    p.window = 0;
    p.send(kAck);
    far->give = pattern(3000);
    t.run(kSecond - 3 * kMs);
    CHECK(t.out.empty());
    t.run(6 * kMs);
    Segment s = t.one();
    CHECK(s.seq == p.ack && s.data == slice(far->give, 0, 1));
    // Answered, it goes on for as long as it takes, at most every 8 s.
    int probes = 0;
    for (int i = 0; i < 600; i++) {
        t.run(kSecond);
        for (const Segment& probe : t.take()) {
            CHECK(probe.seq == p.ack && probe.data.size() == 1);
            probes++;
            p.send(kAck);
        }
    }
    CHECK(probes > 70 && probes < 80 && !far->gone);
    // It opens: the rest follows at once.
    p.window = 65535;
    p.send(kAck);
    t.tick();
    CHECK(p.collect() == far->give);
    p.send(kAck);
    // A probe whose byte is taken after all.
    p.window = 0;
    p.send(kAck);
    far->give = join({far->give, text("xy")});
    t.run(kSecond + 5 * kMs);
    CHECK(t.one().data == text("x"));
    p.ack++;
    p.window = 65535;
    p.send(kAck);
    t.tick();
    CHECK(t.one().data == text("y"));
    p.ack++;
    p.send(kAck);
    // Nobody answers the probes: given up.
    p.window = 0;
    p.send(kAck);
    far->give.push_back('z');
    t.run(100 * kSecond);
    CHECK(far->gone && is_reset(t.take().back()) && !t.tcp.busy());
    // A closed window with nothing to send: no probes.
    Tcp u;
    Peer q{u};
    q.window = 0;
    far = q.connect();
    u.run(100 * kSecond);
    CHECK(u.out.empty() && !far->gone);
    // Only the end to say: that is probed with too.
    far->end = true;
    u.run(kSecond + 5 * kMs);
    CHECK(u.one().flags == (kFin | kAck));
}

void test_close_console_first() {
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    far->room = 3;
    p.send(kAck | kFin, text("request"));
    Segment s = t.one();
    CHECK(s.flags == kAck && s.ack == p.seq);
    t.run(kSecond);
    CHECK(!far->finished);  // not before all data is taken
    far->room = 100;
    t.tick();
    CHECK(far->finished && far->got == text("request") && !far->got_after_finish && !far->gone);
    t.take();
    // The FIN again, and the data again: acknowledged, nothing new.
    Segment repeat = p.make(kAck | kFin, text("request"));
    repeat.seq -= 8;
    t.send(repeat);
    CHECK(t.one().ack == p.seq);
    // Nothing comes behind a FIN.
    p.send(kAck, text("more"));
    CHECK(t.one().ack == p.seq - 4);
    p.seq -= 4;
    CHECK(far->got == text("request"));
    // Half closed: the outside still talks, then ends.
    far->give = text("answer");
    t.tick();
    CHECK(p.collect() == text("answer"));
    p.send(kAck);
    far->end = true;
    t.tick();
    s = t.one();
    CHECK(s.flags == (kFin | kAck) && s.seq == p.ack && s.data.empty());
    // Lost: it comes again.
    t.run(kSecond + 3 * kMs);
    CHECK(t.one().flags == (kFin | kAck));
    CHECK(!far->gone);
    p.ack++;
    p.send(kAck);
    t.tick();
    CHECK(far->gone && !t.tcp.busy() && t.out.empty());
    // Gone altogether: what comes late is reset.
    p.send(kAck);
    s = t.one();
    CHECK(s.flags == kRst && s.seq == p.ack);
}

// A FIN may come with data that is all taken already.
void test_close_again() {
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    p.send(kAck, text("abc"));
    p.seq -= 3;
    p.send(kAck | kFin, text("abc"));
    t.tick();
    CHECK(far->got == text("abc") && far->finished);
}

TEST(router_tcp_close_outside) {
    Tcp t;
    Peer p{t};
    auto far = p.connect(1000);
    far->give = text("bye");
    far->end = true;
    t.tick();
    Segment s = t.one();
    CHECK(s.flags == (kFin | kPsh | kAck) && s.data == text("bye"));
    p.ack += 3;
    p.send(kAck);  // the data but not the FIN
    t.run(kSecond + 3 * kMs);
    s = t.one();
    CHECK(s.flags == (kFin | kAck) && s.seq == p.ack && s.data.empty());
    p.ack++;
    p.send(kAck);
    t.tick();
    CHECK(!far->gone && !far->finished && t.tcp.busy());
    // Half closed the other way: the console still sends.
    p.send(kAck, text("still here"));
    CHECK(t.one().ack == p.seq);
    CHECK(far->got == text("still here"));
    t.run(60 * kSecond);
    CHECK(t.out.empty());
    p.send(kAck | kFin);
    s = t.one();
    CHECK(s.flags == kAck && s.ack == p.seq && s.seq == p.ack);
    t.tick();
    CHECK(far->finished && far->gone);
    // The last acknowledgement lost: the console's FIN again, for a short time.
    CHECK(t.tcp.busy());
    Segment fin = p.make(kAck | kFin);
    fin.seq--;
    t.send(fin);
    s = t.one();
    CHECK(s.flags == kAck && s.ack == p.seq);
    t.run(3 * kSecond);
    CHECK(!t.tcp.busy() && t.out.empty());

    // A FIN with no room behind the data goes after it.
    Tcp u;
    Peer q{u};
    q.window = 10;
    far = q.connect();
    far->give = pattern(10);
    far->end = true;
    u.tick();
    s = u.one();
    CHECK(s.flags == (kPsh | kAck) && s.data.size() == 10);
    q.ack += 10;
    q.send(kAck);
    u.tick();
    CHECK(u.one().flags == (kFin | kAck));

    // Both at once.
    Tcp w;
    Peer r{w};
    far = r.connect();
    far->end = true;
    w.tick();
    CHECK(w.one().flags == (kFin | kAck));
    r.send(kAck | kFin);  // does not acknowledge ours
    s = w.one();
    CHECK(s.flags == kAck && s.ack == r.seq);
    w.tick();
    CHECK(far->finished && !far->gone);
    r.ack++;
    r.send(kAck);
    w.tick();
    CHECK(far->gone);

    // A new connection on the same ports while the old one waits its short time.
    Tcp x;
    Peer v{x};
    far = v.connect();
    far->end = true;
    x.tick();
    x.take();
    v.ack++;
    v.send(kAck | kFin);
    x.tick();
    CHECK(far->gone && x.tcp.busy());
    x.take();
    v.seq += 100'000;
    CHECK(v.connect() != far);
}

TEST(router_tcp_reset) {
    // The console's reset, in each state.
    for (int state = 0; state < 6; state++) {
        Tcp t;
        Peer p{t};
        std::shared_ptr<Far> far;
        if (state == 0) {
            t.next = Outside::Stream::State::Connecting;
            p.syn();
            far = t.fars[0];
            p.seq++;
        } else if (state == 1) {
            p.syn();
            t.tick();
            far = t.fars[0];
            p.ack = t.one().seq + 1;
            p.seq++;
        } else {
            far = p.connect();
            if (state == 3 || state == 5) {
                if (state == 5)
                    far->room = 0;
                p.send(kAck | kFin, text("x"));
                t.tick();
            }
            if (state == 4 || state == 5) {
                far->end = true;
                t.tick();
            }
            t.take();
        }
        // Outside the window it is ignored.
        for (const std::uint32_t off : {0xFFFFFFFFu, 65535u, 0x40000000u}) {
            Segment s = p.make(kRst);
            s.seq += off;
            t.send(s);
        }
        CHECK(t.out.empty() && !far->gone && t.tcp.busy());
        p.send(kRst);
        CHECK(t.out.empty() && far->gone && !t.tcp.busy());
    }
    // Inside the window, though not at its start.
    Tcp t;
    Peer p{t};
    auto far = p.connect();
    Segment s = p.make(kRst | kAck);
    s.seq += 30'000;
    t.send(s);
    CHECK(far->gone && !t.tcp.busy());
    // With the window shut, only the exact number.
    far = p.connect();
    far->room = 0;
    for (int i = 0; i < 45; i++)
        p.send(kAck, pattern(1460));
    t.take();
    p.seq -= 45 * 1460 - 65535;
    s = p.make(kRst);
    s.seq++;
    t.send(s);
    CHECK(!far->gone);
    p.send(kRst);
    CHECK(far->gone);

    // No connection: a reset with the numbers RFC 9293 asks for, and none for a reset.
    s = {1, 2, 500, 900, kAck, 100, text("abc"), {}};
    t.send(s);
    Segment a = t.one();
    CHECK(a.flags == kRst && a.seq == 900 && a.from == 2 && a.to == 1 && a.data.empty());
    s.flags = kFin;
    t.send(s);
    a = t.one();
    CHECK(a.flags == (kRst | kAck) && a.seq == 0 && a.ack == 504);
    s.flags = kSyn | kAck;
    t.send(s);
    CHECK(t.one().flags == kRst);
    s.flags = kRst;
    t.send(s);
    s.flags = kRst | kAck;
    t.send(s);
    s.flags = kRst | kSyn;
    t.send(s);
    CHECK(t.out.empty() && !t.tcp.busy());
    s.flags = kSyn | kFin;
    t.send(s);
    CHECK(t.out.empty() && !t.tcp.busy() && t.drops["a TCP SYN with other flags"] == 1);

    // A SYN into an open connection changes nothing: the console is told where it stands.
    far = p.connect();
    const std::size_t opened = t.fars.size();
    s = p.make(kSyn);
    s.seq = 77'000;
    s.ack = 0;
    t.send(s);
    a = t.one();
    CHECK(a.flags == kAck && a.seq == p.ack && a.ack == p.seq);
    CHECK(t.fars.size() == opened && !far->gone);
    s.seq = p.isn;
    t.send(s);
    CHECK(t.one().flags == kAck && !far->gone);

    // Reset from outside with nothing on its way: passed on at once.
    far->state = Outside::Stream::State::Lost;
    t.tick();
    a = t.one();
    CHECK(a.flags == (kRst | kAck) && a.seq == p.ack && a.ack == p.seq);
    CHECK(far->gone && !t.tcp.busy());
    // And before the console has had its answer.
    Tcp u;
    Peer q{u};
    q.syn();
    u.tick();
    u.take();
    u.fars[0]->state = Outside::Stream::State::Lost;
    u.tick();
    CHECK(is_reset(u.one()) && !u.tcp.busy());
    // Found out while the console's data is handed on: nothing is sent to a lost stream.
    far = q.connect();
    far->state = Outside::Stream::State::Lost;
    q.send(kAck, text("x"));
    u.tick();
    CHECK(is_reset(u.take().back()) && far->gone);
}

// The outside resets once it has sent all, and the console is still reading: what came before the reset gets there.
TEST(router_tcp_reset_after_data) {
    Tcp t;
    Peer p{t};
    p.window = 4096;
    auto far = p.connect();
    const Bytes all = pattern(100'000);
    far->give = all;
    Bytes got;
    // The first segment sent after the reset is lost, too.
    bool dropped = false;
    while (got.size() < all.size()) {
        CHECK(t.now < 60 * kSecond);
        t.tick();
        if (far->given == all.size())
            far->state = Outside::Stream::State::Lost;
        if (far->state == Outside::Stream::State::Lost && !dropped && !t.out.empty()) {
            CHECK(all.size() - got.size() > 50'000);
            t.take();
            dropped = true;
            continue;
        }
        const Bytes more = p.collect();
        got.insert(got.end(), more.begin(), more.end());
        if (!more.empty())
            p.send(kAck);
    }
    CHECK(dropped && got == all);
    t.tick();
    Segment a = t.one();
    CHECK(a.flags == (kRst | kAck) && a.seq == p.ack && a.ack == p.seq);
    CHECK(far->gone && !t.tcp.busy());

    // A console that says more, or ends its way, is told at once.
    for (const bool fin : {false, true}) {
        far = p.connect();
        far->give = pattern(5000);
        t.tick();
        t.take();
        far->state = Outside::Stream::State::Lost;
        t.tick();
        CHECK(!far->gone);
        p.send(fin ? kAck | kFin : kAck, fin ? Bytes{} : text("x"));
        t.tick();
        CHECK(is_reset(t.take().back()) && far->gone && !t.tcp.busy());
    }
    // One that no longer answers does not hold the connection.
    far = p.connect();
    far->give = pattern(5000);
    t.tick();
    far->state = Outside::Stream::State::Lost;
    t.run(100 * kSecond);
    CHECK(is_reset(t.take().back()) && far->gone && !t.tcp.busy());
}

TEST(router_tcp_limits) {
    Tcp t;
    std::vector<Peer> peers;
    for (int i = 0; i < 256; i++) {
        peers.push_back({t, static_cast<std::uint16_t>(1000 + i)});
        peers.back().connect();
    }
    Peer extra{t, 5000};
    extra.syn();
    Segment s = t.one();
    CHECK(s.flags == (kRst | kAck) && s.ack == extra.seq + 1);
    CHECK(t.fars.size() == 256);
    CHECK(t.drops["a TCP connection, with too many open already"] == 1);
    // All have something to send: not more goes in a millisecond than the adapter's queue can take.
    for (auto& far : t.fars)
        far->give = pattern(5000);
    std::size_t total = 0;
    for (int i = 0; i < 500; i++) {
        t.take();
        t.tick();
        CHECK(t.out.size() <= 8);
        total += t.out.size();
    }
    CHECK(total == 256 * 4);
    // Every one has had its turn.
    for (const auto& far : t.fars)
        CHECK(far->given == 5000);
    // The same when they all give up at once: each gets its reset.
    std::size_t resets = 0;
    for (int i = 0; t.tcp.busy(); i++) {
        CHECK(i < 100'000);
        t.take();
        t.tick();
        CHECK(t.out.size() <= 8);
        for (const auto& [from, segment] : t.out)
            resets += is_reset(segment);
    }
    CHECK(resets == 256);
    for (const auto& far : t.fars)
        CHECK(far->gone);

    // One that always has something to send does not keep another from its turn.
    Tcp v;
    Peer first{v, 1};
    Peer second{v, 2};
    auto a_far = first.connect();
    auto b_far = second.connect();
    a_far->give = pattern(1'000'000);
    b_far->give = pattern(1'000'000);
    Bytes a_got;
    Bytes b_got;
    for (int i = 0; i < 20; i++) {
        v.tick();
        const auto segments = v.take();
        for (Peer* p : {&first, &second}) {
            for (const Segment& segment : segments) {
                if (segment.to == p->port && segment.seq == p->ack)
                    p->ack += static_cast<std::uint32_t>(segment.data.size());
            }
            p->send(kAck);
        }
    }
    CHECK(a_far->given > 100'000 && b_far->given > 100'000);

    // An old connection that only waits makes room.
    Tcp u;
    for (int i = 0; i < 256; i++) {
        Peer p{u, static_cast<std::uint16_t>(1000 + i)};
        auto far = p.connect();
        if (i == 7) {
            far->end = true;
            u.tick();
            u.take();
            p.ack++;
            p.send(kAck | kFin);
            u.tick();
            u.take();
        }
    }
    Peer q{u, 5000};
    q.connect();
    CHECK(u.drops.empty());

    // So does an attempt that was never answered outside.
    Tcp n;
    n.next = Outside::Stream::State::Connecting;
    Peer unanswered{n, 900};
    unanswered.syn();
    n.fars[0]->state = Outside::Stream::State::Lost;
    n.tick();
    n.next = Outside::Stream::State::Open;
    for (int i = 0; i < 256; i++)
        Peer{n, static_cast<std::uint16_t>(1000 + i)}.connect();
    CHECK(n.drops.empty());

    // Quiet for 2 hours: given up. Anything from either side starts the time again.
    Tcp w;
    Peer r{w};
    auto far = r.connect();
    w.run(7000 * kSecond);
    r.send(kAck);
    w.run(7000 * kSecond);
    far->give = text("x");
    w.tick();
    CHECK(r.collect() == text("x"));
    r.send(kAck);
    w.run(7199 * kSecond);
    CHECK(!far->gone && w.out.empty());
    w.run(2 * kSecond);
    CHECK(far->gone && is_reset(w.one()) && !w.tcp.busy());

    // Unplugged: every one goes, without a word.
    Peer a{w, 1};
    Peer b{w, 2};
    auto one = a.connect();
    auto two = b.connect();
    two->give = pattern(3000);
    w.tick();
    w.take();
    w.tcp.close_all();
    CHECK(one->gone && two->gone && !w.tcp.busy() && w.out.empty());
    w.run(20 * kSecond);
    CHECK(w.out.empty());

    // The same ports to another address are another connection.
    Peer c{w, 1};
    c.connect();
    w.send(c.make(kSyn), kFar + 1);
    CHECK(w.opened.back().first == kFar + 1);
    w.tick();
    CHECK(w.out.size() == 1 && w.out[0].first == kFar + 1);
}

// Some hundred KB each way over a link that loses, doubles and reorders, with numbers that wrap.
TEST(router_tcp_soak) {
    for (std::uint64_t seed = 1; seed <= 6; seed++) {
        Tcp t;
        Random random;
        random.state ^= seed * 0x123456789;
        for (int i = 0; i < 8; i++)
            random(2);
        t.now = (0x1'0000'0000ull - 50'000) * 4'000'000;  // our numbers start 50,000 before 2^32
        Peer p{t};
        p.seq = 0xFFFFFFFF - 60'000;
        const unsigned mss = seed % 3 == 0 ? 300 : 1460;
        auto far = p.connect(mss);
        CHECK(p.far_isn > 0xFFFF0000);
        const Bytes up = pattern(300'000, 5);
        const Bytes down = pattern(300'000, static_cast<unsigned>(seed));
        far->give = down;
        far->end = true;

        const std::uint32_t start = p.seq;
        std::size_t acked = 0;
        std::size_t sent = 0;  // of `up`; its FIN is one more
        std::size_t far_window = 65535;
        bool got_fin = false;
        Bytes got;
        Picoseconds quiet = t.now;
        std::deque<Bytes> wire;  // to the router
        const auto transmit = [&](const Segment& s) {
            if (random(100) < 8)
                return;
            wire.push_back(tcp_bytes(s, kMe, kFar));
            if (random(100) < 5)
                wire.emplace_back(wire.back());
            if (wire.size() > 1 && random(100) < 10)
                std::swap(wire[wire.size() - 1], wire[wire.size() - 2]);
        };
        const auto finished = [&] { return got_fin && acked == up.size() + 1 && far->gone; };
        for (int round = 0; !finished(); round++) {
            CHECK(round < 2'000'000);
            CHECK(t.tcp.busy() || got_fin);
            if (random(4) == 0 && !far->gone)
                far->room = random(8) == 0 ? 0 : random(20'000);
            // The console sends what the window allows.
            while (sent < up.size() && sent < acked + far_window && random(8)) {
                const std::size_t size =
                    std::min({up.size() - sent, std::size_t{1 + random(1460)}, acked + far_window - sent});
                Segment s = p.make(kAck, slice(up, sent, size));
                s.seq = start + static_cast<std::uint32_t>(sent);
                transmit(s);
                sent += size;
            }
            if (sent == up.size() && acked <= up.size() && random(8) == 0) {
                Segment s = p.make(kAck | kFin);
                s.seq = start + static_cast<std::uint32_t>(up.size());
                transmit(s);
            }
            while (!wire.empty()) {
                const Bytes s = wire.front();
                wire.pop_front();
                t.raw(s);
            }
            t.tick();
            bool answer = false;
            for (const Segment& s : t.take()) {
                CHECK(s.data.size() <= mss);
                if (random(100) < 8)
                    continue;
                if (is_reset(s)) {
                    // Only once the connection is over and the console has not heard so.
                    CHECK(far->gone && far->finished && got_fin);
                    acked = up.size() + 1;
                    continue;
                }
                const std::size_t a = static_cast<std::uint32_t>(s.ack - start);
                CHECK(a <= up.size() + 1);  // never more than was sent
                if (a >= acked) {
                    if (a > acked)
                        quiet = t.now;
                    acked = a;
                    sent = std::max(sent, std::min(acked, up.size()));
                    far_window = s.window;
                }
                if (!s.data.empty() || (s.flags & kFin)) {
                    answer = true;
                    if (s.seq == p.ack && !got_fin) {
                        got.insert(got.end(), s.data.begin(), s.data.end());
                        p.ack += static_cast<std::uint32_t>(s.data.size());
                        if (s.flags & kFin) {
                            p.ack++;
                            got_fin = true;
                        }
                    }
                }
            }
            if (answer || random(50) == 0) {
                Segment s = p.make(kAck);
                s.seq = start + static_cast<std::uint32_t>(std::max(sent, std::min(acked, up.size() + 1)));
                transmit(s);
            }
            // The console's own retransmission, and its probe of a closed window.
            if (t.now - quiet > 300 * kMs) {
                quiet = t.now;
                sent = std::min(acked, up.size());
                if (far_window == 0 && sent < up.size()) {
                    Segment s = p.make(kAck, slice(up, sent, 1));
                    s.seq = start + static_cast<std::uint32_t>(sent);
                    transmit(s);
                }
            }
        }
        CHECK(got == down);
        CHECK(far->got == up);
        CHECK(far->finished && !far->got_after_finish);
    }
}

TEST(router_tcp_garbage) {
    Tcp t;
    Random random;
    std::deque<Peer> peers;
    for (int round = 0; round < 200'000; round++) {
        if (peers.size() < 4 || random(500) == 0) {
            Peer p{t, static_cast<std::uint16_t>(1000 + random(6))};
            p.seq = static_cast<std::uint32_t>(random(0x100000000));
            p.syn();
            p.seq++;
            t.tick();
            for (const Segment& s : t.take()) {
                if ((s.flags & kSyn) && s.to == p.port)
                    p.ack = s.seq + 1;
            }
            p.send(kAck);
            if (peers.size() == 8)
                peers.pop_front();
            peers.push_back(p);
        }
        Peer& p = peers[random(peers.size())];
        const auto any = static_cast<unsigned>(random(64));
        Segment s = p.make(random(8) ? (kAck | any) & ~(kRst | kSyn) : any);
        const std::uint32_t near[] = {0, 1, 0xFFFFFFFF, 1460, 65535, 65536, 0x80000000};
        if (random(4) == 0)
            s.seq += near[random(7)];
        if (random(4) == 0)
            s.ack += near[random(7)];
        s.window = static_cast<unsigned>(random(3) ? 65535 : random(3));
        if (random(3) == 0)
            s.data = pattern(random(100));
        if (random(10) == 0) {
            s.options.resize(4 * random(11));
            for (auto& b : s.options)
                b = static_cast<std::uint8_t>(random(3) ? random(5) : random(256));
        }
        Bytes bytes = tcp_bytes(s, kMe, kFar);
        if (random(10) == 0) {
            bytes[random(bytes.size())] = static_cast<std::uint8_t>(random(256));
            if (random(2)) {
                put(bytes, 16, b16(0));
                put(bytes, 16,
                    b16(sum16(join({b32(kMe), b32(kFar), b16(6), b16(static_cast<unsigned>(bytes.size())), bytes}))));
            }
        }
        if (random(30) == 0)
            bytes.resize(random(bytes.size() + 1));
        t.raw(bytes);
        if (!t.fars.empty() && random(50) == 0) {
            Far& far = *t.fars[t.fars.size() - 1 - random(std::min<std::size_t>(8, t.fars.size()))];
            switch (random(5)) {
            case 0: {
                const Bytes more = pattern(random(5000));
                far.give.insert(far.give.end(), more.begin(), more.end());
                break;
            }
            case 1: far.end = true; break;
            case 2: far.room = random(1000); break;
            case 3: far.room = ~std::size_t{0}; break;
            default: far.state = random(4) ? Outside::Stream::State::Open : Outside::Stream::State::Lost;
            }
        }
        if (random(4) == 0)
            t.run(random(100) ? kMs : 10 * kSecond);
        t.take();
    }
    t.run(9000 * kSecond);
    CHECK(!t.tcp.busy());
}

// What the test host answers to these bytes, fed in pieces of `piece`.
std::string answer_to(const std::string& request, std::size_t piece = 1000, bool finish = false) {
    auto host = net::open_test_host(80);
    CHECK(host != nullptr);
    CHECK(host->state() == Outside::Stream::State::Open);
    const Bytes bytes = text(request);
    for (std::size_t at = 0; at < bytes.size(); at += piece) {
        const std::size_t size = std::min(piece, bytes.size() - at);
        CHECK(host->send(ByteSpan(bytes.data() + at, size)) == size);
    }
    if (finish)
        host->finish_sending();
    Bytes out;
    while (host->receive(out, 7)) {
    }
    if (!out.empty())
        CHECK(host->ended());
    return {out.begin(), out.end()};
}

std::string body_of(const std::string& answer) {
    const auto at = answer.find("\r\n\r\n");
    CHECK(at != std::string::npos);
    return answer.substr(at + 4);
}

TEST(router_tcp_test_host) {
    CHECK(net::open_test_host(81) == nullptr);
    CHECK(net::open_test_host(443) == nullptr);
    CHECK(net::open_test_host(0) == nullptr);
    const std::string page = answer_to("GET / HTTP/1.1\r\nHost: test.vitaemu\r\n\r\n");
    CHECK(page.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(page.find("\r\nContent-Type: text/html; charset=utf-8\r\n") != std::string::npos);
    CHECK(page.find("\r\nConnection: close\r\n") != std::string::npos);
    CHECK(page.find("Date:") == std::string::npos);
    const std::string body = body_of(page);
    CHECK(page.find("\r\nContent-Length: " + std::to_string(body.size()) + "\r\n") != std::string::npos);
    CHECK(body.find("VitaEMU") != std::string::npos && body.find("test host") != std::string::npos);
    CHECK(body.find("<script") == std::string::npos && body.find("<img") == std::string::npos);
    CHECK(answer_to("GET / HTTP/1.0\r\n\r\n", 1) == page);
    CHECK(answer_to("GET /?a=1 HTTP/1.1\r\n\r\n", 3) == page);
    CHECK(answer_to("GET http://test.vitaemu/ HTTP/1.1\r\n\r\n") == page);
    CHECK(answer_to("GET / HTTP/1.1\nHost: x\n\n") == page);
    CHECK(answer_to("HEAD / HTTP/1.1\r\n\r\n") == page.substr(0, page.size() - body.size()));
    const std::string missing = answer_to("GET /favicon.ico HTTP/1.1\r\n\r\n");
    CHECK(missing.rfind("HTTP/1.1 404 Not Found\r\n", 0) == 0);
    CHECK(missing.find("\r\nContent-Length: " + std::to_string(body_of(missing).size()) + "\r\n") != std::string::npos);
    CHECK(answer_to("HEAD /x HTTP/1.1\r\n\r\n") == missing.substr(0, missing.find("\r\n\r\n") + 4));
    const std::string other = answer_to("POST / HTTP/1.1\r\nContent-Length: 3\r\n\r\nabc");
    CHECK(other.rfind("HTTP/1.1 405 Method Not Allowed\r\n", 0) == 0);
    CHECK(other.find("\r\nAllow: GET, HEAD\r\n") != std::string::npos);
    for (const char* bad : {"GET /\r\n\r\n", "GET / HTTP/2.0\r\n\r\n", "\r\n\r\n", "GET  / HTTP/1.1\r\n\r\n",
                            "GET x HTTP/1.1\r\n\r\n", " / HTTP/1.1\r\n\r\n", "GET / HTTP/1.1 x\r\n\r\n", "GET\r\n\r\n"})
        CHECK(answer_to(bad).rfind("HTTP/1.1 400 Bad Request\r\n", 0) == 0);
    // Not finished: no answer yet; ended by the console, or too long, refused.
    CHECK(answer_to("GET / HTTP/1.1\r\nHost: x\r\n").empty());
    CHECK(answer_to("GET / HTTP/1.1\r\n", 1000, true).rfind("HTTP/1.1 400", 0) == 0);
    CHECK(answer_to(std::string(9000, 'a'), 100).rfind("HTTP/1.1 400", 0) == 0);
    CHECK(answer_to("GET / HTTP/1.1\r\nX: " + std::string(9000, 'a') + "\r\n\r\n").rfind("HTTP/1.1 400", 0) == 0);
    // Nothing asked: the end, without a word.
    auto host = net::open_test_host(80);
    Bytes out;
    CHECK(!host->ended() && host->receive(out, 100) == 0);
    host->finish_sending();
    CHECK(host->ended() && host->receive(out, 100) == 0);
    // Any bytes.
    Random random;
    for (int round = 0; round < 3000; round++) {
        std::string r = random(2) ? "GET / HTTP/1.1\r\n\r\n" : "HEAD /a HTTP/1.0\n\n";
        for (std::size_t n = 1 + random(6); n; n--)
            r[random(r.size())] = random(3) ? "\r\n /:?"[random(6)] : static_cast<char>(random(256));
        answer_to(r, 1 + random(20), random(2));
    }
}

// Once through a whole router, from the console's frames to the test host's page.
TEST(router_tcp_page) {
    Scheduler scheduler;
    Router router([](const std::string&) {});
    std::vector<Segment> got;
    router.on_frame = [&](ByteSpan f) {
        const Bytes frame(f.begin(), f.end());
        CHECK(u16(frame, 12) == 0x0800 && frame.at(23) == 6 && u32(frame, 26) == kHost && u32(frame, 30) == kMe);
        CHECK(slice(frame, 6, 6) == hex("02000a560050"));
        got.push_back(tcp_read(slice(frame, 34, u16(frame, 16) - 20), kHost, kMe));
    };
    router.attached(scheduler, {});
    std::uint32_t seq = 0x7000;
    std::uint32_t ack = 0;
    const auto frame_of = [](const Segment& s) {
        const Bytes t = tcp_bytes(s, kMe, kHost);
        Bytes ip = join({Bytes{0x45, 0}, b16(static_cast<unsigned>(20 + t.size())), b16(1), b16(0), Bytes{64, 6},
                         b16(0), b32(kMe), b32(kHost)});
        put(ip, 10, b16(sum16(ip)));
        return join({hex("02000a560050"), hex("02aabbccddee"), b16(0x0800), ip, t});
    };
    const auto send = [&](unsigned flags, const Bytes& data = {}) {
        router.send(frame_of({40000, 80, seq, ack, flags, 65535, data, {}}));
        seq += static_cast<std::uint32_t>(data.size()) + ((flags & (kSyn | kFin)) ? 1 : 0);
    };
    send(kSyn);
    scheduler.advance(5 * kMs);
    CHECK(got.size() == 1 && got[0].flags == (kSyn | kAck));
    ack = got[0].seq + 1;
    send(kAck);
    send(kAck | kPsh, text("GET / HTTP/1.1\r\nHost: test.vitaemu\r\n\r\n"));
    got.clear();
    scheduler.advance(10 * kMs);
    Bytes answer;
    bool fin = false;
    for (const Segment& s : got) {
        if (s.seq != ack)
            continue;
        answer.insert(answer.end(), s.data.begin(), s.data.end());
        ack += static_cast<std::uint32_t>(s.data.size());
        if (s.flags & kFin) {
            ack++;
            fin = true;
        }
    }
    CHECK(fin);
    CHECK(std::string(answer.begin(), answer.end()) == answer_to("GET / HTTP/1.1\r\n\r\n"));
    got.clear();
    send(kAck | kFin);
    scheduler.advance(10 * kMs);
    CHECK(got.size() == 1 && got[0].flags == kAck && got[0].ack == seq);
    // Nothing left but the ticks, which are the same with traffic and without.
    scheduler.advance(10 * kSecond);
    CHECK(scheduler.until_next_event() == kMs);
    CHECK(router.drops().empty());
    // A port where nobody listens.
    got.clear();
    router.send(frame_of({40001, 81, 1, 0, kSyn, 100, {}, {}}));
    scheduler.advance(5 * kMs);
    CHECK(got.size() == 1 && got[0].flags == (kRst | kAck));
    // Pulled out in the middle of a connection.
    send(kSyn);
    router.detached();
    CHECK(scheduler.until_next_event() == UINT64_MAX);
}

TEST(router_tcp_close_console) {
    test_close_console_first();
    test_close_again();
}

}  // namespace

}  // namespace vitaemu
