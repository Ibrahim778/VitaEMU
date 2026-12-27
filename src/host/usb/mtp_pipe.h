// MTP over the console's three pipes (PTP's generic containers, USB still-image class). The
// pipe owns no clock: UsbHost calls step() when a packet may move.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>

#include "host/usb/mtp_link.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

// One control transfer with no data stage or an IN one, a packet at a time.
class UsbControl {
public:
    enum class Step { Wait, Moved, Done, Failed };  // Wait: the device said Nak

    // `packet_size` is endpoint 0's.
    void start(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t index,
               std::uint16_t length, unsigned packet_size = 64);
    Step step(UsbLink& device);
    const Bytes& data() const { return data_; }
    std::size_t moved() const { return moved_; }  // the bytes of the last packet

private:
    enum class Stage { Setup, DataIn, StatusIn, StatusOut };

    std::array<std::uint8_t, 8> setup_{};
    Stage stage_ = Stage::Setup;
    unsigned length_ = 0, packet_size_ = 64;
    std::size_t moved_ = 0;
    Bytes data_, packet_;
};

struct MtpEndpoints {
    std::uint8_t interface_number = 0;
    unsigned in = 0, out = 0, interrupt = 0;  // endpoint numbers
    unsigned in_size = 512, out_size = 512;   // packet sizes
};

class MtpPipe : public MtpLink {
public:
    enum class Step {
        Idle,   // nothing to do before the device's on_change
        Moved,  // a packet went over the wire
        Later,  // try again after a while: the console says it is busy
    };

    // `wake` is called when a transaction begins: the owner then calls step() in its own time.
    MtpPipe(UsbLink& device, MtpProgram& program, UsbLog log, const MtpEndpoints& endpoints,
            std::function<void()> wake);

    void transact(const MtpMessage& command, const Bytes* data, std::function<void(Result)> done) override;
    bool busy() const override { return static_cast<bool>(done_); }

    // Moves at most one packet. `done` and MtpProgram::event are called from here.
    Step step();
    std::size_t moved() const { return moved_; }  // the bytes of the last packet
    // The link is over: tells the program, once. A transaction under way is dropped.
    void detach();

private:
    enum class Phase {
        Command,   // the command container is going out
        DataOut,   // the data container is going out
        Answer,    // waiting for a data or response container
        DataIn,    // inside a data container
        DataZlp,   // it ended on a full packet: an empty one is due
    };
    enum class Recovery { None, Status, Clear };

    Step send();
    Step receive();
    Step events();
    Step recover();
    void stalled(unsigned address);
    void took(const Bytes& packet);
    void finish(MtpMessage response);
    void fail(const std::string& why);  // log, and stop using the pipes

    UsbLink& device_;
    MtpProgram& program_;
    UsbLog log_;
    MtpEndpoints ep_;
    std::function<void()> wake_;
    bool dead_ = false;
    bool events_stalled_ = false;

    std::function<void(Result)> done_;
    MtpMessage command_;
    Phase phase_ = Phase::Command;
    Bytes send_, send_data_;  // the container going out, and the one after it (or empty)
    std::size_t sent_ = 0, moved_ = 0;
    Bytes packet_, data_;
    std::uint64_t data_length_ = 0;  // of the data container, its header included; 0: not said
    bool had_data_ = false, cut_short_ = false;

    Recovery recovery_ = Recovery::None;
    UsbControl control_;
    std::vector<unsigned> to_clear_;  // endpoint addresses
    unsigned stalled_address_ = 0;
    std::uint16_t status_ = 0;
    unsigned status_tries_ = 0;
};

}  // namespace vitaemu
