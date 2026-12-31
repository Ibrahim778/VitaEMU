// GDB's remote protocol for an ARM program, as a stub on a console would speak it: the words, not the wires and not
// what is debugged. docs/debugging.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct GdbRegisters {
    std::array<std::uint32_t, 16> r{};
    std::uint32_t cpsr = 0;
    std::array<std::uint64_t, 32> d{};
    std::uint32_t fpscr = 0;
    bool wide = true;  // d and fpscr are known
};

struct GdbStop {
    enum class Why : std::uint8_t { Asked, Place, Read, Write, Step, Crash, Trap, Undefined } why = Why::Asked;
    std::uint32_t thread = 0;
    std::uint32_t address = 0;  // Read and Write: what was watched
};

// What is debugged. It stands still while any of these is called.
class GdbTarget {
public:
    struct Thread {
        std::uint32_t id = 0;  // not 0
        std::string name, state;
    };
    struct Library {
        std::string name;
        std::vector<std::uint32_t> segments;  // where each begins
    };
    enum class Watch : std::uint8_t { Write, Read, Both };

    GdbTarget() = default;
    virtual ~GdbTarget() = default;
    GdbTarget(const GdbTarget&) = delete;
    GdbTarget& operator=(const GdbTarget&) = delete;
    GdbTarget(GdbTarget&&) = delete;
    GdbTarget& operator=(GdbTarget&&) = delete;

    virtual std::vector<Thread> threads() = 0;
    virtual std::optional<GdbRegisters> registers(std::uint32_t thread) = 0;
    virtual bool set_registers(std::uint32_t thread, const GdbRegisters& all) = 0;
    // As much of it as can be had from its beginning on.
    virtual Bytes read(std::uint32_t address, std::uint32_t size) = 0;
    virtual bool write(std::uint32_t address, ByteSpan data) = 0;
    virtual bool stop_at(std::uint32_t address, bool on) = 0;
    virtual bool watch(std::uint32_t address, std::uint32_t size, Watch what, bool on) = 0;
    // Everything goes on, or first that thread by one instruction and then nothing.
    virtual void go(std::optional<std::uint32_t> step) = 0;
    virtual void stop() = 0;
    // The PC has gone, or wants nothing more: all stops are off and everything goes on.
    virtual void leave() = 0;
    virtual std::vector<Library> libraries() = 0;
    // Where the program itself is: its code, and its data if it has some.
    virtual std::vector<std::uint32_t> program() = 0;
    // A line after "monitor": what is to be printed.
    virtual std::string command(std::string_view line) = 0;
};

class GdbServer {
public:
    explicit GdbServer(GdbTarget& target) : target_(target) {}

    // Another PC has come, or none is there any more.
    void begin();
    // What has come from it; what is to be sent is added to `out`. False: it wants to be left alone, or is not GDB.
    bool take(std::string_view in, std::string& out);
    // The target has stopped, or has ended.
    void stopped(const GdbStop& stop, std::string& out);
    void ended(std::string& out);

    static std::string packet(std::string_view body);

private:
    std::string answer(std::string_view body, bool& left);
    std::string ask(std::string_view body);
    std::string set(std::string_view body);
    std::string go(std::string_view body);
    std::string stops(std::string_view body, bool on);
    std::string xml(std::string_view body);
    std::string reason();
    std::uint32_t chosen();
    static std::string part(const std::string& all, std::string_view range);

    GdbTarget& target_;
    std::string in_;
    bool acks_ = true;
    bool goes_ = false;  // the target runs: a stop is to be told
    std::uint32_t thread_ = 0;
    GdbStop stop_;
};

}  // namespace vitaemu
