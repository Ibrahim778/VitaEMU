#include "hw/devkit/cp.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {
constexpr Picoseconds kSecond = 1'000'000'000'000;
constexpr std::size_t kMessage = 4;  // DCMP's type and code, a byte each, and two of zero
// DCMP: connections, echoes, status.
constexpr std::uint8_t kConnect = 0, kConnectUp = 0, kConnectDown = 1, kConnectStart = 4, kConnectStop = 5, kEcho = 1,
                       kEchoForTarget = 0, kEchoForHost = 1, kStatus = 2, kStatusProtocol = 1, kStatusSecondNumber = 2,
                       kStatusPower = 4, kError = 3, kErrorNoProtocol = 2;
constexpr std::uint8_t kPowerOn = 0, kPowerReady = 1, kPowerWakes = 0xE, kPowerSuspends = 0x8E, kPowerGoesOff = 0x8F;
constexpr unsigned kKernelLink = 0;  // the SDIO function with a channel for each core
constexpr std::size_t kEchoLeast = deci4p::kHeader + kMessage + 4 + 32;  // an ID, then at least 32 bytes
constexpr std::uint8_t kTsmpNotice = 6;
// CPUP: a code, two words that identify the request, then its own.
constexpr std::size_t kCpupWords = 12;
constexpr std::uint32_t kBeginUpdate = 0x02, kUpdatePiece = 0x04, kGiveUpUpdate = 0x06, kUpdateIsWhole = 0x08,
                        kUpdateProgress = 0x0A, kInstallUpdate = 0x0C;
constexpr std::uint32_t kInquireVersion = 0x00, kOrder = 0x0E, kGetClock = 0x10, kSetClock = 0x12, kAnswer = 1;
// The orders. The fifth comes only before an update that a restart is to follow, the sixth before every off and
// restart: what that one does is not known.
constexpr std::uint32_t kHoldPower = 0, kReleasePower = 1, kPowerOff = 2, kRestart = 4, kOnAfterUpdate = 5,
                        kBeforePower = 6;
constexpr std::uint32_t kClockItself = 1, kWithKey = 2;
// What the CP says of itself (docs/STANDINS.md): the protocol's version, its firmware
// 1.3.0.1, which its recovery bank holds too, and the board, a PDEL-1000.
constexpr std::uint32_t kProtocolVersion = 0x01000700, kBoard = 4;
}  // namespace

Cp::Cp(const CpClock& clock, Scheduler& scheduler, Diagnostics& diag, std::function<Picoseconds()> now,
       std::uint32_t firmware)
    : firmware_(firmware), clock_(clock), scheduler_(scheduler), diag_(diag), now_(std::move(now)) {}

void Cp::answer(unsigned link, unsigned channel, Bytes packet) {
    const Picoseconds at = now_() + kAnswerAfter;
    scheduled_++;
    scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0,
                        [this, link, channel, packet = std::move(packet)] {
                            scheduled_--;
                            if (send)
                                send(link, channel, packet);
                        });
    if (on_alarm_set)
        on_alarm_set();
}

void Cp::connection(const Link& to, bool up) {
    Bytes packet = deci4p::packet(deci4p::kHeader + kMessage, deci4p::kNodeCp, to.node, deci4p::kDcmp);
    packet[16] = kConnect;
    packet[17] = up ? kConnectUp : kConnectDown;
    answer(to.link, to.channel, std::move(packet));
}

// What the kit says of its power, on each link. "Ready", "awake again" and "about to sleep"
// are answered with the state of the connection, which is down for one that sleeps; to all
// else there is no answer. The kernel's own links are up from the start, and nobody is told
// so: its text goes to the CP, not to a PC. Only around a sleep it asks.
void Cp::power(unsigned link, unsigned channel, ByteSpan packet) {
    const std::uint8_t kind = packet[20];
    const std::uint8_t state = packet[21];
    const bool sleeps = (kind == kPowerSuspends || kind == kPowerGoesOff) && state == 0;
    const bool asks = sleeps || ((kind == kPowerOn || kind == kPowerReady || kind == kPowerWakes) && state == 1);
    if (link == kKernelLink && !asks)
        return;
    if (link == kKernelLink && kind != kPowerOn && kind != kPowerReady) {
        connection({link, channel, deci4p::source(packet)}, !sleeps);
        return;
    }
    auto here = std::ranges::find_if(links_, [&](const Link& l) { return l.link == link && l.channel == channel; });
    if (here == links_.end())
        here = links_.insert(here, Link{link, channel, deci4p::source(packet)});
    if (!asks)
        return;  // it is there, and hears of a PC that comes
    here->sleeps = sleeps;
    here->ready = !sleeps;
    connection(*here, pc_ && !sleeps);
}

void Cp::pc(bool there) {
    if (there == pc_)
        return;
    pc_ = there;
    pc_was_there_ = true;
    for (const Link& l : links_) {
        if (!l.sleeps)
            connection(l, pc_);
    }
    if (there && to_pc) {
        for (const auto& [protocol, route] : routes_)
            to_pc(route.notice);
    }
}

bool Cp::takes(std::uint32_t protocol) const {
    const auto route = routes_.find(protocol);
    return route != routes_.end() && std::ranges::none_of(links_, [&](const Link& l) {
               return l.sleeps && l.link == route->second.link && l.channel == route->second.channel;
           });
}

bool Cp::kit_ready() const {
    return std::ranges::any_of(links_, [](const Link& l) { return l.ready && l.link != kKernelLink; });
}

void Cp::from_pc(ByteSpan packet) {
    std::uint32_t protocol = deci4p::protocol(packet);
    char text[96];
    std::snprintf(text, sizeof text, "cp: from the PC: protocol 0x%08x size %u", static_cast<unsigned>(protocol),
                  static_cast<unsigned>(packet.size()));
    diag_.event(Channel::Cp, text);
    Bytes out(packet.begin(), packet.end());
    if (protocol == deci4p::kDcmp) {
        if (packet.size() < deci4p::kHeader + kMessage) {
            refuse(packet);
            return;
        }
        const std::uint8_t type = packet[16];
        const std::uint8_t code = packet[17];
        if (type == kStatus)
            return;  // of the PC's own, and nothing here waits for it
        if (type == kEcho && code == kEchoForTarget) {
            wr16(out, 4, deci4p::destination(packet));
            wr16(out, 6, deci4p::source(packet));
            out[17] = kEchoForHost;
            if (to_pc)
                to_pc(out);
            return;
        }
        if (type != kConnect || (code != kConnectStart && code != kConnectStop) ||
            packet.size() != deci4p::kHeader + kMessage + 4) {
            refuse(packet);
            return;
        }
        protocol = rd32(packet, deci4p::kHeader + kMessage);
        wr16(out, 4, deci4p::kNodeCp);
        wr16(out, 6, deci4p::kNodeKit);
    }
    const auto route = routes_.find(protocol);
    if (route == routes_.end() || protocol == deci4p::kCpup)  // CPUP is the CP's own
    {
        refuse(packet);
        return;
    }
    answer(route->second.link, route->second.channel, std::move(out));
}

// As the kit itself says it: the error, and behind it what nobody took.
void Cp::refuse(ByteSpan packet) {
    const std::size_t front = deci4p::kHeader + kMessage;
    const std::size_t kept = std::min(packet.size(), deci4p::kLargest - front);
    Bytes error = deci4p::packet(front + kept, deci4p::destination(packet), deci4p::source(packet), deci4p::kDcmp);
    error[16] = kError;
    error[17] = kErrorNoProtocol;
    std::copy(packet.begin(), packet.begin() + static_cast<std::ptrdiff_t>(kept),
              error.begin() + static_cast<std::ptrdiff_t>(front));
    if (to_pc)
        to_pc(error);
}

// Which protocols the kit speaks, and on which link.
void Cp::protocol_notice(unsigned link, unsigned channel, ByteSpan packet) {
    const std::uint8_t code = packet[17];
    if (packet.size() < (code == kStatusProtocol ? 40u : 28u))
        return;
    const std::uint32_t protocol = rd32(packet, 20);
    if (code == kStatusSecondNumber) {
        routes_[rd32(packet, 24)] = {link, channel, protocol, Bytes(packet.begin(), packet.end())};
        return;
    }
    if (packet[36] & 1) {
        routes_[protocol] = {link, channel, protocol, Bytes(packet.begin(), packet.end())};
    } else {
        std::erase_if(routes_, [&](const auto& r) { return r.second.owner == protocol; });
    }
}

// What is not for the CP is for the PC. While there has been none, only protocols the kit is
// known to send then are taken; of their packets the trace has no more than the numbers.
void Cp::receive(unsigned link, unsigned channel, ByteSpan packet) {
    const std::uint32_t protocol = deci4p::protocol(packet);
    char text[96];
    std::snprintf(text, sizeof text, "cp: link %u.%u protocol 0x%08x size %u", link, channel,
                  static_cast<unsigned>(protocol), static_cast<unsigned>(packet.size()));
    std::string line = text;
    const bool typed = (protocol == deci4p::kDcmp || protocol == deci4p::kTsmp) && packet.size() >= deci4p::kHeader + 2;
    if (typed)
        line += " type " + std::to_string(packet[16]) + " code " + std::to_string(packet[17]);
    if (typed && protocol == deci4p::kDcmp && packet[16] == kStatus && packet[17] == kStatusPower &&
        packet.size() >= 22) {
        line += " power " + std::to_string(packet[20]) + " " + std::to_string(packet[21]);
    } else if (typed && protocol == deci4p::kDcmp && packet[16] == kStatus && packet[17] == kStatusProtocol &&
               packet.size() >= 40) {
        std::snprintf(text, sizeof text, " of 0x%08x: 0x%x", static_cast<unsigned>(rd32(packet, 20)),
                      static_cast<unsigned>(rd32(packet, 36)));
        line += text;
    } else if (protocol == deci4p::kCpup && packet.size() >= deci4p::kHeader + 4) {
        line += " code " + std::to_string(rd32(packet, deci4p::kHeader));
    }
    diag_.event(Channel::Cp, line);
    if (protocol == deci4p::kDcmp) {
        dcmp(link, channel, packet);
        return;
    }
    if (protocol == deci4p::kCpup) {
        cpup(link, channel, packet);
        return;
    }
    if (pc_ && to_pc) {
        to_pc(packet);
        return;
    }
    if (pc_was_there_)
        return;  // it was on its way when the PC went
    if (protocol == deci4p::kTsmp && typed && packet[16] == kTsmpNotice)
        return;  // the kit's settings, which this CP does not keep
    if (protocol >= deci4p::kKernelText && protocol < deci4p::kKernelText + 4)
        return;  // the kernel's text
    diag_.stop("unknown cp message", line);
}

void Cp::dcmp(unsigned link, unsigned channel, ByteSpan packet) {
    if (packet.size() >= deci4p::kHeader + kMessage) {
        const std::uint8_t type = packet[16];
        const std::uint8_t code = packet[17];
        if (type == kStatus) {
            if (code == kStatusProtocol || code == kStatusSecondNumber)
                protocol_notice(link, channel, packet);
            if (pc_ && to_pc)
                to_pc(packet);
            if (code == kStatusPower && packet.size() >= 22)
                power(link, channel, packet);
            return;
        }
        if (type == kEcho && code == kEchoForTarget && packet.size() >= kEchoLeast) {
            Bytes back = deci4p::packet(packet.size(), deci4p::kNodeCp, deci4p::source(packet), deci4p::kDcmp);
            std::copy(packet.begin() + deci4p::kHeader, packet.end(), back.begin() + deci4p::kHeader);
            back[17] = kEchoForHost;
            answer(link, channel, std::move(back));
            return;
        }
        if (pc_was_there_) {
            if (pc_ && to_pc)
                to_pc(packet);
            return;
        }
    }
    diag_.stop("unknown cp message",
               "cp: a DCMP message of " + std::to_string(packet.size()) + " bytes that is not answered" +
                   (packet.size() >= 18 ? ": type " + std::to_string(packet[16]) + " code " + std::to_string(packet[17])
                                        : ""));
}

void Cp::cpup(unsigned link, unsigned channel, ByteSpan packet) {
    const std::size_t body = deci4p::kHeader + kCpupWords;
    const std::uint32_t code = packet.size() >= body ? rd32(packet, deci4p::kHeader) : ~0u;
    // The answer: the request's addresses exchanged, the code one up, its two words, then
    // the error (none) and what was asked for.
    const auto reply = [&](std::initializer_list<std::uint32_t> words) {
        Bytes out =
            deci4p::packet(body + 4 * words.size(), deci4p::destination(packet), deci4p::source(packet), deci4p::kCpup);
        wr32(out, deci4p::kHeader, code + kAnswer);
        std::copy(packet.begin() + 20, packet.begin() + body, out.begin() + 20);
        std::size_t at = body;
        for (std::uint32_t word : words) {
            wr32(out, at, word);
            at += 4;
        }
        answer(link, channel, std::move(out));
    };
    if (code == kInquireVersion && packet.size() >= body) {
        reply({0, kProtocolVersion, firmware_, kBoard, firmware_, 0});
        return;
    }
    const auto passed = static_cast<std::uint32_t>(now_() / kSecond);
    if (code == kGetClock && packet.size() >= body + 4) {
        reply({0, clock_.seconds + passed + (rd32(packet, body) ? 0 : clock_.difference), 0});
        return;
    }
    if (code == kSetClock && packet.size() >= body + 8) {
        const std::uint32_t flags = rd32(packet, body);
        const std::uint32_t time = rd32(packet, body + 4);
        if (flags & kWithKey) {
            diag_.stop("unknown cp message", "cp: an activation key comes with the time: it is not kept");
            return;
        }
        if (time && (flags & kClockItself)) {
            clock_ = {time - passed, 0};
        } else if (time) {
            clock_.difference = time - passed - clock_.seconds;
        }
        reply({0});
        return;
    }
    if (code < kOrder && packet.size() > body && update(code, packet.subspan(body), reply))
        return;
    if (code == kOrder && packet.size() >= body + 4) {
        const std::uint32_t order = rd32(packet, body);
        if (order > kBeforePower || order == 3) {
            diag_.stop("unknown cp message", "cp: a CPUP request that is not answered: order " + std::to_string(order));
            return;
        }
        reply({0});
        power_order(order);
        return;
    }
    diag_.stop("unknown cp message", "cp: a CPUP request that is not answered: code " + std::to_string(code));
}

void Cp::power_order(std::uint32_t order) {
    if (order == kHoldPower || order == kReleasePower)
        holds_power_ = order == kHoldPower;
    if (order == kOnAfterUpdate)
        on_after_update_ = true;
    if (order == kPowerOff || order == kRestart)
        power_goes(order == kRestart);
}

// False for what the kit's updater does not do.
bool Cp::update(std::uint32_t code, ByteSpan own,
                const std::function<void(std::initializer_list<std::uint32_t>)>& reply) {
    if (code == kBeginUpdate && own.size() >= 12 && !update_) {
        update_ = Update{.version = rd32(own, 0), .size = rd32(own, 4), .context = ++updates_};
        reply({0, update_->context});
        return true;
    }
    if (!update_ || own.size() < 4 || rd32(own, 0) != update_->context)
        return false;
    const bool all = update_->arrived == update_->size;
    switch (code) {
    case kUpdatePiece: {
        if (own.size() < 12 || rd32(own, 4) != update_->arrived || rd32(own, 8) != own.size() - 12 ||
            own.size() - 12 > update_->size - update_->arrived)
            return false;
        update_->arrived += rd32(own, 8);
        break;
    }
    case kGiveUpUpdate: update_.reset(); break;
    case kUpdateIsWhole:
        if (!all)
            return false;
        update_->whole = true;
        break;
    case kUpdateProgress:
        if (!update_->whole)
            return false;
        reply({0, 0, 100, 0});  // it is over, and well; percent; nothing more to say
        return true;
    case kInstallUpdate:
        if (!update_->whole)
            return false;
        firmware_ = update_->version;
        update_.reset();
        reply({0});
        power_goes(std::exchange(on_after_update_, false));
        return true;
    default: return false;
    }
    reply({0});
    return true;
}

void Cp::power_goes(bool restart) {
    const Picoseconds at = now_() + 2 * kAnswerAfter;
    scheduled_++;
    scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0, [this, restart] {
        scheduled_--;
        holds_power_ = false;
        if (on_power)
            on_power(restart);
    });
}

}  // namespace vitaemu
