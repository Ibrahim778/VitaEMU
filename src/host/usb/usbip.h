// The messages of USB/IP 1.1.1, which carries USB requests over TCP: Documentation/usb/usbip_protocol.rst of the Linux
// kernel. All of it is big-endian.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "host/usb/usb_control.h"

namespace vitaemu::usbip {

constexpr std::uint16_t kPort = 3240;

// A connection begins with one of these requests, and its reply.
enum class Operation : std::uint16_t {
    ListRequest = 0x8005,
    ListReply = 0x0005,
    ImportRequest = 0x8003,
    ImportReply = 0x0003,
};
constexpr std::size_t kOperationSize = 8, kBusIdSize = 32, kDeviceSize = 0x138;

struct Device {
    struct Interface {
        std::uint8_t kind = 0, subclass = 0, protocol = 0;
    };
    enum class Speed : std::uint32_t { Low = 1, Full = 2, High = 3 };  // and more for USB 3

    std::string path, bus_id;
    std::uint32_t bus = 0, number = 0;
    Speed speed = Speed::High;
    std::uint16_t vendor = 0, product = 0, release = 0;
    std::uint8_t kind = 0, subclass = 0, protocol = 0;
    std::uint8_t configuration = 0;  // the one that is set; 0: none
    std::uint8_t configurations = 0;
    std::vector<Interface> interfaces;
};

void add_operation(Bytes& out, Operation operation, bool ok = true);
void add_import_request(Bytes& out, const std::string& bus_id);
bool is_ok(ByteSpan operation);
// In a list the interfaces follow the device; after an import they do not.
void add_device(Bytes& out, const Device& device, bool with_interfaces);
Device read_device(ByteSpan data);  // kDeviceSize bytes: without the interfaces

// Once a device is imported, requests of kHeaderSize bytes and their data follow, and the replies to them.
enum class Command : std::uint32_t { Submit = 1, Unlink = 2, SubmitReply = 3, UnlinkReply = 4 };
constexpr std::size_t kHeaderSize = 48;

// The errors of Linux that a reply names.
enum class Status : std::int32_t {
    Ok = 0,
    Stall = -32,       // EPIPE
    TooMuch = -75,     // EOVERFLOW: the device sent more than was asked for
    Unlinked = -104,   // ECONNRESET
    TooLittle = -121,  // EREMOTEIO: less, and the request said that it is not to be
};

struct Submit {
    static constexpr std::uint32_t kShortNotOk = 1, kSoon = 2, kZeroPacket = 0x40, kIn = 0x200;  // of `flags`

    std::uint32_t sequence = 0;
    bool in = false;
    unsigned endpoint = 0;
    std::uint32_t flags = 0;
    std::uint32_t length = 0;
    std::uint32_t interval = 0;  // of a periodic endpoint: frames, or microframes at high speed
    bool isochronous = false;
    std::vector<std::uint32_t> packets;  // the lengths of an isochronous one's, which add_submit takes
    UsbControl::Setup setup{};
};
struct Unlink {
    std::uint32_t sequence = 0;
    std::uint32_t which = 0;  // the sequence of the request to take back
};

struct Reply {
    std::uint32_t sequence = 0;
    Status status = Status::Ok;
    std::uint32_t length = 0;   // of a SubmitReply
    std::uint32_t packets = 0;  // and of an isochronous one
};

// What became of the packets of an isochronous request, behind the reply and its data.
constexpr std::size_t kPacketSize = 16;
std::vector<std::uint32_t> read_packet_lengths(ByteSpan packets);

Command command_of(ByteSpan header);
Submit read_submit(ByteSpan header);
Unlink read_unlink(ByteSpan header);
Reply read_reply(ByteSpan header);
// `device` is the one imported; `data` is for an OUT request.
void add_submit(Bytes& out, const Submit& what, const Device& device, ByteSpan data);
void add_unlink(Bytes& out, const Unlink& what, const Device& device);
// `data` is what an IN request brought; `length` is told in either direction.
void add_submit_reply(Bytes& out, std::uint32_t sequence, Status status, std::size_t length, ByteSpan data);
void add_unlink_reply(Bytes& out, std::uint32_t sequence, Status status);

}  // namespace vitaemu::usbip
