// The only code that knows the platform's sockets.
#include "host/net/net_socket.h"

#include <algorithm>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>

#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace vitaemu {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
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
bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
void shut(Socket s) { closesocket(s); }
void make_non_blocking(Socket s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
#else
using Socket = int;
constexpr int kSendFlags = MSG_NOSIGNAL;
constexpr int kShutSend = SHUT_WR;
void start() {}
bool would_block() { return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS; }
void shut(Socket s) { ::close(s); }
void make_non_blocking(Socket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

Socket sock(std::intptr_t handle) { return static_cast<Socket>(handle); }

sockaddr_in loopback(std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    return a;
}

void set(Socket s, int level, int name, int value) {
    setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
}

void prepare(Socket s) {
    make_non_blocking(s);
    set(s, IPPROTO_TCP, TCP_NODELAY, 1);
    set(s, SOL_SOCKET, SO_SNDBUF, 1 << 20);
    set(s, SOL_SOCKET, SO_RCVBUF, 1 << 20);
}

std::intptr_t open_socket() {
    start();
    const Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const auto handle = static_cast<std::intptr_t>(s);
    if (handle != -1)
        prepare(s);
    return handle;
}

}  // namespace

NetStream::NetStream(NetStream&& other) noexcept
    : handle_(std::exchange(other.handle_, -1)), connecting_(other.connecting_) {}

NetStream& NetStream::operator=(NetStream&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, -1);
        connecting_ = other.connecting_;
    }
    return *this;
}

NetStream NetStream::connect_loopback(std::uint16_t port) {
    NetStream stream;
    stream.handle_ = open_socket();
    if (stream.handle_ == -1)
        return stream;
    const sockaddr_in to = loopback(port);
    if (connect(sock(stream.handle_), reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) {
        if (would_block()) {
            stream.connecting_ = true;
        } else {
            stream.close();
        }
    }
    return stream;
}

NetStream::State NetStream::state() {
    if (handle_ == -1)
        return State::Closed;
    if (!connecting_)
        return State::Open;
    // Writable when connected. A refusal is an "exception" on Windows, writable elsewhere.
    fd_set writable;
    fd_set failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(sock(handle_), &writable);
    FD_SET(sock(handle_), &failed);
    timeval none{};
    if (select(static_cast<int>(handle_) + 1, nullptr, &writable, &failed, &none) <= 0)
        return State::Connecting;
    int error = 0;
    socklen_t size = sizeof(error);
    getsockopt(sock(handle_), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size);
    if (FD_ISSET(sock(handle_), &failed) || error != 0) {
        close();
        return State::Closed;
    }
    connecting_ = false;
    return State::Open;
}

std::size_t NetStream::send(ByteSpan data) {
    std::size_t sent = 0;
    while (handle_ != -1 && !connecting_ && sent < data.size()) {
        const int part = static_cast<int>(std::min<std::size_t>(data.size() - sent, 1 << 20));
        const auto n = ::send(sock(handle_), reinterpret_cast<const char*>(data.data() + sent), part, kSendFlags);
        if (n <= 0) {
            if (!would_block())
                close();
            break;
        }
        sent += static_cast<std::size_t>(n);
    }
    return sent;
}

std::size_t NetStream::receive(Bytes& in, std::size_t max) {
    std::size_t got = 0;
    char buffer[65536];
    while (handle_ != -1 && !connecting_ && got < max) {
        const int part = static_cast<int>(std::min<std::size_t>(max - got, sizeof(buffer)));
        const auto n = recv(sock(handle_), buffer, part, 0);
        if (n <= 0) {
            if (n == 0 || !would_block())
                close();
            break;
        }
        in.insert(in.end(), buffer, buffer + n);
        got += static_cast<std::size_t>(n);
    }
    return got;
}

void NetStream::finish_sending() const {
    if (handle_ != -1)
        shutdown(sock(handle_), kShutSend);
}

void NetStream::close() {
    if (handle_ != -1)
        shut(sock(handle_));
    handle_ = -1;
    connecting_ = false;
}

bool NetChannel::flush() {
    if (sent < out.size())
        sent += stream.send(ByteSpan(out).subspan(sent));
    if (sent < out.size())
        return false;
    out.clear();
    sent = 0;
    return true;
}

bool NetListener::listen_loopback(std::uint16_t port) {
    close();
    handle_ = open_socket();
    if (handle_ == -1)
        return false;
#ifdef _WIN32
    set(sock(handle_), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);  // nobody may take the port over
#else
    set(sock(handle_), SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    sockaddr_in at = loopback(port);
    socklen_t size = sizeof(at);
    if (bind(sock(handle_), reinterpret_cast<const sockaddr*>(&at), size) != 0 || listen(sock(handle_), 4) != 0 ||
        getsockname(sock(handle_), reinterpret_cast<sockaddr*>(&at), &size) != 0) {
        close();
        return false;
    }
    port_ = ntohs(at.sin_port);
    return true;
}

std::optional<NetStream> NetListener::accept() const {
    if (handle_ == -1)
        return std::nullopt;
    const Socket s = ::accept(sock(handle_), nullptr, nullptr);
    if (static_cast<std::intptr_t>(s) == -1)
        return std::nullopt;
    prepare(s);
    NetStream stream;
    stream.handle_ = static_cast<std::intptr_t>(s);
    return stream;
}

void NetListener::close() {
    if (handle_ != -1)
        shut(sock(handle_));
    handle_ = -1;
    port_ = 0;
}

}  // namespace vitaemu
