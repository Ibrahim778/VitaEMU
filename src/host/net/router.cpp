#include "host/net/router.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <exception>
#include <utility>

#include "host/net/packets.h"
#include "host/net/router_tcp.h"
#include "host/net/router_udp.h"
#include "host/net/test_host.h"

namespace vitaemu {

using net::add, net::add32, net::be32, net::Arp, net::Dhcp, net::Dns, net::Ethernet, net::Icmp, net::Ipv4, net::Mac,
    net::Reassembly, net::RouterPart, net::RouterTcp, net::RouterUdp, net::Udp;
using net::kBroadcastMac, net::kIcmp, net::kIgmp, net::kMtu, net::kRouterTick, net::kTcp, net::kTypeArp, net::kTypeIpv4,
    net::kTypeIpv6, net::kTypeVlan, net::kUdp;
using net::make_arp, net::make_dhcp, net::make_dns, net::make_ethernet, net::make_icmp, net::make_ipv4, net::make_udp,
    net::read_arp, net::read_dhcp, net::read_dns, net::read_ethernet, net::read_icmp, net::read_ipv4, net::read_udp,
    net::open_test_host;

namespace {

constexpr std::uint32_t kMask = 0xFFFFFF00, kNetwork = Router::kGateway & kMask, kSubnetBroadcast = kNetwork | 0xFF;
constexpr std::uint32_t kEverybody = 0xFFFFFFFF;
constexpr std::uint16_t kEchoPort = 7, kDnsPort = 53, kDhcpServer = 67, kDhcpClient = 68;
constexpr std::uint32_t kLease = 24 * 60 * 60;  // seconds
constexpr std::uint32_t kNameTtl = 60;
constexpr char kTestName[] = "test.vitaemu";
// Answers on their way. A console that asks faster than this empties loses the rest.
constexpr std::size_t kMaxPending = 256;

enum : std::uint8_t { kDiscover = 1, kOffer, kRequest, kDecline, kAck, kNak, kRelease, kInform };

std::string address(std::uint32_t a) {
    char text[16];
    std::snprintf(text, sizeof text, "%u.%u.%u.%u", a >> 24, a >> 16 & 255, a >> 8 & 255, a & 255);
    return text;
}

std::string protocol_name(std::uint8_t protocol) {
    switch (protocol) {
    case kUdp: return "UDP";
    case kTcp: return "TCP";
    case kIcmp: return "ICMP";
    default: return "IP protocol " + std::to_string(protocol);
    }
}

const char* refused_outside(std::uint8_t protocol) {
    switch (protocol) {
    case kUdp: return "UDP to outside the network";
    case kIcmp: return "ICMP to outside the network";
    default: return "an unknown IP protocol to outside the network";
    }
}

// For the trace: what a frame is and between whom, nothing of what it says.
std::string describe(ByteSpan frame) {
    Ethernet eth;
    Ipv4 ip;
    Arp arp;
    std::string what = "frame";
    if (read_ethernet(frame, eth)) {
        if (eth.type == kTypeArp && read_arp(eth.payload, arp)) {
            what = std::string(arp.operation == 1 ? "ARP request " : "ARP reply ") + address(arp.sender) + " > " +
                   address(arp.target);
        } else if (eth.type == kTypeIpv4 && read_ipv4(eth.payload, ip)) {
            what = protocol_name(ip.protocol) + " " + address(ip.from) + " > " + address(ip.to);
        } else {
            what += " of type " + std::to_string(eth.type);
        }
    }
    return what + ", " + std::to_string(frame.size()) + " bytes";
}

bool same_name(const std::string& a, const std::string& b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return (x >= 'A' && x <= 'Z' ? x + 32 : x) == (y >= 'A' && y <= 'Z' ? y + 32 : y);
    });
}

Bytes word(std::uint32_t v) {
    Bytes out;
    add32(out, v);
    return out;
}

}  // namespace

struct Router::State {
    std::function<void(const std::string&)> log, trace;
    NetLink* link = nullptr;
    std::unique_ptr<Outside> outside;  // or nullptr
    std::unique_ptr<RouterTcp> tcp;
    std::unique_ptr<RouterUdp> udp_outside;  // with `outside` only
    std::uint64_t tick = 0;                  // the event of the parts' next tick, or 0

    Scheduler* scheduler = nullptr;
    Turn turn;
    std::deque<std::pair<std::uint64_t, Bytes>> pending;  // event and frame, in the order they are due
    Picoseconds last_due = 0;
    Reassembly reassembly;
    Mac console = kBroadcastMac;  // learnt from its frames
    std::uint16_t next_id = 0;
    std::map<std::string, std::uint64_t> drops;

    void drop(const std::string& kind) {
        if (drops[kind]++ == 0 && log)
            log("network: dropped " + kind + " (said once for each kind)");
    }

    // The clock of whoever is asking: a processor may be ahead of the scheduler in its turn.
    Picoseconds now() const {
        const Picoseconds clock = scheduler->now();
        return turn.now ? std::max(turn.now(), clock) : clock;
    }

    void deliver_later(Bytes frame) {
        if (pending.size() >= kMaxPending) {
            drop("an answer, with too many on their way already");
            return;
        }
        // Never before one that was asked for earlier, though its asker's clock was further on.
        last_due = std::max(last_due, now() + kAnswerAfter);
        const std::uint64_t id = scheduler->schedule(last_due - scheduler->now(), [this] {
            const Bytes out = std::move(pending.front().second);
            pending.pop_front();
            if (trace)
                trace("net: in  " + describe(out));
            if (link->on_frame)
                link->on_frame(out);
        });
        pending.emplace_back(id, std::move(frame));
        if (turn.on_alarm_set)
            turn.on_alarm_set();
    }

    // In as many fragments as the MTU asks for.
    void send_ip(const Mac& to_mac, std::uint8_t protocol, std::uint32_t from, std::uint32_t to, ByteSpan payload) {
        const Mac& from_mac = from == kTestHost ? kTestHostMac : kGatewayMac;
        constexpr std::size_t kPiece = (kMtu - 20) & ~std::size_t{7};
        Ipv4 ip;
        ip.protocol = protocol;
        ip.from = from;
        ip.to = to;
        ip.id = next_id++;
        for (std::size_t at = 0; at < payload.size(); at += kPiece) {
            const std::size_t size = std::min(kPiece, payload.size() - at);
            ip.offset = at;
            ip.more = at + size < payload.size();
            deliver_later(make_ethernet(to_mac, from_mac, kTypeIpv4, make_ipv4(ip, payload.subspan(at, size))));
        }
    }

    void send_udp(const Mac& to_mac, std::uint32_t from, std::uint16_t from_port, std::uint32_t to,
                  std::uint16_t to_port, ByteSpan data) {
        send_ip(to_mac, kUdp, from, to, make_udp({from_port, to_port, data}, from, to));
    }

    void frame(ByteSpan data) {
        Ethernet eth;
        if (!read_ethernet(data, eth)) {
            drop("a frame too short to be one");
            return;
        }
        if (eth.from[0] & 1) {
            drop("a frame from a group address");
            return;
        }
        console = eth.from;
        if (eth.to != kGatewayMac && eth.to != kTestHostMac && !(eth.to[0] & 1)) {
            drop("a frame for another station");
            return;
        }
        switch (eth.type) {
        case kTypeArp: {
            arp(eth);
            return;
        }
        case kTypeIpv4: {
            ipv4(eth.payload);
            return;
        }
        case kTypeIpv6: {
            drop("IPv6");
            return;
        }
        case kTypeVlan: {
            drop("a VLAN-tagged frame");
            return;
        }
        default: {
            drop("a frame of an unknown type");
            return;
        }
        }
    }

    void arp(const Ethernet& eth) {
        Arp ask;
        if (!read_arp(eth.payload, ask)) {
            drop("a broken ARP packet");
            return;
        }
        // Replies tell us nothing new. A probe has no sender address yet and a gratuitous one asks
        // about itself: nobody has to answer either.
        if (ask.operation != 1 || ask.sender == 0 || ask.sender == ask.target)
            return;
        if (ask.target != kGateway && ask.target != kTestHost) {
            drop("ARP for an address nobody has");
            return;
        }
        const Mac& mine = ask.target == kTestHost ? kTestHostMac : kGatewayMac;
        deliver_later(
            make_ethernet(console, mine, kTypeArp, make_arp({2, mine, ask.sender_mac, ask.target, ask.sender})));
    }

    void ipv4(ByteSpan data) {
        Ipv4 ip;
        if (!read_ipv4(data, ip)) {
            drop("a broken IPv4 packet");
            return;
        }
        // Ours, or none yet (DHCP). A console given an address by hand may use another one.
        if (ip.from && ((ip.from & kMask) != kNetwork || ip.from == kGateway || ip.from == kTestHost ||
                        ip.from == kSubnetBroadcast)) {
            drop("a packet from an address that cannot be the console's");
            return;
        }
        if (!ip.more && !ip.offset) {
            hand_on(ip);
            return;
        }
        if (ip.protocol != kUdp && ip.protocol != kIcmp) {
            drop("a fragment of a protocol that is not joined");
            return;
        }
        Bytes header;
        Bytes payload;
        switch (reassembly.add(ip, now(), header, payload)) {
        case Reassembly::Result::Waiting: return;
        case Reassembly::Result::Refused: {
            drop("a fragment that fits no datagram");
            return;
        }
        case Reassembly::Result::Whole: break;
        }
        ip.header = header;
        ip.payload = payload;
        hand_on(ip);
    }

    RouterPart part() {
        return {[this] { return now(); },
                [this](std::uint8_t protocol, std::uint32_t from, std::uint32_t to, ByteSpan payload) {
                    send_ip(console, protocol, from, to, payload);
                },
                [this](const std::string& kind) { drop(kind); },
                [this](const std::string& line) {
                    if (log)
                        log(line);
                }};
    }

    std::unique_ptr<Outside::Stream> open(std::uint32_t to, std::uint16_t port) {
        if (to == kTestHost)
            return open_test_host(port);
        if ((to & kMask) == kNetwork)
            return {};
        if (!outside) {
            drop("TCP to outside the network");
            return {};
        }
        if (const std::string why = outside->refusal(to); !why.empty()) {
            drop("a connection to " + why);
            return {};
        }
        return outside->connect(to, port);
    }

    // Again and again until the cable comes out.
    void next_tick() {
        tick = scheduler->schedule(kRouterTick, [this] {
            next_tick();
            if (tcp->busy())
                tcp->tick();
            if (udp_outside && udp_outside->busy())
                udp_outside->tick();
        });
    }

    // Every whole IPv4 packet, by protocol.
    void hand_on(const Ipv4& ip) {
        if (ip.to >> 28 == 0xE) {
            drop("multicast");
            return;
        }
        if (ip.protocol == kUdp && (ip.to == kEverybody || ip.to == kSubnetBroadcast)) {
            udp(ip);
            return;
        }
        if (ip.protocol == kTcp && ip.from && ip.to != kEverybody && ip.to != kSubnetBroadcast) {
            tcp->packet(ip);
            return;
        }
        if (ip.to != kGateway && ip.to != kTestHost) {
            if (ip.to == kEverybody || ip.to == kSubnetBroadcast) {
                drop("a broadcast that is not UDP");
                return;
            }
            if ((ip.to & kMask) == kNetwork) {
                drop("a packet for an address nobody has");
                return;
            }
            if (ip.protocol == kUdp && udp_outside && ip.from) {
                udp(ip);
                return;
            }
            drop(refused_outside(ip.protocol));
            return;
        }
        switch (ip.protocol) {
        case kIcmp: {
            icmp(ip);
            return;
        }
        case kUdp: {
            udp(ip);
            return;
        }
        case kIgmp: {
            drop("IGMP");
            return;
        }
        default: {
            drop("an unknown IP protocol");
            return;
        }
        }
    }

    void icmp(const Ipv4& ip) {
        Icmp message;
        if (!read_icmp(ip.payload, message)) {
            drop("a broken ICMP message");
            return;
        }
        if (message.type != 8 || message.code != 0 || !ip.from) {
            drop("an ICMP message that is not an echo request");
            return;
        }
        message.type = 0;
        send_ip(console, kIcmp, ip.to, ip.from, make_icmp(message));
    }

    void udp(const Ipv4& ip) {
        Udp datagram;
        if (!read_udp(ip.payload, ip.from, ip.to, datagram)) {
            drop("a broken UDP datagram");
            return;
        }
        if (datagram.to == kDhcpServer && (ip.to == kGateway || ip.to == kEverybody || ip.to == kSubnetBroadcast)) {
            dhcp(datagram);
            return;
        }
        if (udp_outside && (ip.to & kMask) != kNetwork && ip.to != kEverybody) {
            udp_outside->packet(ip, datagram);
            return;
        }
        if (!ip.from || (ip.to != kGateway && ip.to != kTestHost)) {
            drop("a UDP broadcast nobody listens for");
            return;
        }
        if (ip.to == kTestHost) {
            if (datagram.to != kEchoPort) {
                drop("UDP to a closed port of the test host");
                return;
            }
            send_udp(console, kTestHost, kEchoPort, ip.from, datagram.from, datagram.payload);
            return;
        }
        if (datagram.to == kDnsPort) {
            dns(ip.from, datagram);
            return;
        }
        // Port unreachable, with the header and the first 8 bytes of what was refused.
        Bytes refused(ip.header.begin(), ip.header.end());
        add(refused, ip.payload.first(8));
        send_ip(console, kIcmp, kGateway, ip.from, make_icmp({3, 3, 0, refused}));
    }

    void dns(std::uint32_t from, const Udp& datagram) {
        Dns message;
        if (!read_dns(datagram.payload, message) || (message.flags & 0x8000)) {
            drop("a broken DNS question");
            return;
        }
        if (udp_outside && !(message.flags & 0x7800) && message.klass == 1 && !same_name(message.name, kTestName)) {
            udp_outside->question(from, datagram, message);
            return;
        }
        // The answer: a response, recursion offered, the question's own wish for it kept.
        const std::uint16_t asked = message.flags;
        message.flags = static_cast<std::uint16_t>(0x8080 | (asked & 0x7900));
        message.answers.clear();
        if (asked & 0x7800) {
            message.flags |= 4;  // only plain questions: not implemented
        } else if (message.klass != 1 || !same_name(message.name, kTestName)) {
            message.flags |= 5;  // refused
        } else if (message.type == 1) {
            message.answers.push_back({message.name, 1, 1, kNameTtl, word(kTestHost)});
        }
        send_udp(console, kGateway, kDnsPort, from, datagram.from, make_dns(message));
    }

    void dhcp(const Udp& datagram) {
        Dhcp ask;
        if (datagram.from != kDhcpClient || !read_dhcp(datagram.payload, ask) || ask.operation != 1 || ask.relay) {
            drop("a broken DHCP message");
            return;
        }
        const Bytes* type = ask.option(53);
        const Bytes* wanted = ask.option(50);
        const Bytes* server = ask.option(54);
        if (!type || type->size() != 1 || (wanted && wanted->size() != 4) || (server && server->size() != 4)) {
            drop("a broken DHCP message");
            return;
        }
        // A request chooses a server, asks for an address it had, or renews the one it uses.
        switch ((*type)[0]) {
        case kDiscover: {
            reply(ask, kOffer);
            return;
        }
        case kRequest: {
            if (server && be32(*server, 0) != kGateway) {
                drop("a DHCP request for another server");
                return;
            }
            const std::uint32_t address_asked = wanted ? be32(*wanted, 0) : ask.client;
            if (!address_asked) {
                drop("a broken DHCP message");
                return;
            }
            reply(ask, address_asked == kConsole ? kAck : kNak);
            return;
        }
        case kInform: {
            reply(ask, kAck, true);
            return;
        }
        case kDecline: {
            drop("a DHCP decline: the console says its address is taken");
            return;
        }
        case kRelease: return;  // there is only the one address, and it stays the console's
        default: {
            drop("a DHCP message of an unknown type");
            return;
        }
        }
    }

    // `inform`: the console has its address and asks only for the rest.
    void reply(const Dhcp& ask, std::uint8_t type, bool inform = false) {
        Dhcp answer;
        answer.operation = 2;
        answer.xid = ask.xid;
        answer.flags = ask.flags;
        answer.hardware = ask.hardware;
        answer.options = {{53, {type}}, {54, word(kGateway)}};
        if (type != kNak) {
            if (type == kAck)
                answer.client = ask.client;
            if (!inform) {
                answer.yours = kConsole;
                answer.options.insert(answer.options.end(),
                                      {{51, word(kLease)}, {58, word(kLease / 2)}, {59, word(kLease / 8 * 7)}});
                if (type == kAck && log)
                    log("network: the console has " + address(kConsole));
            }
            answer.server = kGateway;
            const Bytes mtu = {static_cast<std::uint8_t>(kMtu >> 8), static_cast<std::uint8_t>(kMtu & 255)};
            answer.options.insert(answer.options.end(),
                                  {{1, word(kMask)}, {3, word(kGateway)}, {6, word(kGateway)}, {26, mtu}});
        }
        // To the address it uses if it has one; else as its broadcast flag says. A refusal goes to all.
        Mac to_mac = ask.hardware;
        std::uint32_t to = answer.yours;
        if (type != kNak && ask.client) {
            to = ask.client;
        } else if (type == kNak || (ask.flags & 0x8000) || !to) {
            to_mac = kBroadcastMac;
            to = kEverybody;
        }
        send_udp(to_mac, kGateway, kDhcpServer, to, kDhcpClient, make_dhcp(answer));
    }
};

Router::Router(std::function<void(const std::string&)> log, std::function<void(const std::string&)> trace,
               std::unique_ptr<Outside> outside)
    : s_(std::make_unique<State>()) {
    s_->log = std::move(log);
    s_->trace = std::move(trace);
    s_->link = this;
    s_->outside = std::move(outside);
    s_->tcp = std::make_unique<RouterTcp>(
        s_->part(), [s = s_.get()](std::uint32_t to, std::uint16_t port) { return s->open(to, port); });
    if (s_->outside)
        s_->udp_outside = std::make_unique<RouterUdp>(s_->part(), *s_->outside);
}

Router::~Router() { detached(); }

void Router::attached(Scheduler& scheduler, Turn turn) {
    detached();
    s_->scheduler = &scheduler;
    s_->turn = std::move(turn);
    s_->next_tick();
}

void Router::detached() {
    s_->tcp->close_all();
    if (s_->udp_outside)
        s_->udp_outside->close_all();
    if (s_->scheduler) {
        for (const auto& [id, frame] : s_->pending)
            s_->scheduler->cancel(id);
        s_->scheduler->cancel(s_->tick);
    }
    s_->tick = 0;
    s_->pending.clear();
    s_->reassembly.clear();
    s_->scheduler = nullptr;
    s_->turn = {};
    s_->last_due = 0;
    s_->console = kBroadcastMac;
    s_->next_id = 0;
}

void Router::send(ByteSpan frame) {
    if (!s_->scheduler)
        return;
    // The frame is the guest's: whatever goes wrong with it, the run goes on.
    try {
        if (s_->trace)
            s_->trace("net: out " + describe(frame));
        s_->frame(frame);
    } catch (const std::exception&) {
        s_->drop("a frame that could not be handled");
    }
}

const std::map<std::string, std::uint64_t>& Router::drops() const { return s_->drops; }

}  // namespace vitaemu
