// An OHCI controller's lists of transfers in memory: endpoint descriptors (ED) with their
// transfer descriptors (TD), walked once a frame. Public specification: OpenHCI 1.0a, chapters
// 4 and 6.
#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>

#include "core/bus.h"
#include "hw/usb/usb_node.h"

namespace vitaemu {

// Something in the lists that is wrong, or that is not modelled.
struct OhciFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class OhciLists {
public:
    // What a frame holds, in bytes at full speed, and what a packet takes beside its data (USB 2.0, 5.6 to 5.8).
    static constexpr unsigned kFrameBytes = 1500, kPacketBytes = 13;
    static constexpr std::uint32_t kOverrun = 1,
                                   kDoneWritten = 2;  // HcInterruptStatus: SchedulingOverrun, WritebackDoneHead

    // A list's registers: its head, the ED whose turn it is, and "filled" of HcCommandStatus.
    struct List {
        std::uint32_t head = 0, current = 0;
        bool filled = false;
    };
    List control, bulk;

    struct Frame {
        std::uint32_t number = 0;
        std::uint32_t switches = 0;  // HcControl
        bool done_free = true;       // software has seen the last done queue
        bool others = false;         // another interrupt is waiting
    };

    explicit OhciLists(Bus& memory) : memory_(memory) {}
    void reset();  // the controller's
    std::uint32_t done_head() const { return done_; }
    // One frame. `area`: the communications area (HCCA). `root`: who is at the port. Returns bits
    // for HcInterruptStatus. Throws OhciFault.
    std::uint32_t frame(Addr area, const Frame& frame, UsbNode& root);

private:
    using Ed = std::array<std::uint32_t, 4>;
    using Td = std::array<std::uint32_t, 4>;
    struct Round;  // one time round a list

    using IsochronousTd = std::array<std::uint32_t, 8>;
    template <std::size_t N>
    std::array<std::uint32_t, N> words(Addr at) const;
    void store(Addr at, std::uint32_t value);
    void periodic(std::uint32_t at, const Frame& frame, UsbNode& root);
    void nonperiodic(std::uint32_t switches, UsbNode& root);
    bool step(Round& round, UsbNode& root);
    static bool has_work(const Ed& ed);
    void serve(Addr at, Ed& ed, UsbNode& root);
    void isochronous(Addr at, Ed& ed, std::uint32_t frame, UsbNode& root);
    void packet(const Ed& ed, Addr td_at, const IsochronousTd& td, unsigned number, UsbNode& root);
    void retire(Addr at, Ed& ed, Addr td_at, const Td& td);
    void hand_on(Addr at, Ed& ed, Addr td_at, std::uint32_t next, std::uint32_t state);
    std::uint32_t copy(const Td& td, std::uint8_t* data, std::uint32_t size, bool to_memory);

    Bus& memory_;
    std::uint32_t done_ = 0;  // HcDoneHead
    static constexpr unsigned kNobodyWaits = 7;
    unsigned done_in_ = kNobodyWaits;  // frames until it is handed over
    unsigned room_ = 0;                // left in this frame
    bool full_ = false, moved_ = false;
};

}  // namespace vitaemu
