#include "host/net/router_udp.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "host/net/name_filter.h"
#include "host/net/router.h"

namespace vitaemu::net {

namespace {

constexpr std::uint16_t kDnsPort = 53;
constexpr std::size_t kMaxEntries = 128, kMaxPeers = 256, kMaxQuestions = 64, kMaxNamesLogged = 64;
constexpr int kPerTick = 8;  // datagrams taken from one socket at a time (docs/STANDINS.md)
constexpr Picoseconds kEntryLife = 60'000'000'000'000, kQuestionLife = 10'000'000'000'000;

// Where the question of a DNS message ends, or 0 if its name is not written out label by label. One that
// points elsewhere in the message would read otherwise once our number is in it.
std::size_t question_end(ByteSpan m) {
    for (std::size_t at = 12; at < m.size(); at += 1 + m[at]) {
        if (m[at] == 0)
            return m.size() - at >= 5 ? at + 5 : 0;
        if (m[at] > 63)
            break;
    }
    return 0;
}

}  // namespace

struct RouterUdp::State {
    struct Entry {  // NOLINT(bugprone-exception-escape): MSVC's std::set allocates when moved
        std::unique_ptr<Outside::Datagrams> socket;
        std::set<std::uint32_t> peers;  // the addresses the console has sent to
        Picoseconds used = 0;
    };
    struct Question {
        std::uint32_t server = 0, console = 0;
        std::uint16_t port = 0, id = 0;  // the console's own
        Bytes question;                  // as sent, without the header
        Picoseconds since = 0;
    };

    RouterPart part;
    Outside& outside;
    std::map<std::pair<std::uint32_t, std::uint16_t>, Entry> entries;  // by the console's address and port
    std::map<std::uint16_t, Question> questions;                       // by our number
    std::unique_ptr<Outside::Datagrams> names;                         // while there are questions
    std::uint16_t next_id = 0;
    std::set<std::string> logged;

    // The one thing of a packet that reaches the log. What is in it is the console's, so only plain characters.
    void log_refused(const std::string& name) {
        std::string plain = name;
        std::string lower = name;
        for (char& c : plain)
            c = c > 32 && c < 127 ? c : '?';
        for (char& c : lower)
            c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        if (logged.size() < kMaxNamesLogged && logged.insert(lower).second)
            part.log("network: " + plain + " is not looked up");
    }

    void reply(std::uint32_t console, std::uint16_t port, std::uint32_t from, std::uint16_t from_port, ByteSpan data) {
        part.send(kUdp, from, console, make_udp({from_port, port, data}, from, console));
    }

    // An answer of the router's own: nothing but the question and why there is nothing.
    void answer(std::uint32_t console, std::uint16_t port, Dns dns, std::uint16_t code) {
        dns.flags = static_cast<std::uint16_t>(0x8080 | (dns.flags & 0x0100) | code);
        dns.answers.clear();
        reply(console, port, Router::kGateway, kDnsPort, make_dns(dns));
    }

    void take_datagrams() {
        std::uint32_t from = 0;
        std::uint16_t port = 0;
        Bytes data;
        for (auto& [key, entry] : entries) {
            for (int i = 0; i < kPerTick && entry.socket->receive(from, port, data); i++) {
                if (!entry.peers.contains(from)) {
                    part.drop("UDP from an address the console has not sent to");
                    continue;
                }
                entry.used = part.now();
                reply(key.first, key.second, from, port, data);
            }
        }
    }

    void take_answers() {
        std::uint32_t from = 0;
        std::uint16_t port = 0;
        Bytes data;
        for (int i = 0; names && i < kPerTick && names->receive(from, port, data); i++) {
            const auto it = data.size() >= 12 ? questions.find(be16(data, 0)) : questions.end();
            if (it == questions.end() || from != it->second.server || port != kDnsPort || !(data[2] & 0x80) ||
                be16(data, 4) != 1 || data.size() - 12 < it->second.question.size() ||
                !std::equal(it->second.question.begin(), it->second.question.end(), data.begin() + 12)) {
                part.drop("an answer about a name that no question fits");
                continue;
            }
            const Question q = std::move(it->second);
            questions.erase(it);
            data[0] = static_cast<std::uint8_t>(q.id >> 8);
            data[1] = static_cast<std::uint8_t>(q.id);
            reply(q.console, q.port, Router::kGateway, kDnsPort, data);
        }
    }
};

RouterUdp::RouterUdp(RouterPart part, Outside& outside) : s_(std::make_unique<State>(std::move(part), outside)) {}
RouterUdp::~RouterUdp() = default;

void RouterUdp::packet(const Ipv4& ip, const Udp& datagram) {
    State& s = *s_;
    if (const std::string why = s.outside.refusal(ip.to); !why.empty()) {
        s.part.drop("UDP to " + why);
        // "Administratively prohibited", with the header and the first 8 bytes of what was refused.
        Bytes refused(ip.header.begin(), ip.header.end());
        add(refused, ip.payload.first(std::min<std::size_t>(ip.payload.size(), 8)));
        s.part.send(kIcmp, Router::kGateway, ip.from, make_icmp({3, 13, 0, refused}));
        return;
    }
    // A console set by hand to ask another server passes the gateway's filter by. Not those names.
    if (Dns dns; datagram.to == kDnsPort && read_dns(datagram.payload, dns) && name_refused(dns.name)) {
        s.log_refused(dns.name);
        s.part.drop("a question for a refused name, sent past the gateway");
        return;
    }
    const std::pair key{ip.from, datagram.from};
    auto it = s.entries.find(key);
    if (it == s.entries.end()) {
        if (s.entries.size() >= kMaxEntries) {
            s.part.drop("UDP, the table of UDP ports is full");
            return;
        }
        auto socket = s.outside.datagrams();
        if (!socket) {
            s.part.drop("UDP, with no socket to be had");
            return;
        }
        it = s.entries.emplace(key, State::Entry{std::move(socket), {}, s.part.now()}).first;
    }
    State::Entry& entry = it->second;
    if (!entry.peers.contains(ip.to) && entry.peers.size() >= kMaxPeers) {
        s.part.drop("UDP to more addresses from one port than are remembered");
        return;
    }
    if (!entry.socket->send(ip.to, datagram.to, datagram.payload)) {
        s.part.drop("a UDP datagram the PC did not send");
        return;
    }
    entry.peers.insert(ip.to);
    entry.used = s.part.now();
}

void RouterUdp::question(std::uint32_t from, const Udp& datagram, const Dns& dns) {
    State& s = *s_;
    if (name_refused(dns.name)) {
        s.log_refused(dns.name);
        s.answer(from, datagram.from, dns, 5);
        return;  // refused
    }
    const std::uint32_t server = s.outside.name_server();
    if (!server) {
        s.part.drop("a question for a name, with no name server to ask");
        s.answer(from, datagram.from, dns, 2);
        return;  // server failure
    }
    const std::size_t end = question_end(datagram.payload);
    if (!end) {
        s.part.drop("a question for a name that is written as no question is");
        return;
    }
    if (s.questions.size() >= kMaxQuestions) {
        s.part.drop("a question for a name, with too many waiting");
        return;
    }
    if (!s.names)
        s.names = s.outside.datagrams();
    if (!s.names) {
        s.part.drop("a question for a name, with no socket to be had");
        return;
    }
    while (s.questions.contains(s.next_id))
        s.next_id++;
    const std::uint16_t id = s.next_id++;
    Bytes message(datagram.payload.begin(), datagram.payload.end());
    message[0] = static_cast<std::uint8_t>(id >> 8);
    message[1] = static_cast<std::uint8_t>(id);
    if (!s.names->send(server, kDnsPort, message)) {
        if (s.questions.empty())
            s.names.reset();
        s.part.drop("a question for a name that could not be sent");
        return;
    }
    s.questions[id] = {server,
                       from,
                       datagram.from,
                       dns.id,
                       Bytes(message.begin() + 12, message.begin() + static_cast<std::ptrdiff_t>(end)),
                       s.part.now()};
}

void RouterUdp::tick() {
    State& s = *s_;
    const Picoseconds now = s.part.now();
    std::erase_if(s.entries, [now](const auto& e) { return now >= e.second.used + kEntryLife; });
    s.take_datagrams();
    for (auto it = s.questions.begin(); it != s.questions.end();) {
        if (now < it->second.since + kQuestionLife) {
            ++it;
            continue;
        }
        s.part.drop("a question for a name that got no answer");
        it = s.questions.erase(it);
    }
    s.take_answers();
    if (s.questions.empty())
        s.names.reset();
}

bool RouterUdp::busy() const { return !s_->entries.empty() || !s_->questions.empty(); }

void RouterUdp::close_all() {
    s_->entries.clear();
    s_->questions.clear();
    s_->names.reset();
}

}  // namespace vitaemu::net
