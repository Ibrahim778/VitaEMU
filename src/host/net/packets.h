// Ethernet, ARP, IPv4, ICMP, UDP, TCP, DHCP and DNS packets: taken apart and put together. All of it is big-endian.
// What comes in may be anything: a reader says false to what it cannot take, and never reads past the end.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "core/scheduler.h"

namespace vitaemu::net {

using Mac = std::array<std::uint8_t, 6>;
constexpr Mac kBroadcastMac = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::uint16_t kTypeIpv4 = 0x0800, kTypeArp = 0x0806, kTypeVlan = 0x8100, kTypeIpv6 = 0x86DD;
constexpr std::uint8_t kIcmp = 1, kIgmp = 2, kTcp = 6, kUdp = 17;
constexpr std::size_t kMinFrame = 60, kMtu = 1500;

std::uint16_t be16(ByteSpan data, std::size_t at);  // these two only where the length has been checked
std::uint32_t be32(ByteSpan data, std::size_t at);
void add16(Bytes& out, std::uint16_t v);
void add32(Bytes& out, std::uint32_t v);
void add(Bytes& out, ByteSpan data);

// The Internet checksum of `data`, with `sum` added to it (for a pseudo header). 0 over data that holds a right one.
std::uint16_t checksum(ByteSpan data, std::uint32_t sum = 0);

struct Ethernet {
    Mac to{}, from{};
    std::uint16_t type = 0;
    ByteSpan payload;
};
bool read_ethernet(ByteSpan frame, Ethernet& out);
Bytes make_ethernet(const Mac& to, const Mac& from, std::uint16_t type, ByteSpan payload);  // padded to kMinFrame

// For Ethernet and IPv4 only.
struct Arp {
    std::uint16_t operation = 0;  // 1 asks, 2 answers
    Mac sender_mac{}, target_mac{};
    std::uint32_t sender = 0, target = 0;
};
bool read_arp(ByteSpan data, Arp& out);
Bytes make_arp(const Arp& arp);

struct Ipv4 {
    std::uint8_t protocol = 0, ttl = 64;
    std::uint16_t id = 0;
    std::size_t offset = 0;  // of a fragment's payload in the datagram, in bytes
    bool more = false;       // fragments follow
    std::uint32_t from = 0, to = 0;
    ByteSpan header, payload;  // as read; make_ipv4 takes its own payload and writes no options
};
bool read_ipv4(ByteSpan data, Ipv4& out);  // checks version, lengths and header checksum
Bytes make_ipv4(const Ipv4& ip, ByteSpan payload);

// Fragments put together again. A few datagrams at a time: a new one pushes the oldest out.
class Reassembly {
public:
    static constexpr std::size_t kSlots = 4, kMaxPayload = 65535 - 20;
    static constexpr Picoseconds kTimeout = 30'000'000'000'000;  // 30 s

    enum class Result { Waiting, Whole, Refused };
    // With Whole, `header` is the first fragment's and `payload` the datagram's.
    Result add(const Ipv4& fragment, Picoseconds now, Bytes& header, Bytes& payload);
    void clear() { parts_.clear(); }

private:
    struct Part {
        std::uint32_t from, to;
        std::uint16_t id;
        std::uint8_t protocol;
        Picoseconds since;
        std::size_t total = 0;  // 0 until the last fragment is here
        Bytes header, data;
        std::vector<bool> have;  // a bit for each 8 bytes
    };
    std::vector<Part> parts_;  // oldest first
};

struct Icmp {
    std::uint8_t type = 0, code = 0;
    std::uint32_t rest = 0;  // identifier and sequence of an echo
    ByteSpan data;
};
bool read_icmp(ByteSpan data, Icmp& out);
Bytes make_icmp(const Icmp& icmp);

struct Udp {
    std::uint16_t from = 0, to = 0;  // ports
    ByteSpan payload;
};
// The addresses are the IP header's, which the checksum covers. A checksum of 0 means none.
bool read_udp(ByteSpan data, std::uint32_t from, std::uint32_t to, Udp& out);
Bytes make_udp(const Udp& udp, std::uint32_t from, std::uint32_t to);

constexpr std::uint8_t kTcpFin = 1, kTcpSyn = 2, kTcpRst = 4, kTcpPsh = 8, kTcpAck = 16;
struct Tcp {
    std::uint16_t from = 0, to = 0;  // ports
    std::uint32_t seq = 0, ack = 0;
    std::uint8_t flags = 0;
    std::uint16_t window = 0;
    std::uint16_t mss = 0;  // the option of a SYN, or 0: none. All other options are passed over
    ByteSpan payload;
};
// The checksum must be right, the header and every option inside the segment.
bool read_tcp(ByteSpan data, std::uint32_t from, std::uint32_t to, Tcp& out);
Bytes make_tcp(const Tcp& tcp, std::uint32_t from, std::uint32_t to);

struct Dhcp {
    std::uint8_t operation = 1;  // 1 from a client, 2 from a server
    std::uint32_t xid = 0;
    std::uint16_t flags = 0;  // 0x8000: answer by broadcast
    std::uint32_t client = 0, yours = 0, server = 0, relay = 0;
    Mac hardware{};
    struct Option {
        std::uint8_t code;
        Bytes value;
    };
    std::vector<Option> options;  // in the packet's order, without pad and end

    const Bytes* option(std::uint8_t code) const;  // the first of that code, or nullptr
};
bool read_dhcp(ByteSpan data, Dhcp& out);
Bytes make_dhcp(const Dhcp& dhcp);

struct DnsRecord {
    std::string name;
    std::uint16_t type = 1, klass = 1;
    std::uint32_t ttl = 0;
    Bytes data;  // as it is in the message: names inside it may point elsewhere into that
};
// One question and, in an answer, its records. Authority and additional records are not kept.
struct Dns {
    std::uint16_t id = 0, flags = 0;
    std::string name;  // labels joined by dots, letters as they came
    std::uint16_t type = 1, klass = 1;
    std::vector<DnsRecord> answers;
};
bool read_dns(ByteSpan data, Dns& out);
Bytes make_dns(const Dns& dns);  // a name too long for DNS is cut

}  // namespace vitaemu::net
