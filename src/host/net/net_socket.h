// Non-blocking TCP over the loopback interface, and only that. No call here waits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/bytes.h"

namespace vitaemu {

class NetStream {
public:
    enum class State { Connecting, Open, Closed };

    NetStream() = default;  // closed
    NetStream(NetStream&& other) noexcept;
    NetStream& operator=(NetStream&& other) noexcept;
    NetStream(const NetStream&) = delete;
    NetStream& operator=(const NetStream&) = delete;
    ~NetStream() { close(); }

    // Starts a connection to 127.0.0.1. state() tells how it went.
    static NetStream connect_loopback(std::uint16_t port);

    // Closed: never opened, refused, or broken. A peer that only stopped sending shows in receive().
    State state();
    // Takes what the socket has room for, perhaps nothing, and returns how much.
    std::size_t send(ByteSpan data);
    // Appends what has arrived, at most `max` bytes, and returns how much. The end of the
    // peer's stream closes this one, after all data before it has been given out.
    std::size_t receive(Bytes& in, std::size_t max);
    // No more will be sent; receive() still works.
    void finish_sending() const;
    void close();

private:
    friend class NetListener;
    std::intptr_t handle_ = -1;
    bool connecting_ = false;
};

// A stream, what has come in over it, and what is still to go out.
struct NetChannel {
    NetStream stream;
    Bytes in, out;
    std::size_t sent = 0;  // of `out`

    bool flush();  // true when `out` is all gone
};

class NetListener {
public:
    NetListener() = default;
    NetListener(const NetListener&) = delete;
    NetListener& operator=(const NetListener&) = delete;
    NetListener(NetListener&&) = delete;
    NetListener& operator=(NetListener&&) = delete;
    ~NetListener() { close(); }

    // Listens on 127.0.0.1; port 0 lets the system choose. False if it cannot.
    bool listen_loopback(std::uint16_t port);
    std::uint16_t port() const { return port_; }
    std::optional<NetStream> accept() const;
    void close();

private:
    std::intptr_t handle_ = -1;
    std::uint16_t port_ = 0;
};

}  // namespace vitaemu
