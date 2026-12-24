// The world outside, as the router needs it: connections and datagrams to addresses of the internet.
// No call here waits. docs/superpowers/specs/2026-12-24-network-design.md, 5.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "common/bytes.h"

namespace vitaemu {

class Outside {
public:
    // A TCP connection. Destroyed before both ways have ended, it is reset.
    class Stream {
    public:
        enum class State {
            Connecting,
            Open,     // also when one way or both have ended in order
            Refused,  // the other side answered that nobody listens
            Lost,     // never answered, or reset while open
        };
        virtual ~Stream() = default;
        virtual State state() = 0;
        // Takes what there is room for, perhaps nothing, and returns how much.
        virtual std::size_t send(ByteSpan data) = 0;
        // Appends what has arrived, at most `max` bytes, and returns how much.
        virtual std::size_t receive(Bytes& in, std::size_t max) = 0;
        // The other side has said that it sends no more, and receive() has given out all before that.
        virtual bool ended() = 0;
        // This side sends no more. receive() still works.
        virtual void finish_sending() = 0;
    };

    // One UDP port of the PC, for one of the console's.
    class Datagrams {
    public:
        virtual ~Datagrams() = default;
        // False if it was not sent.
        virtual bool send(std::uint32_t to, std::uint16_t port, ByteSpan data) = 0;
        // The next one that has come, or false.
        virtual bool receive(std::uint32_t& from, std::uint16_t& port, Bytes& data) = 0;
    };

    virtual ~Outside() = default;
    // Why this address may not be reached, or an empty string if it may. Asked before each connect() and send().
    virtual std::string refusal(std::uint32_t address) const = 0;
    // Never nullptr: what cannot even be started is Lost.
    virtual std::unique_ptr<Stream> connect(std::uint32_t address, std::uint16_t port) = 0;
    // nullptr if there is no socket to be had.
    virtual std::unique_ptr<Datagrams> datagrams() = 0;
    // Where the PC sends its own questions about names, or 0. refusal() does not count for it.
    virtual std::uint32_t name_server() const = 0;
};

// The PC's own network. `lan`: the home network (private ranges) may be reached too. The PC itself never.
std::unique_ptr<Outside> make_outside(bool lan);

}  // namespace vitaemu
