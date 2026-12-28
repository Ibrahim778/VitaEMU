// The only code that opens sockets to anywhere but this PC. host/net/net_socket stays with loopback on purpose.
// Nothing here waits and nothing listens.
#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include "host/net/outside_parts.h"
#include "host/net/router.h"

#ifdef _WIN32
#include <winsock2.h>

#include <iphlpapi.h>
#include <mswsock.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <fstream>
#endif

namespace vitaemu {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNone = INVALID_SOCKET;
constexpr int kSendFlags = 0;
constexpr int kShutSend = SD_SEND;
void start() {
    struct Winsock {
        Winsock() {
            WSADATA data;
            WSAStartup(MAKEWORD(2, 2), &data);
        }
        ~Winsock() { WSACleanup(); }
        Winsock(const Winsock&) = delete;
        Winsock& operator=(const Winsock&) = delete;
        Winsock(Winsock&&) = delete;
        Winsock& operator=(Winsock&&) = delete;
    };
    static Winsock once;
}
int error() { return WSAGetLastError(); }
bool would_block(int e) { return e == WSAEWOULDBLOCK; }
bool refused_by_it(int e) { return e == WSAECONNREFUSED; }
void shut(Socket s) { closesocket(s); }
bool make_non_blocking(Socket s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
#else
using Socket = int;
constexpr Socket kNone = -1;
constexpr int kSendFlags = MSG_NOSIGNAL;
constexpr int kShutSend = SHUT_WR;
void start() {}
int error() { return errno; }
bool would_block(int e) { return e == EWOULDBLOCK || e == EAGAIN || e == EINPROGRESS; }
bool refused_by_it(int e) { return e == ECONNREFUSED; }
void shut(Socket s) { ::close(s); }
bool make_non_blocking(Socket s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK) == 0; }
#endif

void set(Socket s, int level, int name, const void* value, std::size_t size) {
    setsockopt(s, level, name, static_cast<const char*>(value), static_cast<socklen_t>(size));
}

sockaddr_in address_of(std::uint32_t address, std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(address);
    a.sin_port = htons(port);
    return a;
}

Socket open_socket(int type, int protocol) {
    start();
    const Socket s = socket(AF_INET, type, protocol);
    if (s != kNone && !make_non_blocking(s)) {
        shut(s);
        return kNone;
    }
    return s;
}

class SocketStream : public Outside::Stream {
public:
    SocketStream() = default;  // lost from the start
    SocketStream(const SocketStream&) = delete;
    SocketStream& operator=(const SocketStream&) = delete;
    SocketStream(SocketStream&&) = delete;
    SocketStream& operator=(SocketStream&&) = delete;
    // There is no port 0: some systems would say that it refuses.
    SocketStream(std::uint32_t to, std::uint16_t port) : s_(port ? open_socket(SOCK_STREAM, IPPROTO_TCP) : kNone) {
        if (s_ == kNone)
            return;
        const int on = 1;
        set(s_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        const sockaddr_in at = address_of(to, port);
        if (::connect(s_, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0) {
            state_ = State::Open;
        } else if (const int e = error(); would_block(e)) {
            state_ = State::Connecting;
        } else {
            fail(refused_by_it(e) ? State::Refused : State::Lost);
        }
    }

    ~SocketStream() override {
        if (s_ == kNone)
            return;
        // Both ways ended: closed in order, and what was taken still goes. Else reset.
        // Windows resets nothing once our way has been shut: what was taken still goes then too.
        if (!(finished_ && ended())) {
            const linger reset{1, 0};
            set(s_, SOL_SOCKET, SO_LINGER, &reset, sizeof reset);
        }
        if (s_ != kNone)
            shut(s_);
    }

    State state() override {
        if (state_ == State::Connecting) {
            look_at_connect();
        } else if (state_ == State::Open) {
            peek();  // a reset shows even if nothing is read or written
        }
        return state_;
    }

    std::size_t send(ByteSpan data) override {
        if (state() != State::Open || finished_)
            return 0;
        std::size_t sent = 0;
        while (sent < data.size()) {
            const int part = static_cast<int>(std::min<std::size_t>(data.size() - sent, 1 << 16));
            const auto n = ::send(s_, reinterpret_cast<const char*>(data.data() + sent), part, kSendFlags);
            if (n <= 0) {
                if (!would_block(error()))
                    fail(State::Lost);
                break;
            }
            sent += static_cast<std::size_t>(n);
        }
        return sent;
    }

    std::size_t receive(Bytes& in, std::size_t max) override {
        if (state_ == State::Connecting)
            look_at_connect();
        std::size_t got = 0;
        char buffer[65536];
        while (state_ == State::Open && !ended_ && got < max) {
            const int part = static_cast<int>(std::min<std::size_t>(max - got, sizeof buffer));
            const auto n = recv(s_, buffer, part, 0);
            if (n == 0) {
                ended_ = true;
            } else if (n < 0) {
                if (!would_block(error()))
                    fail(State::Lost);
                break;
            } else {
                in.insert(in.end(), buffer, buffer + n);
                got += static_cast<std::size_t>(n);
            }
        }
        return got;
    }

    bool ended() override {
        if (state_ == State::Open)
            peek();
        return ended_;
    }

    void finish_sending() override {
        if (finished_ || (state_ != State::Open && state_ != State::Connecting))
            return;
        finished_ = true;
        if (state_ == State::Open)
            shutdown(s_, kShutSend);
    }

private:
    Socket s_ = kNone;
    State state_ = State::Lost;
    bool ended_ = false, finished_ = false;  // their end has been seen; ours has been asked for

    void fail(State state) {
        state_ = state;
        shut(s_);
        s_ = kNone;
    }

    // Sees the other side's end, or a reset, without taking anything.
    void peek() {
        if (ended_)
            return;
        char byte;
        const auto n = recv(s_, &byte, 1, MSG_PEEK);
        if (n == 0) {
            ended_ = true;
        } else if (n < 0 && !would_block(error())) {
            fail(State::Lost);
        }
    }

    void look_at_connect() {
        // Writable when connected. A refusal is an "exception" on Windows, writable elsewhere.
        fd_set writable;
        fd_set failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s_, &writable);
        FD_SET(s_, &failed);
        timeval none{};
        if (select(static_cast<int>(s_) + 1, nullptr, &writable, &failed, &none) <= 0)
            return;
        int e = 0;
        socklen_t size = sizeof e;
        getsockopt(s_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &size);
        if (FD_ISSET(s_, &failed) || e != 0) {
            fail(refused_by_it(e) ? State::Refused : State::Lost);
            return;
        }
        state_ = State::Open;
        if (finished_)
            shutdown(s_, kShutSend);
    }
};

class SocketDatagrams : public Outside::Datagrams {
public:
    explicit SocketDatagrams(Socket s) : s_(s) {
#ifdef _WIN32
        // An ICMP answer would else come out of the next receive as an error.
        BOOL off = FALSE;
        DWORD done = 0;
        for (const DWORD code : {SIO_UDP_CONNRESET, SIO_UDP_NETRESET})
            WSAIoctl(s_, code, &off, sizeof off, nullptr, 0, &done, nullptr, nullptr);
#elif defined(__APPLE__)
        const int whole = 65535;  // the longest datagram that may be sent is this buffer's size: else 9216 bytes
        set(s_, SOL_SOCKET, SO_SNDBUF, &whole, sizeof whole);
#endif
    }
    ~SocketDatagrams() override { shut(s_); }
    SocketDatagrams(const SocketDatagrams&) = delete;
    SocketDatagrams& operator=(const SocketDatagrams&) = delete;
    SocketDatagrams(SocketDatagrams&&) = delete;
    SocketDatagrams& operator=(SocketDatagrams&&) = delete;

    bool send(std::uint32_t to, std::uint16_t port, ByteSpan data) override {
        const sockaddr_in at = address_of(to, port);
        const auto n = sendto(s_, reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), kSendFlags,
                              reinterpret_cast<const sockaddr*>(&at), sizeof at);
        return n >= 0 && static_cast<std::size_t>(n) == data.size();
    }

    bool receive(std::uint32_t& from, std::uint16_t& port, Bytes& data) override {
        char buffer[65536];
        sockaddr_in at{};
        socklen_t size = sizeof at;
        const auto n = recvfrom(s_, buffer, sizeof buffer, 0, reinterpret_cast<sockaddr*>(&at), &size);
        if (n < 0)
            return false;
        from = ntohl(at.sin_addr.s_addr);
        port = ntohs(at.sin_port);
        data.assign(buffer, buffer + n);
        return true;
    }

private:
    Socket s_;
};

// What the PC says of itself.
struct PcNetwork {
    bool known = false;  // the addresses have been read
    std::vector<std::uint32_t> own;
    std::uint32_t name_server = 0;
};

#ifdef _WIN32
bool read_pc(PcNetwork& out) {
    constexpr ULONG kFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16 * 1024;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    std::vector<std::uint64_t> buffer;
    for (int tries = 0; tries < 3 && result == ERROR_BUFFER_OVERFLOW; tries++) {
        buffer.resize(size / 8 + 1);
        result = GetAdaptersAddresses(AF_INET, kFlags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),
                                      &size);
    }
    if (result != NO_ERROR)
        return false;
    const auto ipv4 = [](const SOCKET_ADDRESS& a) {
        return a.lpSockaddr && a.lpSockaddr->sa_family == AF_INET
                   ? ntohl(reinterpret_cast<const sockaddr_in*>(a.lpSockaddr)->sin_addr.s_addr)
                   : 0u;
    };
    ULONG best = 0;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (const std::uint32_t address = ipv4(u->Address))
                out.own.push_back(address);
        }
        // The DNS server of the connected adapter that the PC likes best.
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK ||
            (out.name_server && a->Ipv4Metric >= best))
            continue;
        for (auto* d = a->FirstDnsServerAddress; d; d = d->Next) {
            if (const std::uint32_t address = ipv4(d->Address)) {
                out.name_server = address;
                best = a->Ipv4Metric;
                break;
            }
        }
    }
    return true;
}
#else
bool read_pc(PcNetwork& out) {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0)
        return false;
    for (const ifaddrs* a = list; a; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET)
            out.own.push_back(ntohl(reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr));
    freeifaddrs(list);
    std::ifstream file("/etc/resolv.conf");
    for (std::string word; !out.name_server && file >> word;) {
        in_addr address{};
        if (word == "nameserver" && file >> word && inet_pton(AF_INET, word.c_str(), &address) == 1)
            out.name_server = ntohl(address.s_addr);
    }
    return true;
}
#endif

class PcOutside : public Outside {
public:
    explicit PcOutside(bool lan) : lan_(lan) { start(); }

    std::string refusal(std::uint32_t address) const override {
        const PcNetwork& pc = network();
        const std::string why = net::refusal_of(address, pc.own, lan_);
        // Without the list the PC itself cannot be told apart from others.
        return why.empty() && !pc.known ? "an address while this PC's own are not known" : why;
    }

    std::unique_ptr<Stream> connect(std::uint32_t address, std::uint16_t port) override {
        if (!refusal(address).empty())
            return std::make_unique<SocketStream>();
        return std::make_unique<SocketStream>(address, port);
    }

    std::unique_ptr<Datagrams> datagrams() override {
        std::unique_ptr<Datagrams> socket = net::open_datagrams();
        if (!socket)
            return nullptr;
        // Holds every datagram to the rules, whatever its sender has asked before.
        struct Held : Datagrams {
            const PcOutside& outside;
            std::unique_ptr<Datagrams> socket;
            Held(const PcOutside& outside, std::unique_ptr<Datagrams> socket)
                : outside(outside), socket(std::move(socket)) {}
            bool send(std::uint32_t to, std::uint16_t port, ByteSpan data) override {
                return net::may_send(to, port, outside.name_server(), !outside.refusal(to).empty()) &&
                       socket->send(to, port, data);
            }
            bool receive(std::uint32_t& from, std::uint16_t& port, Bytes& data) override {
                return socket->receive(from, port, data);
            }
        };
        return std::make_unique<Held>(*this, std::move(socket));
    }

    std::uint32_t name_server() const override { return network().name_server; }

private:
    static constexpr std::chrono::seconds kAgain{5};  // the PC's time (docs/STANDINS.md)
    const bool lan_;
    mutable PcNetwork pc_;
    mutable std::chrono::steady_clock::time_point read_at_;
    mutable bool read_ = false;

    const PcNetwork& network() const {
        const auto now = std::chrono::steady_clock::now();
        if (!read_ || now - read_at_ >= kAgain) {
            PcNetwork fresh;
            fresh.known = read_pc(fresh);
            // A read that fails leaves what was known.
            if (fresh.known || !pc_.known)
                pc_ = std::move(fresh);
            read_at_ = now;
            read_ = true;
        }
        return pc_;
    }
};

}  // namespace

namespace net {

std::string refusal_of(std::uint32_t address, std::span<const std::uint32_t> own, bool lan) {
    const auto in = [address](std::uint32_t base, int bits) { return (address ^ base) >> (32 - bits) == 0; };
    if (in(0x7F000000, 8) || std::ranges::find(own, address) != own.end())
        return "this PC";
    if (in(0x00000000, 8))
        return "an address nothing is at";
    if (in(0xA9FE0000, 16))
        return "a link-local address";
    if (in(0xE0000000, 4))
        return "multicast";
    if (in(0xF0000000, 4))
        return "a reserved or broadcast address";
    if (in(Router::kGateway, 24))
        return "the emulated network";
    // 10/8, 172.16/12, 192.168/16, and 100.64/10 which providers and VPNs use.
    if (!lan && (in(0x0A000000, 8) || in(0xAC100000, 12) || in(0xC0A80000, 16) || in(0x64400000, 10)))
        return "the home network";
    return {};
}

bool may_send(std::uint32_t to, std::uint16_t port, std::uint32_t name_server, bool refused) {
    return !refused || (name_server && to == name_server && port == 53);
}

std::unique_ptr<Outside::Stream> open_stream(std::uint32_t address, std::uint16_t port) {
    return std::make_unique<SocketStream>(address, port);
}

std::unique_ptr<Outside::Datagrams> open_datagrams() {
    const Socket s = open_socket(SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNone)
        return nullptr;
    return std::make_unique<SocketDatagrams>(s);
}

}  // namespace net

std::unique_ptr<Outside> make_outside(bool lan) { return std::make_unique<PcOutside>(lan); }

}  // namespace vitaemu
