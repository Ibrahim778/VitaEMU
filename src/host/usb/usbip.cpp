#include "host/usb/usbip.h"

#include <algorithm>
#include <string_view>

#include "host/net/packets.h"

namespace vitaemu::usbip {

namespace {

constexpr std::uint16_t kVersion = 0x0111;
constexpr std::size_t kPathSize = 256;
constexpr std::uint32_t kNotIsochronous = 0xFFFFFFFF;

// Zeros fill the rest, and one of them ends it.
void add_text(Bytes& out, const std::string& text, std::size_t size) {
    const std::size_t end = out.size() + size;
    net::add(out, bytes_in(text).first(std::min(text.size(), size - 1)));
    out.resize(end);
}

// Device, direction and endpoint are 0 in a reply.
void add_reply(Bytes& out, Command command, std::uint32_t sequence, Status status) {
    net::add32(out, static_cast<std::uint32_t>(command));
    net::add32(out, sequence);
    out.resize(out.size() + 12);
    net::add32(out, static_cast<std::uint32_t>(status));
}

}  // namespace

void add_operation(Bytes& out, Operation operation, bool ok) {
    net::add16(out, kVersion);
    net::add16(out, static_cast<std::uint16_t>(operation));
    net::add32(out, ok ? 0 : 1);
}

void add_device(Bytes& out, const Device& device, bool with_interfaces) {
    add_text(out, device.path, kPathSize);
    add_text(out, device.bus_id, kBusIdSize);
    net::add32(out, device.bus);
    net::add32(out, device.number);
    net::add32(out, static_cast<std::uint32_t>(device.speed));
    net::add16(out, device.vendor);
    net::add16(out, device.product);
    net::add16(out, device.release);
    out.insert(out.end(), {device.kind, device.subclass, device.protocol, device.configuration, device.configurations,
                           static_cast<std::uint8_t>(device.interfaces.size())});
    if (!with_interfaces)
        return;
    for (const Device::Interface& i : device.interfaces)
        out.insert(out.end(), {i.kind, i.subclass, i.protocol, 0});
}

void add_import_request(Bytes& out, const std::string& bus_id) {
    add_operation(out, Operation::ImportRequest);
    add_text(out, bus_id, kBusIdSize);
}

bool is_ok(ByteSpan operation) { return net::be32(operation, 4) == 0; }

Device read_device(ByteSpan data) {
    const auto text = [&](std::size_t at, std::size_t size) {
        const std::string_view field = text_in(data.subspan(at, size));
        return std::string(field.substr(0, field.find('\0')));
    };
    const ByteSpan numbers = data.subspan(kPathSize + kBusIdSize);
    return {
        .path = text(0, kPathSize),
        .bus_id = text(kPathSize, kBusIdSize),
        .bus = net::be32(numbers, 0),
        .number = net::be32(numbers, 4),
        .speed = static_cast<Device::Speed>(net::be32(numbers, 8)),
        .vendor = net::be16(numbers, 12),
        .product = net::be16(numbers, 14),
        .release = net::be16(numbers, 16),
        .kind = numbers[18],
        .subclass = numbers[19],
        .protocol = numbers[20],
        .configuration = numbers[21],
        .configurations = numbers[22],
    };
}

Command command_of(ByteSpan header) { return static_cast<Command>(net::be32(header, 0)); }

Submit read_submit(ByteSpan header) {
    const std::uint32_t packets = net::be32(header, 32);
    Submit out{
        .sequence = net::be32(header, 4),
        .in = net::be32(header, 12) != 0,
        .endpoint = net::be32(header, 16),
        .flags = net::be32(header, 20),
        .length = net::be32(header, 24),
        .interval = net::be32(header, 36),
        .isochronous = packets != 0 && packets != kNotIsochronous,
    };
    std::ranges::copy(header.subspan(40, out.setup.size()), out.setup.begin());
    return out;
}

Unlink read_unlink(ByteSpan header) { return {.sequence = net::be32(header, 4), .which = net::be32(header, 20)}; }

Reply read_reply(ByteSpan header) {
    return {.sequence = net::be32(header, 4),
            .status = static_cast<Status>(net::be32(header, 20)),
            .length = net::be32(header, 24),
            .packets = net::be32(header, 32)};
}

std::vector<std::uint32_t> read_packet_lengths(ByteSpan packets) {
    std::vector<std::uint32_t> out;
    for (; packets.size() >= kPacketSize; packets = packets.subspan(kPacketSize))
        out.push_back(net::be32(packets, 8));
    return out;
}

void add_submit(Bytes& out, const Submit& what, const Device& device, ByteSpan data) {
    net::add32(out, static_cast<std::uint32_t>(Command::Submit));
    net::add32(out, what.sequence);
    net::add32(out, device.bus << 16 | device.number);
    net::add32(out, what.in ? 1 : 0);
    net::add32(out, what.endpoint);
    net::add32(out, what.flags);
    net::add32(out, what.length);
    net::add32(out, 0);  // the first frame, of an isochronous one
    net::add32(out, what.packets.empty() ? kNotIsochronous : static_cast<std::uint32_t>(what.packets.size()));
    net::add32(out, what.interval);
    net::add(out, what.setup);
    net::add(out, data);
    std::uint32_t offset = 0;
    for (const std::uint32_t length : what.packets) {
        net::add32(out, offset);
        net::add32(out, length);
        net::add32(out, 0);  // what became of it: the length and the status
        net::add32(out, 0);
        offset += length;
    }
}

void add_unlink(Bytes& out, const Unlink& what, const Device& device) {
    const std::size_t end = out.size() + kHeaderSize;
    net::add32(out, static_cast<std::uint32_t>(Command::Unlink));
    net::add32(out, what.sequence);
    net::add32(out, device.bus << 16 | device.number);
    out.resize(out.size() + 8);  // direction and endpoint
    net::add32(out, what.which);
    out.resize(end);
}

void add_submit_reply(Bytes& out, std::uint32_t sequence, Status status, std::size_t length, ByteSpan data) {
    const std::size_t end = out.size() + kHeaderSize;
    add_reply(out, Command::SubmitReply, sequence, status);
    net::add32(out, static_cast<std::uint32_t>(length));
    net::add32(out, 0);  // the first frame, of an isochronous one
    net::add32(out, kNotIsochronous);
    out.resize(end);
    net::add(out, data);
}

void add_unlink_reply(Bytes& out, std::uint32_t sequence, Status status) {
    const std::size_t end = out.size() + kHeaderSize;
    add_reply(out, Command::UnlinkReply, sequence, status);
    out.resize(end);
}

}  // namespace vitaemu::usbip
