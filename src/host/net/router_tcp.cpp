#include "host/net/router_tcp.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace vitaemu::net {

namespace {

constexpr std::size_t kConnections = 256;
// Each way of a connection holds this much at most: our window, and what is not yet acknowledged.
constexpr std::size_t kBuffer = 65535;
constexpr std::uint16_t kMss = 1460, kDefaultMss = 536;
// Segments sent from one tick, all connections together: about what a 100 Mbit wire carries in 1 ms. More at
// once would overrun the adapter's receive queue of 20 KB, and the router's of 256 frames.
constexpr unsigned kPerTick = 8;
constexpr Picoseconds kSecond = 1'000'000'000'000;
constexpr Picoseconds kFirstTimeout = kSecond, kLongestTimeout = 8 * kSecond;
constexpr unsigned kTries = 8;  // times something is sent again before the connection is given up
constexpr Picoseconds kIdle = 2 * 60 * 60 * kSecond;
constexpr Picoseconds kForgetAttempt = 75 * kSecond;  // of one that was never answered outside
constexpr Picoseconds kTimeWait = 2 * kSecond;

// Sequence numbers wrap: `a` is later than `b` if it is less than half the circle ahead.
bool later(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b) > 0; }

struct Key {
    std::uint32_t console, address;
    std::uint16_t console_port, port;
    auto operator<=>(const Key&) const = default;
};

enum class Stage {
    Connecting,  // the console's SYN is here, the outside not yet
    Unanswered,  // never answered outside: nor inside, and the console's repeats open nothing
    SynAck,      // our SYN is on its way
    Open,        // also when one way or both have ended
    TimeWait,    // both ended, ours first: the console may ask for the last acknowledgement again
};

struct Connection {
    Stage stage = Stage::Connecting;
    std::unique_ptr<Outside::Stream> stream;
    // The console's way out.
    std::uint32_t isn = 0, expected = 0;  // the next of its numbers
    Bytes out;                            // taken, not yet by the stream
    bool console_fin = false, finished = false;
    std::uint16_t offered = 0;  // the window last said
    // The way in. `una`: the oldest not acknowledged; `next`: sent from here; `max`: the end of what was ever sent.
    std::uint32_t una = 0, next = 0, max = 0;
    Bytes in;  // from `una` on
    bool ended = false, fin_sent = false, fin_acked = false;
    bool linger = false;  // the console's FIN came after ours was sent
    std::uint32_t window = 0, window_seq = 0, window_ack = 0;
    std::size_t mss = kDefaultMss;
    // The one timer: retransmission, probe of a closed window, or the end of a stage. 0: not running.
    Picoseconds deadline = 0, timeout = kFirstTimeout, active = 0;
    unsigned tries = 0;

    std::uint16_t space() const { return static_cast<std::uint16_t>(kBuffer - out.size()); }

    void flush() {
        if (out.empty() || stream->state() != Outside::Stream::State::Open)
            return;
        const std::size_t taken = stream->send(out);
        out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(std::min(taken, out.size())));
    }
};

}  // namespace

struct RouterTcp::State {
    RouterPart part;
    Open open;
    std::map<Key, Connection> connections;
    Key turn{};           // whose turn was the last, when one tick's segments did not do for all
    unsigned budget = 0;  // segments this tick may still send

    void segment(const Key& key, Tcp tcp) {
        tcp.from = key.port;
        tcp.to = key.console_port;
        part.send(kTcp, key.address, key.console, make_tcp(tcp, key.address, key.console));
    }

    // With the connection's numbers.
    void say(const Key& key, Connection& c, std::uint8_t flags, std::uint32_t seq, ByteSpan data = {}) {
        c.offered = c.space();
        Tcp tcp;
        tcp.seq = seq;
        tcp.ack = c.expected;
        tcp.flags = flags;
        tcp.window = c.offered;
        tcp.mss = flags & kTcpSyn ? kMss : 0;
        tcp.payload = data;
        segment(key, tcp);
    }

    void acknowledge(const Key& key, Connection& c) { say(key, c, kTcpAck, c.max); }

    void reset(const Key& key, std::uint32_t seq, std::uint32_t ack, std::uint8_t flags) {
        Tcp tcp;
        tcp.seq = seq;
        tcp.ack = ack;
        tcp.flags = flags;
        segment(key, tcp);
    }

    // RFC 9293, 3.10.7.1: for a segment that belongs to nothing.
    void refuse(const Key& key, const Tcp& in) {
        if (in.flags & kTcpAck) {
            reset(key, in.ack, 0, kTcpRst);
            return;
        }
        const std::uint32_t length =
            static_cast<std::uint32_t>(in.payload.size()) + !!(in.flags & kTcpSyn) + !!(in.flags & kTcpFin);
        reset(key, 0, in.seq + length, kTcpRst | kTcpAck);
    }

    void syn(const Key& key, const Tcp& in) {
        if (connections.size() >= kConnections) {
            // One that only waits for late segments makes room.
            const auto old = std::ranges::find_if(connections, [](const auto& entry) {
                return entry.second.stage == Stage::TimeWait || entry.second.stage == Stage::Unanswered;
            });
            if (old == connections.end()) {
                part.drop("a TCP connection, with too many open already");
                refuse(key, in);
                return;
            }
            connections.erase(old);
        }
        std::unique_ptr<Outside::Stream> stream = open(key.address, key.port);
        if (!stream) {
            refuse(key, in);
            return;
        }
        Connection& c = connections[key];
        c.stream = std::move(stream);
        c.isn = in.seq;
        c.expected = in.seq + 1;
        // Ours count with the machine's time, one in 4 us (RFC 9293, 3.4.1).
        c.una = c.next = c.max = static_cast<std::uint32_t>(part.now() / 4'000'000);
        c.window = in.window;
        c.mss = in.mss ? std::min(in.mss, kMss) : kDefaultMss;
        c.active = part.now();
    }

    void packet(const Ipv4& ip) {
        Tcp in;
        if (!read_tcp(ip.payload, ip.from, ip.to, in)) {
            part.drop("a broken TCP segment");
            return;
        }
        const Key key{ip.from, ip.to, in.from, in.to};
        const bool opens = (in.flags & (kTcpSyn | kTcpAck | kTcpRst | kTcpFin)) == kTcpSyn;
        const auto it = connections.find(key);
        if (it == connections.end()) {
            if (in.flags & kTcpRst)
                return;
            if (opens) {
                syn(key, in);
                return;
            }
            if ((in.flags & (kTcpSyn | kTcpAck)) == kTcpSyn) {
                part.drop("a TCP SYN with other flags");
                return;
            }
            refuse(key, in);
            return;
        }
        Connection& c = it->second;
        if (in.flags & kTcpRst) {
            // Only inside the window, or on its edge when that is shut.
            if (in.seq == c.expected || in.seq - c.expected < c.space())
                connections.erase(it);
            return;
        }
        if (in.flags & kTcpSyn) {
            // A new attempt takes the place of one that was never established, or is over.
            if (opens && in.seq != c.isn && c.stage != Stage::Open) {
                connections.erase(it);
                syn(key, in);
                return;
            }
            if (c.stage == Stage::SynAck && in.seq == c.isn) {
                say(key, c, kTcpSyn | kTcpAck, c.una);
                return;
            }
            // Into an open one: it is told where the connection stands (RFC 5961).
            if (c.stage == Stage::Open || c.stage == Stage::TimeWait)
                acknowledge(key, c);
            return;
        }
        if (c.stage == Stage::Connecting || c.stage == Stage::Unanswered || !(in.flags & kTcpAck))
            return;
        if (c.stage == Stage::TimeWait) {
            if (!in.payload.empty() || (in.flags & kTcpFin) || in.seq != c.expected)
                acknowledge(key, c);
            return;
        }
        if (c.stage == Stage::SynAck) {
            if (in.ack != c.una + 1) {
                reset(key, in.ack, 0, kTcpRst);
                return;
            }
            c.stage = Stage::Open;
            c.una = c.next = c.max = in.ack;
            c.window = in.window;
            c.window_seq = in.seq;
            c.window_ack = in.ack;
            c.deadline = 0;
            c.timeout = kFirstTimeout;
            c.tries = 0;
        }
        c.active = part.now();
        if (later(in.ack, c.max))  // of something never sent
        {
            acknowledge(key, c);
            return;
        }
        if (!later(c.una, in.ack))
            acknowledged(c, in);
        data(key, c, in);
    }

    void acknowledged(Connection& c, const Tcp& in) {
        if (const std::uint32_t count = in.ack - c.una) {
            const std::size_t bytes = std::min<std::size_t>(count, c.in.size());
            c.in.erase(c.in.begin(), c.in.begin() + static_cast<std::ptrdiff_t>(bytes));
            c.fin_acked |= count > bytes;
            c.una = in.ack;
            if (later(c.una, c.next))
                c.next = c.una;
            c.tries = 0;
            c.timeout = kFirstTimeout;
            c.deadline = c.una == c.max ? 0 : part.now() + c.timeout;
        }
        // The window of the latest segment counts, not of one that was held up (RFC 9293, 3.10.7.4).
        if (later(in.seq, c.window_seq) || (in.seq == c.window_seq && !later(c.window_ack, in.ack))) {
            if (!c.window && in.window) {  // it opens: send at once, from the oldest
                c.next = c.una;
                c.deadline = 0;
                c.timeout = kFirstTimeout;
            }
            c.window = in.window;
            c.window_seq = in.seq;
            c.window_ack = in.ack;
        }
        if (!c.window)  // it answers our probes, however long it stays shut
            c.tries = 0;
    }

    void data(const Key& key, Connection& c, const Tcp& in) {
        ByteSpan bytes = in.payload;
        bool fin = in.flags & kTcpFin;
        if (bytes.empty() && !fin) {
            // A keep-alive asks with a number already used.
            if (in.seq != c.expected)
                acknowledge(key, c);
            return;
        }
        // What was taken before is cut off. What is ahead of a gap is dropped, not kept: the answer says
        // where the gap is, and the console sends again from there.
        if (later(c.expected, in.seq)) {
            const std::uint32_t old = c.expected - in.seq;
            fin &= old <= bytes.size();
            bytes = bytes.subspan(std::min<std::size_t>(old, bytes.size()));
        } else if (in.seq != c.expected) {
            fin = false;
            bytes = {};
        }
        if (!c.console_fin) {
            const std::size_t room = c.space();
            const std::size_t taken = std::min(bytes.size(), room);
            add(c.out, bytes.first(taken));
            c.expected += static_cast<std::uint32_t>(taken);
            if (fin && bytes.size() < room) {  // the FIN takes a place in the window too
                c.expected++;
                c.console_fin = true;
                c.linger = c.fin_sent;
            }
            c.flush();
        }
        acknowledge(key, c);
    }

    // What the passing of time and the stream ask of a connection. False: it is gone.
    bool service(const Key& key, Connection& c) {
        const Picoseconds now = part.now();
        using State = Outside::Stream::State;
        if (c.stage == Stage::Unanswered || c.stage == Stage::TimeWait)
            return now < c.deadline;

        const State state = c.stream->state();
        const bool idle = now - std::min(now, c.active) >= kIdle;
        // Reset outside, with something here that came before it: the console, slower than the outside, gets that
        // first, unless it has more to say, which nobody would hear.
        const bool lost = state == State::Lost && c.stage != Stage::Connecting;
        const bool rest = lost && c.stage == Stage::Open && !c.in.empty() && c.out.empty() && !c.console_fin;
        // Refused or reset outside, or nothing for too long: a reset inside. What was still on the way out is lost.
        if (state == State::Refused || (lost && !rest) || idle ||
            (c.deadline && now >= c.deadline && c.tries >= kTries)) {
            if (!budget)
                return true;
            budget--;
            if (c.stage == Stage::Connecting) {
                reset(key, 0, c.expected, kTcpRst | kTcpAck);
            } else {
                reset(key, c.max, c.expected, kTcpRst | kTcpAck);
            }
            return false;
        }
        if (c.stage == Stage::Connecting) {
            if (state == State::Lost) {
                c.stream.reset();
                c.stage = Stage::Unanswered;
                c.deadline = now + kForgetAttempt;
            } else if (state == State::Open && budget) {
                budget--;
                c.stage = Stage::SynAck;
                say(key, c, kTcpSyn | kTcpAck, c.una);
                c.max = c.una + 1;
                c.deadline = now + c.timeout;
            }
            return true;
        }

        if (c.stage == Stage::Open) {
            c.flush();
            if (c.console_fin && c.out.empty() && !c.finished) {
                c.stream->finish_sending();
                c.finished = true;
            }
            if (!c.ended && !lost) {
                const std::size_t room = kBuffer - c.in.size();
                if (room && c.stream->receive(c.in, room))
                    c.active = now;
                c.ended = c.stream->ended();
            }
        }

        if (c.deadline && now >= c.deadline && budget) {
            c.tries++;
            c.timeout = std::min(2 * c.timeout, kLongestTimeout);
            c.deadline = now + c.timeout;
            if (c.stage == Stage::SynAck) {
                budget--;
                say(key, c, kTcpSyn | kTcpAck, c.una);
            } else if (c.window) {
                c.next = c.una;  // all from the oldest again
            } else {
                probe(key, c);
            }
        }
        if (c.stage != Stage::Open)
            return true;
        transmit(key, c);
        if (!c.window && !c.deadline && (!c.in.empty() || (c.ended && !c.fin_acked)))
            c.deadline = now + c.timeout;
        // A window that was shut or nearly is said again once there is room for a segment.
        if (c.offered < kBuffer / 2 && c.space() >= c.offered + kMss && budget) {
            budget--;
            acknowledge(key, c);
        }

        if (c.finished && c.fin_acked) {
            if (!c.linger)
                return false;
            c.stage = Stage::TimeWait;
            c.stream.reset();  // both ways have ended: this resets nothing
            c.deadline = now + kTimeWait;
        }
        return true;
    }

    // One byte, or the FIN, past a shut window: the answer says whether it has opened.
    void probe(const Key& key, Connection& c) {
        if (c.in.empty() && !(c.ended && !c.fin_acked))
            return;
        budget--;
        if (c.in.empty()) {
            say(key, c, kTcpFin | kTcpAck, c.una);
            c.fin_sent = true;
        } else {
            say(key, c, kTcpAck, c.una, ByteSpan(c.in).first(1));
        }
        if (c.max == c.una)
            c.max++;
    }

    // As much as the console's window and this tick allow.
    void transmit(const Key& key, Connection& c) {
        while (budget && !c.fin_acked) {
            const std::size_t at = c.next - c.una;
            if (at > c.in.size() || at >= c.window)
                return;
            const std::size_t room = c.window - at;
            const std::size_t size = std::min({c.mss, c.in.size() - at, room});
            const bool last = at + size == c.in.size();
            const bool fin = c.ended && last && size < room;
            if (!size && !fin)
                return;
            budget--;
            const auto flags = static_cast<std::uint8_t>(kTcpAck | (size && last ? kTcpPsh : 0) | (fin ? kTcpFin : 0));
            say(key, c, flags, c.next, ByteSpan(c.in).subspan(at, size));
            c.fin_sent |= fin;
            c.next += static_cast<std::uint32_t>(size) + fin;
            if (later(c.next, c.max))
                c.max = c.next;
            if (!c.deadline)
                c.deadline = part.now() + c.timeout;
        }
    }

    void tick() {
        std::vector<Key> keys;
        keys.reserve(connections.size());
        for (const auto& entry : connections)
            keys.push_back(entry.first);
        std::ranges::rotate(keys, std::ranges::upper_bound(keys, turn));
        budget = kPerTick;
        for (const Key& key : keys) {
            const auto it = connections.find(key);
            const unsigned before = budget;
            if (!service(key, it->second))
                connections.erase(it);
            if (before && !budget)  // the next tick starts behind this one
                turn = key;
        }
    }
};

RouterTcp::RouterTcp(RouterPart part, Open open) : s_(std::make_unique<State>(std::move(part), std::move(open))) {}
RouterTcp::~RouterTcp() = default;
void RouterTcp::packet(const Ipv4& ip) { s_->packet(ip); }
void RouterTcp::tick() { s_->tick(); }
bool RouterTcp::busy() const { return !s_->connections.empty(); }
void RouterTcp::close_all() { s_->connections.clear(); }

}  // namespace vitaemu::net
