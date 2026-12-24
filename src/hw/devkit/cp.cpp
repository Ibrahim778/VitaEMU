#include "hw/devkit/cp.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {
constexpr Picoseconds kSecond = 1'000'000'000'000;
constexpr std::size_t kMessage = 4;  // DCMP's type and code, a byte each, and two of zero
// DCMP: connections, echoes, status.
constexpr std::uint8_t kConnect = 0, kConnectDown = 1, kEcho = 1, kEchoForTarget = 0, kEchoForHost = 1, kStatus = 2, kStatusPower = 4;
constexpr std::size_t kEchoLeast = deci4p::kHeader + kMessage + 4 + 32;  // an ID, then at least 32 bytes
constexpr std::uint8_t kTsmpNotice = 6;
// CPUP: a code, two words that identify the request, then its own.
constexpr std::size_t kCpupWords = 12;
constexpr std::uint32_t kInquireVersion = 0x00, kGetClock = 0x10, kSetClock = 0x12, kAnswer = 1;
constexpr std::uint32_t kClockItself = 1, kWithKey = 2;
// What the CP says of itself (docs/STANDINS.md): the protocol's version, its firmware
// 1.3.0.1, which its recovery bank holds too, and the board, a PDEL-1000.
constexpr std::uint32_t kProtocolVersion = 0x01000700, kFirmware = 0x01030001, kBoard = 4;
}  // namespace

Cp::Cp(const CpClock& clock, Scheduler& scheduler, Diagnostics& diag, std::function<Picoseconds()> now)
    : clock_(clock), scheduler_(scheduler), diag_(diag), now_(std::move(now)) {}

void Cp::answer(unsigned link, unsigned channel, Bytes packet) {
    const Picoseconds at = now_() + kAnswerAfter;
    scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0, [this, link, channel, packet = std::move(packet)] {
        if (send)
            send(link, channel, packet);
    });
    if (on_alarm_set)
        on_alarm_set();
}

// What is not for the CP is for the PC, and there is none. Only protocols the kit is
// known to send then are taken; of their packets the trace has no more than the numbers.
void Cp::receive(unsigned link, unsigned channel, ByteSpan packet) {
    const std::uint32_t protocol = deci4p::protocol(packet);
    char text[96];
    std::snprintf(text, sizeof text, "cp: link %u.%u protocol 0x%08x size %u", link, channel, static_cast<unsigned>(protocol),
                  static_cast<unsigned>(packet.size()));
    std::string line = text;
    const bool typed = (protocol == deci4p::kDcmp || protocol == deci4p::kTsmp) && packet.size() >= deci4p::kHeader + 2;
    if (typed)
        line += " type " + std::to_string(packet[16]) + " code " + std::to_string(packet[17]);
    else if (protocol == deci4p::kCpup && packet.size() >= deci4p::kHeader + 4)
        line += " code " + std::to_string(rd32(packet, deci4p::kHeader));
    diag_.event(Channel::Cp, line);
    if (protocol == deci4p::kDcmp)
        return dcmp(link, channel, packet);
    if (protocol == deci4p::kCpup)
        return cpup(link, channel, packet);
    if (protocol == deci4p::kTsmp && typed && packet[16] == kTsmpNotice)
        return;  // the kit's settings, which this CP does not keep
    if (protocol >= deci4p::kKernelText && protocol < deci4p::kKernelText + 4)
        return;  // the kernel's text
    diag_.stop("unknown cp message", line);
}

void Cp::dcmp(unsigned link, unsigned channel, ByteSpan packet) {
    const std::uint16_t from = deci4p::source(packet);
    if (packet.size() >= deci4p::kHeader + kMessage) {
        const std::uint8_t type = packet[16], code = packet[17];
        if (type == kStatus) {
            // "Ready" and "ready again": there is no PC, so the connection is down. To
            // all else it says of itself there is no answer.
            if (code == kStatusPower && packet.size() >= 22 && packet[20] <= 1 && packet[21] == 1) {
                Bytes down = deci4p::packet(deci4p::kHeader + kMessage, deci4p::kNodeCp, from, deci4p::kDcmp);
                down[16] = kConnect;
                down[17] = kConnectDown;
                answer(link, channel, std::move(down));
            }
            return;
        }
        if (type == kEcho && code == kEchoForTarget && packet.size() >= kEchoLeast) {
            Bytes back = deci4p::packet(packet.size(), deci4p::kNodeCp, from, deci4p::kDcmp);
            std::copy(packet.begin() + deci4p::kHeader, packet.end(), back.begin() + deci4p::kHeader);
            back[17] = kEchoForHost;
            return answer(link, channel, std::move(back));
        }
    }
    diag_.stop("unknown cp message", "cp: a DCMP message of " + std::to_string(packet.size()) + " bytes that is not answered" +
                                         (packet.size() >= 18 ? ": type " + std::to_string(packet[16]) + " code " + std::to_string(packet[17]) : ""));
}

void Cp::cpup(unsigned link, unsigned channel, ByteSpan packet) {
    const std::size_t body = deci4p::kHeader + kCpupWords;
    const std::uint32_t code = packet.size() >= body ? rd32(packet, deci4p::kHeader) : ~0u;
    // The answer: the request's addresses exchanged, the code one up, its two words, then
    // the error (none) and what was asked for.
    const auto reply = [&](std::initializer_list<std::uint32_t> words) {
        Bytes out = deci4p::packet(body + 4 * words.size(), deci4p::destination(packet), deci4p::source(packet), deci4p::kCpup);
        wr32(out, deci4p::kHeader, code + kAnswer);
        std::copy(packet.begin() + 20, packet.begin() + body, out.begin() + 20);
        std::size_t at = body;
        for (std::uint32_t word : words)
            wr32(out, at, word), at += 4;
        answer(link, channel, std::move(out));
    };
    if (code == kInquireVersion && packet.size() >= body)
        return reply({0, kProtocolVersion, kFirmware, kBoard, kFirmware, 0});
    const auto passed = static_cast<std::uint32_t>(now_() / kSecond);
    if (code == kGetClock && packet.size() >= body + 4)
        return reply({0, clock_.seconds + passed + (rd32(packet, body) ? 0 : clock_.difference), 0});
    if (code == kSetClock && packet.size() >= body + 8) {
        const std::uint32_t flags = rd32(packet, body), time = rd32(packet, body + 4);
        if (flags & kWithKey)
            return diag_.stop("unknown cp message", "cp: an activation key comes with the time: it is not kept");
        if (time && (flags & kClockItself))
            clock_ = {time - passed, 0};
        else if (time)
            clock_.difference = time - passed - clock_.seconds;
        return reply({0});
    }
    diag_.stop("unknown cp message", "cp: a CPUP request that is not answered: code " + std::to_string(code));
}

}  // namespace vitaemu
