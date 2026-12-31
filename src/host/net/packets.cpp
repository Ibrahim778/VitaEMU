#include "host/net/packets.h"

#include <algorithm>

namespace vitaemu::net {

namespace {

constexpr std::uint32_t kDhcpCookie = 0x63825363;
constexpr std::size_t kDhcpFixed = 240, kBootpMin = 300;

Mac mac_at(ByteSpan data, std::size_t at) {
    Mac mac;
    std::ranges::copy(data.subspan(at, mac.size()), mac.begin());
    return mac;
}

void set16(Bytes& out, std::size_t at, std::uint16_t v) {
    out[at] = static_cast<std::uint8_t>(v >> 8);
    out[at + 1] = static_cast<std::uint8_t>(v);
}

std::uint32_t pseudo_header(std::uint32_t from, std::uint32_t to, std::uint8_t protocol, std::size_t length) {
    return (from >> 16) + (from & 0xFFFF) + (to >> 16) + (to & 0xFFFF) + protocol + static_cast<std::uint32_t>(length);
}

// A name at `at`, which is moved past it. Each pointer must go further back than the last: so it ends.
bool read_name(ByteSpan m, std::size_t& at, std::string& out) {
    out.clear();
    std::size_t pos = at;
    std::size_t lowest = at;
    std::size_t wire = 1;
    bool jumped = false;
    while (pos < m.size()) {
        const std::size_t length = m[pos];
        if (length == 0) {
            if (!jumped)
                at = pos + 1;
            return true;
        }
        if ((length & 0xC0) == 0xC0) {
            if (pos + 1 >= m.size())
                return false;
            const std::size_t target = (length & 0x3F) << 8 | m[pos + 1];
            if (target >= lowest)
                return false;
            if (!jumped)
                at = pos + 2;
            jumped = true;
            pos = lowest = target;
            continue;
        }
        wire += length + 1;
        if (length > 63 || wire > 255 || length >= m.size() - pos)
            return false;
        if (!out.empty())
            out += '.';
        for (std::size_t i = 0; i < length; i++) {
            // A dot or a zero inside a label would read as another name than it is.
            const char c = static_cast<char>(m[pos + 1 + i]);
            if (c == '.' || c == 0)
                return false;
            out += c;
        }
        pos += 1 + length;
    }
    return false;
}

void add_name(Bytes& out, const std::string& name) {
    std::size_t wire = 1;
    for (std::size_t at = 0; at < name.size();) {
        const std::size_t dot = std::min(name.find('.', at), name.size());
        const std::size_t length = dot - at;
        wire += length + 1;
        if (length == 0 || length > 63 || wire > 255)
            break;
        out.push_back(static_cast<std::uint8_t>(length));
        out.insert(out.end(), name.begin() + static_cast<std::ptrdiff_t>(at),
                   name.begin() + static_cast<std::ptrdiff_t>(dot));
        at = dot + 1;
    }
    out.push_back(0);
}

}  // namespace

std::uint16_t be16(ByteSpan data, std::size_t at) { return static_cast<std::uint16_t>(data[at] << 8 | data[at + 1]); }
std::uint32_t be32(ByteSpan data, std::size_t at) {
    return static_cast<std::uint32_t>(be16(data, at)) << 16 | be16(data, at + 2);
}

void add16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

void add32(Bytes& out, std::uint32_t v) {
    add16(out, static_cast<std::uint16_t>(v >> 16));
    add16(out, static_cast<std::uint16_t>(v));
}

void add(Bytes& out, ByteSpan data) { out.insert(out.end(), data.begin(), data.end()); }

std::uint16_t checksum(ByteSpan data, std::uint32_t sum) {
    std::uint64_t total = sum;
    for (std::size_t i = 0; i + 1 < data.size(); i += 2)
        total += be16(data, i);
    if (data.size() & 1)
        total += data.back() << 8;
    while (total >> 16)
        total = (total & 0xFFFF) + (total >> 16);
    return static_cast<std::uint16_t>(~total);
}

bool read_ethernet(ByteSpan frame, Ethernet& out) {
    if (frame.size() < 14)
        return false;
    out = {mac_at(frame, 0), mac_at(frame, 6), be16(frame, 12), frame.subspan(14)};
    return true;
}

Bytes make_ethernet(const Mac& to, const Mac& from, std::uint16_t type, ByteSpan payload) {
    Bytes out(to.begin(), to.end());
    add(out, from);
    add16(out, type);
    add(out, payload);
    if (out.size() < kMinFrame)
        out.resize(kMinFrame);
    return out;
}

bool read_arp(ByteSpan data, Arp& out) {
    if (data.size() < 28 || be16(data, 0) != 1 || be16(data, 2) != kTypeIpv4 || data[4] != 6 || data[5] != 4)
        return false;
    out = {be16(data, 6), mac_at(data, 8), mac_at(data, 18), be32(data, 14), be32(data, 24)};
    return true;
}

Bytes make_arp(const Arp& arp) {
    Bytes out;
    add16(out, 1);
    add16(out, kTypeIpv4);
    out.push_back(6);
    out.push_back(4);
    add16(out, arp.operation);
    add(out, arp.sender_mac);
    add32(out, arp.sender);
    add(out, arp.target_mac);
    add32(out, arp.target);
    return out;
}

bool read_ipv4(ByteSpan data, Ipv4& out) {
    if (data.size() < 20 || data[0] >> 4 != 4)
        return false;
    const std::size_t header = (data[0] & 0xF) * 4u;
    const std::size_t total = be16(data, 2);
    if (header < 20 || total < header || total > data.size() || checksum(data.first(header)) != 0)
        return false;
    const std::uint16_t fragment = be16(data, 6);
    out.protocol = data[9];
    out.ttl = data[8];
    out.id = be16(data, 4);
    out.offset = (fragment & 0x1FFF) * 8u;
    out.more = fragment & 0x2000;
    out.from = be32(data, 12);
    out.to = be32(data, 16);
    out.header = data.first(header);
    out.payload = data.subspan(header, total - header);
    return true;
}

Bytes make_ipv4(const Ipv4& ip, ByteSpan payload) {
    Bytes out = {0x45, 0};
    add16(out, static_cast<std::uint16_t>(20 + payload.size()));
    add16(out, ip.id);
    add16(out, static_cast<std::uint16_t>((ip.more ? 0x2000 : 0) | ip.offset / 8));
    out.push_back(ip.ttl);
    out.push_back(ip.protocol);
    add16(out, 0);
    add32(out, ip.from);
    add32(out, ip.to);
    set16(out, 10, checksum(out));
    add(out, payload);
    return out;
}

Reassembly::Result Reassembly::add(const Ipv4& f, Picoseconds now, Bytes& header, Bytes& payload) {
    std::erase_if(parts_, [now](const Part& p) { return now > p.since && now - p.since >= kTimeout; });
    const std::size_t end = f.offset + f.payload.size();
    // All but the last carry whole blocks of 8, so the next one has a place to begin.
    if (f.payload.empty() || end > kMaxPayload || (f.more && f.payload.size() % 8))
        return Result::Refused;
    auto it = std::ranges::find_if(parts_, [&f](const Part& p) {
        return p.id == f.id && p.from == f.from && p.to == f.to && p.protocol == f.protocol;
    });
    if (it == parts_.end()) {
        if (parts_.size() == kSlots)
            parts_.erase(parts_.begin());
        parts_.push_back({f.from, f.to, f.id, f.protocol, now});
        it = parts_.end() - 1;
    }
    Part& part = *it;
    // Two ends, or data behind the end: no datagram comes of that.
    if ((part.total && end > part.total) || (!f.more && part.data.size() > end)) {
        parts_.erase(it);
        return Result::Refused;
    }
    if (!f.more)
        part.total = end;
    if (part.data.size() < end) {
        part.data.resize(end);
        part.have.resize((end + 7) / 8);
    }
    std::ranges::copy(f.payload, part.data.begin() + static_cast<std::ptrdiff_t>(f.offset));
    for (std::size_t block = f.offset / 8; block < (end + 7) / 8; block++)
        part.have[block] = true;
    if (f.offset == 0)
        part.header.assign(f.header.begin(), f.header.end());
    // The first block is there only with the first fragment, so its header is too.
    if (!part.total || std::ranges::find(part.have, false) != part.have.end())
        return Result::Waiting;
    header = std::move(part.header);
    payload = std::move(part.data);
    parts_.erase(it);
    return Result::Whole;
}

bool read_icmp(ByteSpan data, Icmp& out) {
    if (data.size() < 8 || checksum(data) != 0)
        return false;
    out = {data[0], data[1], be32(data, 4), data.subspan(8)};
    return true;
}

Bytes make_icmp(const Icmp& icmp) {
    Bytes out = {icmp.type, icmp.code, 0, 0};
    add32(out, icmp.rest);
    add(out, icmp.data);
    set16(out, 2, checksum(out));
    return out;
}

bool read_udp(ByteSpan data, std::uint32_t from, std::uint32_t to, Udp& out) {
    if (data.size() < 8)
        return false;
    const std::size_t length = be16(data, 4);
    if (length < 8 || length > data.size())
        return false;
    data = data.first(length);
    if (be16(data, 6) && checksum(data, pseudo_header(from, to, kUdp, length)) != 0)
        return false;
    out = {be16(data, 0), be16(data, 2), data.subspan(8)};
    return true;
}

Bytes make_udp(const Udp& udp, std::uint32_t from, std::uint32_t to) {
    Bytes out;
    add16(out, udp.from);
    add16(out, udp.to);
    add16(out, static_cast<std::uint16_t>(8 + udp.payload.size()));
    add16(out, 0);
    add(out, udp.payload);
    const std::uint16_t sum = checksum(out, pseudo_header(from, to, kUdp, out.size()));
    set16(out, 6, sum ? sum : 0xFFFF);  // 0 would say there is none
    return out;
}

bool read_tcp(ByteSpan data, std::uint32_t from, std::uint32_t to, Tcp& out) {
    if (data.size() < 20)
        return false;
    const std::size_t header = (data[12] >> 4) * 4u;
    if (header < 20 || header > data.size() || checksum(data, pseudo_header(from, to, kTcp, data.size())) != 0)
        return false;
    out = {be16(data, 0),
           be16(data, 2),
           be32(data, 4),
           be32(data, 8),
           static_cast<std::uint8_t>(data[13] & 0x3F),
           be16(data, 14),
           0,
           data.subspan(header)};
    for (std::size_t at = 20; at < header && data[at] != 0;) {
        if (data[at] == 1) {  // filler
            at++;
            continue;
        }
        const std::size_t length = at + 1 < header ? data[at + 1] : 0;
        if (length < 2 || length > header - at)
            return false;
        if (data[at] == 2 && length == 4)
            out.mss = be16(data, at + 2);
        at += length;
    }
    return true;
}

Bytes make_tcp(const Tcp& tcp, std::uint32_t from, std::uint32_t to) {
    Bytes out;
    add16(out, tcp.from);
    add16(out, tcp.to);
    add32(out, tcp.seq);
    add32(out, tcp.ack);
    out.push_back(tcp.mss ? 0x60 : 0x50);  // the header's length in words
    out.push_back(tcp.flags);
    add16(out, tcp.window);
    add32(out, 0);  // checksum, no urgent data
    if (tcp.mss) {
        out.push_back(2);
        out.push_back(4);
        add16(out, tcp.mss);
    }
    add(out, tcp.payload);
    set16(out, 16, checksum(out, pseudo_header(from, to, kTcp, out.size())));
    return out;
}

const Bytes* Dhcp::option(std::uint8_t code) const {
    for (const auto& o : options) {
        if (o.code == code)
            return &o.value;
    }
    return nullptr;
}

bool read_dhcp(ByteSpan data, Dhcp& out) {
    if (data.size() < kDhcpFixed || (data[0] != 1 && data[0] != 2) || data[1] != 1 || data[2] != 6 ||
        be32(data, 236) != kDhcpCookie)
        return false;
    out = {data[0],        be32(data, 4),    be16(data, 10),
           be32(data, 12), be32(data, 16),   be32(data, 20),
           be32(data, 24), mac_at(data, 28), {}};
    // The options must end with their end mark, each inside the packet.
    for (std::size_t at = kDhcpFixed; at < data.size();) {
        const std::uint8_t code = data[at++];
        if (code == 0xFF)
            return true;
        if (code == 0)
            continue;
        if (at >= data.size() || data[at] >= data.size() - at)
            return false;
        const ByteSpan value = data.subspan(at + 1, data[at]);
        out.options.push_back({code, Bytes(value.begin(), value.end())});
        at += 1 + value.size();
    }
    return false;
}

Bytes make_dhcp(const Dhcp& dhcp) {
    Bytes out = {dhcp.operation, 1, 6, 0};
    add32(out, dhcp.xid);
    add16(out, 0);
    add16(out, dhcp.flags);
    add32(out, dhcp.client);
    add32(out, dhcp.yours);
    add32(out, dhcp.server);
    add32(out, dhcp.relay);
    add(out, dhcp.hardware);
    out.resize(kDhcpFixed - 4);  // the rest of the hardware address, server name and boot file
    add32(out, kDhcpCookie);
    for (const auto& [code, value] : dhcp.options) {
        out.push_back(code);
        out.push_back(static_cast<std::uint8_t>(value.size()));
        add(out, value);
    }
    out.push_back(0xFF);
    if (out.size() < kBootpMin)
        out.resize(kBootpMin);
    return out;
}

bool read_dns(ByteSpan data, Dns& out) {
    if (data.size() < 12 || be16(data, 4) != 1)
        return false;
    out = {be16(data, 0), be16(data, 2), {}, 0, 0, {}};
    std::size_t at = 12;
    if (!read_name(data, at, out.name) || data.size() - at < 4)
        return false;
    out.type = be16(data, at);
    out.klass = be16(data, at + 2);
    at += 4;
    for (unsigned n = be16(data, 6); n; n--) {
        DnsRecord record;
        if (!read_name(data, at, record.name) || data.size() - at < 10)
            return false;
        record.type = be16(data, at);
        record.klass = be16(data, at + 2);
        record.ttl = be32(data, at + 4);
        const std::size_t length = be16(data, at + 8);
        at += 10;
        if (length > data.size() - at)
            return false;
        const ByteSpan bytes = data.subspan(at, length);
        record.data.assign(bytes.begin(), bytes.end());
        at += length;
        out.answers.push_back(std::move(record));
    }
    return true;
}

Bytes make_dns(const Dns& dns) {
    Bytes out;
    add16(out, dns.id);
    add16(out, dns.flags);
    add16(out, 1);
    add16(out, static_cast<std::uint16_t>(dns.answers.size()));
    add32(out, 0);  // no authority, no additional records
    add_name(out, dns.name);
    add16(out, dns.type);
    add16(out, dns.klass);
    for (const DnsRecord& record : dns.answers) {
        if (record.name == dns.name) {
            add16(out, 0xC00C);  // the question's name, right behind the header
        } else {
            add_name(out, record.name);
        }
        add16(out, record.type);
        add16(out, record.klass);
        add32(out, record.ttl);
        add16(out, static_cast<std::uint16_t>(record.data.size()));
        add(out, record.data);
    }
    return out;
}

}  // namespace vitaemu::net
