// The console's MTP service as a program on a PC sees it, over whatever cable.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct MtpMessage {  // a command, a response or an event
    std::uint16_t code = 0;
    std::uint32_t transaction = 0;
    std::vector<std::uint32_t> parameters;  // 0 to 5
};

class MtpLink {
public:
    struct Result {
        MtpMessage response;
        Bytes data;  // from the console; empty if it sent none
    };

    virtual ~MtpLink() = default;
    // One transaction. `data` goes to the console after the command unless it is null (an
    // empty one is sent as such). `done` comes later, on the machine's thread, never from
    // inside this call. One at a time: std::logic_error while another is under way.
    virtual void transact(const MtpMessage& command, const Bytes* data, std::function<void(Result)> done) = 0;
    virtual bool busy() const = 0;
};

// A program on the PC. Everything here is called on the machine's thread.
class MtpProgram {
public:
    virtual ~MtpProgram() = default;
    // The console is configured and its MTP pipes are open. `link` lives until detached().
    virtual void attached(MtpLink& link) = 0;
    // The cable is out, or the console has left the bus. A transaction under way is dropped:
    // its `done` never comes.
    virtual void detached() = 0;
    virtual void event(const MtpMessage& message) = 0;
};

// Where such a program says what it does: one line for the user, without a line end.
using UsbLog = std::function<void(const std::string& line)>;

}  // namespace vitaemu
