#include "host/debug/gdb_server.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>
#include <utility>

namespace vitaemu {

namespace {

constexpr std::size_t kLargest = 0x4000;  // of a packet, both ways

std::optional<std::uint32_t> number(std::string_view text) {
    std::uint32_t n = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), n, 16);
    if (error != std::errc() || end != text.data() + text.size() || text.empty())
        return std::nullopt;
    return n;
}

// Cuts off what is before `mark`, and the mark; without one, everything.
std::string_view before(std::string_view& text, char mark) {
    const std::size_t at = text.find(mark);
    const std::string_view first = text.substr(0, at);
    text = at == std::string_view::npos ? std::string_view() : text.substr(at + 1);
    return first;
}

std::string hex(ByteSpan data) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (const std::uint8_t b : data) {
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}
std::string hex(std::string_view text) {
    return hex(ByteSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::optional<Bytes> unhex(std::string_view text) {
    if (text.size() % 2)
        return std::nullopt;
    Bytes out;
    for (std::size_t n = 0; n < text.size(); n += 2) {
        const auto byte = number(text.substr(n, 2));
        if (!byte)
            return std::nullopt;
        out.push_back(static_cast<std::uint8_t>(*byte));
    }
    return out;
}

template <typename T>
void put(Bytes& out, T value) {
    for (unsigned n = 0; n < sizeof(T); n++)
        out.push_back(static_cast<std::uint8_t>(value >> 8 * n));
}

// r0 to r15, the CPSR, d0 to d31, the FPSCR: in this order in `g`, and numbered so.
constexpr unsigned kCore = 17, kWide = 32, kAll = kCore + kWide + 1;

Bytes bytes_of(const GdbRegisters& all, unsigned n) {
    Bytes out;
    if (n < 16) {
        put(out, all.r[n]);
    } else if (n == 16) {
        put(out, all.cpsr);
    } else if (n < kCore + kWide) {
        put(out, all.d[n - kCore]);
    } else {
        put(out, all.fpscr);
    }
    return out;
}

// Returns how many bytes it took, 0 if there are not enough.
std::size_t take_register(GdbRegisters& all, unsigned n, ByteSpan data) {
    const std::size_t size = n >= kCore && n < kCore + kWide ? 8 : 4;
    if (data.size() < size)
        return 0;
    std::uint64_t value = 0;
    for (std::size_t k = 0; k < size; k++)
        value |= std::uint64_t{data[k]} << 8 * k;
    if (n < 16) {
        all.r[n] = static_cast<std::uint32_t>(value);
    } else if (n == 16) {
        all.cpsr = static_cast<std::uint32_t>(value);
    } else if (n < kCore + kWide) {
        all.d[n - kCore] = value;
    } else {
        all.fpscr = static_cast<std::uint32_t>(value);
    }
    return size;
}

std::string description() {
    std::string out = R"(<?xml version="1.0"?><!DOCTYPE target SYSTEM "gdb-target.dtd"><target version="1.0">)"
                      R"(<architecture>armv7</architecture><feature name="org.gnu.gdb.arm.core">)";
    for (unsigned n = 0; n < 13; n++)
        out += std::format(R"(<reg name="r{}" bitsize="32" type="uint32"/>)", n);
    out += R"(<reg name="sp" bitsize="32" type="data_ptr"/><reg name="lr" bitsize="32"/>)"
           R"(<reg name="pc" bitsize="32" type="code_ptr"/><reg name="cpsr" bitsize="32"/></feature>)"
           R"(<feature name="org.gnu.gdb.arm.vfp">)";
    for (unsigned n = 0; n < kWide; n++)
        out += std::format(R"(<reg name="d{}" bitsize="64" type="ieee_double"/>)", n);
    return out + R"(<reg name="fpscr" bitsize="32" type="int" group="float"/></feature>)"
                 R"(<feature name="org.gnu.gdb.arm.neon"/></target>)";
}

std::string escaped(std::string_view text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '&': out += "&amp;"; break;
        case '"': out += "&quot;"; break;
        default: out += static_cast<unsigned char>(c) < 0x20 ? '?' : c;
        }
    }
    return out;
}

}  // namespace

std::string GdbServer::packet(std::string_view body) {
    std::string out = "$";
    for (const char c : body) {
        if (c == '$' || c == '#' || c == '}' || c == '*') {
            out += '}';
            out += static_cast<char>(c ^ 0x20);
        } else {
            out += c;
        }
    }
    std::uint8_t sum = 0;
    for (std::size_t n = 1; n < out.size(); n++)
        sum = static_cast<std::uint8_t>(sum + static_cast<std::uint8_t>(out[n]));
    return out + std::format("#{:02x}", sum);
}

void GdbServer::begin() {
    in_.clear();
    acks_ = true;
    goes_ = false;
    thread_ = 0;
    stop_ = {};
}

bool GdbServer::take(std::string_view in, std::string& out) {
    in_ += in;
    for (;;) {
        in_.erase(0, in_.find_first_not_of("+-"));  // acknowledgements, which TCP makes needless
        if (in_.empty())
            return true;
        if (in_[0] == '\x03') {
            in_.erase(0, 1);
            target_.stop();
            continue;
        }
        // Not GDB. Any page in a browser can send something to a port of its own PC: a packet within that is none.
        if (in_[0] != '$')
            return false;
        const std::size_t end = in_.find('#');
        if (end == std::string::npos || in_.size() < end + 3) {
            if (in_.size() > 4 * kLargest)
                in_.clear();
            return true;
        }
        std::uint8_t sum = 0;
        std::string body;
        for (std::size_t n = 1; n < end; n++) {
            sum = static_cast<std::uint8_t>(sum + static_cast<std::uint8_t>(in_[n]));
            if (in_[n] == '}' && n + 1 < end) {
                n++;
                sum = static_cast<std::uint8_t>(sum + static_cast<std::uint8_t>(in_[n]));
                body += static_cast<char>(in_[n] ^ 0x20);
            } else {
                body += in_[n];
            }
        }
        const bool good = number(std::string_view(in_).substr(end + 1, 2)) == std::uint32_t{sum};
        in_.erase(0, end + 3);
        if (acks_)
            out += good ? '+' : '-';
        if (!good)
            continue;
        bool left = false;
        const std::string says = answer(body, left);
        if (!goes_)
            out += packet(says);
        if (left)
            return false;
    }
}

void GdbServer::stopped(const GdbStop& stop, std::string& out) {
    stop_ = stop;
    thread_ = stop.thread;
    if (std::exchange(goes_, false))
        out += packet(reason());
}

void GdbServer::ended(std::string& out) {
    if (std::exchange(goes_, false))
        out += packet("W00");
}

std::uint32_t GdbServer::chosen() {
    if (!thread_)
        thread_ = stop_.thread;
    if (!thread_) {
        const std::vector<GdbTarget::Thread> all = target_.threads();
        thread_ = all.empty() ? 1 : all.front().id;
    }
    return thread_;
}

std::string GdbServer::reason() {
    using Why = GdbStop::Why;
    unsigned signal = 5;
    std::string more;
    switch (stop_.why) {
    case Why::Asked: signal = 2; break;
    case Why::Crash: signal = 11; break;
    case Why::Undefined: signal = 4; break;
    case Why::Place: more = "hwbreak:;"; break;
    case Why::Read: more = std::format("rwatch:{:x};", stop_.address); break;
    case Why::Write: more = std::format("watch:{:x};", stop_.address); break;
    case Why::Step:
    case Why::Trap: break;
    }
    return std::format("T{:02x}thread:{:x};{}", signal, stop_.thread ? stop_.thread : chosen(), more);
}

std::string GdbServer::part(const std::string& all, std::string_view range) {
    const auto from = number(before(range, ','));
    const auto size = number(range);
    if (!from || !size)
        return "E01";
    if (*from >= all.size())
        return "l";
    const std::string some = all.substr(*from, std::min<std::size_t>(*size, kLargest - 16));
    return (*from + some.size() < all.size() ? "m" : "l") + some;
}

std::string GdbServer::xml(std::string_view body) {
    const std::string_view what = before(body, ':');
    if (before(body, ':') != "read")
        return "";
    const std::string_view name = before(body, ':');
    if (what == "features")
        return name == "target.xml" ? part(description(), body) : "E00";
    if (what == "threads") {
        std::string all = R"(<?xml version="1.0"?><threads>)";
        for (const GdbTarget::Thread& t : target_.threads())
            all += std::format(R"(<thread id="{:x}" name="{}">{}</thread>)", t.id, escaped(t.name), escaped(t.state));
        return part(all + "</threads>", body);
    }
    if (what == "libraries") {
        std::string all = "<library-list>";
        for (const GdbTarget::Library& l : target_.libraries()) {
            all += std::format(R"(<library name="{}">)", escaped(l.name));
            for (const std::uint32_t from : l.segments)
                all += std::format(R"(<segment address="0x{:x}"/>)", from);
            all += "</library>";
        }
        return part(all + "</library-list>", body);
    }
    return "";
}

std::string GdbServer::ask(std::string_view body) {
    if (body.starts_with("Supported")) {
        return std::format(
            "PacketSize={:x};QStartNoAckMode+;qXfer:features:read+;qXfer:threads:read+;"
            "qXfer:libraries:read+;vContSupported+;hwbreak+",
            kLargest);
    }
    if (body == "Attached" || body.starts_with("Attached:"))
        return "1";
    if (body == "C")
        return std::format("QC{:x}", chosen());
    if (body == "fThreadInfo") {
        std::string all = "m";
        for (const GdbTarget::Thread& t : target_.threads())
            all += std::format("{}{:x}", all.size() > 1 ? "," : "", t.id);
        return all;
    }
    if (body == "sThreadInfo")
        return "l";
    if (body.starts_with("ThreadExtraInfo,")) {
        const auto id = number(body.substr(16));
        for (const GdbTarget::Thread& t : target_.threads()) {
            if (t.id == id)
                return hex(t.name + (t.state.empty() ? "" : " " + t.state));
        }
        return "E01";
    }
    if (body.starts_with("Rcmd,")) {
        const auto line = unhex(body.substr(5));
        if (!line)
            return "E01";
        const std::string says = target_.command(std::string(line->begin(), line->end()));
        return says.empty() ? "OK" : hex(std::string_view(says).substr(0, kLargest / 2 - 16));
    }
    if (body.starts_with("Xfer:"))
        return xml(body.substr(5));
    if (body == "Offsets") {
        const std::vector<std::uint32_t> at = target_.program();
        if (at.empty())
            return "";
        return std::format("TextSeg={:x}", at[0]) + (at.size() > 1 ? std::format(";DataSeg={:x}", at[1]) : "");
    }
    if (body.starts_with("Symbol:"))
        return "OK";
    return "";
}

std::string GdbServer::set(std::string_view body) {
    if (body == "StartNoAckMode") {
        acks_ = false;
        return "OK";
    }
    return "";
}

std::string GdbServer::stops(std::string_view body, bool on) {
    const std::string_view what = before(body, ',');
    const auto address = number(before(body, ','));
    const auto size = number(before(body, ';'));
    if (!address || !size || what.size() != 1)
        return "E01";
    bool done = false;
    switch (what[0]) {
    case '0':
    case '1': done = target_.stop_at(*address, on); break;
    case '2': done = target_.watch(*address, *size, GdbTarget::Watch::Write, on); break;
    case '3': done = target_.watch(*address, *size, GdbTarget::Watch::Read, on); break;
    case '4': done = target_.watch(*address, *size, GdbTarget::Watch::Both, on); break;
    default: return "";
    }
    return done ? "OK" : "E01";
}

// vCont: the first action that has a thread of its own and is a step, or else all go on.
std::string GdbServer::go(std::string_view body) {
    std::optional<std::uint32_t> step;
    while (!body.empty()) {
        std::string_view action = before(body, ';');
        const std::string_view what = before(action, ':');
        if (what.empty())
            continue;
        if ((what[0] == 's' || what[0] == 'S') && !step)
            step = number(action).value_or(chosen());
    }
    goes_ = true;
    target_.go(step);
    return "";
}

std::string GdbServer::answer(std::string_view body, bool& left) {
    if (body.empty())
        return "";
    const std::string_view rest = body.substr(1);
    switch (body[0]) {
    case '?': return reason();
    case 'q': return ask(rest);
    case 'Q': return set(rest);
    case 'H': {
        const auto id = number(rest.substr(std::min<std::size_t>(1, rest.size())));
        if (id && *id)
            thread_ = *id;
        return "OK";
    }
    case 'T': {
        const auto id = number(rest);
        const std::vector<GdbTarget::Thread> all = target_.threads();
        return std::ranges::any_of(all, [&](const auto& t) { return t.id == id; }) ? "OK" : "E01";
    }
    case 'g': {
        const auto all = target_.registers(chosen());
        if (!all)
            return "E01";
        std::string out;
        for (unsigned n = 0; n < kAll; n++) {
            const std::string one = hex(bytes_of(*all, n));
            out += n < kCore || all->wide ? one : std::string(one.size(), 'x');
        }
        return out;
    }
    case 'G': {
        const auto data = unhex(rest);
        auto all = target_.registers(chosen());
        if (!data || !all)
            return "E01";
        ByteSpan left_over = *data;
        for (unsigned n = 0; n < kAll; n++) {
            const std::size_t took = take_register(*all, n, left_over);
            if (!took)
                break;
            left_over = left_over.subspan(took);
        }
        return target_.set_registers(chosen(), *all) ? "OK" : "E01";
    }
    case 'p': {
        const auto n = number(rest);
        const auto all = target_.registers(chosen());
        if (!n || *n >= kAll || !all)
            return "E01";
        const std::string one = hex(bytes_of(*all, *n));
        return *n < kCore || all->wide ? one : std::string(one.size(), 'x');
    }
    case 'P': {
        std::string_view value = rest;
        const auto n = number(before(value, '='));
        const auto data = unhex(value);
        auto all = target_.registers(chosen());
        if (!n || *n >= kAll || !data || !all || !take_register(*all, *n, *data))
            return "E01";
        return target_.set_registers(chosen(), *all) ? "OK" : "E01";
    }
    case 'm': {
        std::string_view size = rest;
        const auto from = number(before(size, ','));
        const auto many = number(size);
        if (!from || !many)
            return "E01";
        const Bytes data = target_.read(*from, std::min<std::uint32_t>(*many, kLargest / 2 - 16));
        return data.empty() && *many ? "E14" : hex(data);
    }
    case 'M':
    case 'X': {
        std::string_view data = rest;
        const auto from = number(before(data, ','));
        const auto many = number(before(data, ':'));
        if (!from || !many)
            return "E01";
        Bytes bytes(data.begin(), data.end());
        if (body[0] == 'M') {
            const auto plain = unhex(data);
            if (!plain)
                return "E01";
            bytes = *plain;
        }
        if (bytes.size() != *many)
            return "E01";
        return bytes.empty() || target_.write(*from, bytes) ? "OK" : "E14";
    }
    case 'Z': return stops(rest, true);
    case 'z': return stops(rest, false);
    case 'c':
    case 'C': return go("c");
    case 's':
    case 'S': return go("s");
    case 'v':
        if (rest == "Cont?")
            return "vCont;c;C;s;S";
        if (rest.starts_with("Cont;"))
            return go(rest.substr(5));
        return "";
    case 'D':
    case 'k':
        left = true;
        target_.leave();
        return "OK";
    default: return "";
    }
}

}  // namespace vitaemu
