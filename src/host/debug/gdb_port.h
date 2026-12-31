// A TCP port of this PC, 127.0.0.1 alone, at which GDB finds the ARM cores of the machine: vitaemu run --gdb.
// docs/debugging.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/scheduler.h"
#include "cpu/arm/arm_core.h"
#include "host/debug/gdb_server.h"
#include "host/debug/programs.h"
#include "host/net/net_socket.h"
#include "machine/debugger.h"

namespace vitaemu {

// Everything here happens on the machine's thread: once in each millisecond of its clock, and for as long as GDB
// holds it. The console knows nothing of it, and no time passes for it.
class GdbPort : public Debugger, private GdbTarget {
public:
    // 0: the system chooses. std::runtime_error if the port cannot be had. `say` is told who comes and goes.
    GdbPort(std::uint16_t port, std::function<void(const std::string&)> say);
    std::uint16_t port() const { return listener_.port(); }

    void attached(VitaMachine& machine) override;
    void detached() override;

private:
    std::vector<Thread> threads() override;
    std::optional<GdbRegisters> registers(std::uint32_t thread) override;
    bool set_registers(std::uint32_t thread, const GdbRegisters& all) override;
    Bytes read(std::uint32_t address, std::uint32_t size) override;
    bool write(std::uint32_t address, ByteSpan data) override;
    bool stop_at(std::uint32_t address, bool on) override;
    bool watch(std::uint32_t address, std::uint32_t size, Watch what, bool on) override;
    void go(std::optional<std::uint32_t> step) override;
    void stop() override;
    void leave() override;
    std::vector<Library> libraries() override;
    std::vector<std::uint32_t> program() override;
    std::string command(std::string_view line) override;

    void arm();
    void look();
    bool serve();  // whether anything came
    void send();
    void hang_up(const std::string& why);
    void hold();
    void hold_now(const GdbStop& stop);
    void told(const GdbStop& stop);
    void place_stops();
    std::uint8_t* memory(std::uint32_t physical) const;

    // A stop on a core belongs to the thread there, or to the core itself, 1 to 4, when it is in none.
    std::uint32_t thread_on(unsigned core);
    std::optional<unsigned> core_of(std::uint32_t thread);
    std::optional<ProgramThread> find(std::uint32_t thread);
    // Whether its registers are those of the core now, and not what the kernel saved as it came in.
    bool lives(unsigned core) const;
    bool asked(unsigned core, const ArmStopped& s);
    void crashed(unsigned core, const ArmCore::Fault& f);
    // One instruction of a thread: false if it takes the console to go on, up to a stop of its own.
    bool step(std::uint32_t thread);
    void choose(std::uint32_t process);
    bool choose();  // the program that somebody has started, or else the shell
    std::string title(std::uint32_t process) const;
    static std::string place(std::uint32_t address, const std::vector<ProgramModule>& in);
    std::string calls(const GdbRegisters& at, const std::vector<ProgramModule>& in, std::uint32_t stack_end) const;
    std::string crash_text(std::uint32_t thread, const GdbRegisters& at, const char* why, std::uint32_t address);
    std::string profile(std::string_view rest);

    std::function<void(const std::string&)> say_;
    NetListener listener_;
    std::optional<NetStream> pc_;
    GdbServer server_{*this};
    std::string out_;
    VitaMachine* machine_ = nullptr;
    std::uint64_t timer_ = 0;
    Programs programs_;
    std::uint32_t process_ = 0;  // the one that is debugged; 0: only the cores

    bool held_ = false;
    std::optional<GdbStop> why_;         // the machine is about to be held, or is
    unsigned stopped_core_ = 0;          // where
    std::optional<std::uint32_t> step_;  // to be done before it goes on
    // Where each core was as it went on: the instruction there does not stop it once more.
    std::array<std::optional<std::uint32_t>, 4> passes_;
    std::set<std::uint32_t> places_;
    std::vector<ArmWatched> watched_;
    struct Once {
        std::uint32_t at = 0, thread = 0;
    };
    std::optional<Once> once_;  // the end of a step that goes through the kernel
    std::string awaited_;       // a program that is to be held as it starts
    // Some programs live by faults and catch them themselves, as an emulator with a recompiler does: these are only
    // counted.
    bool crashes_held_ = true;
    std::uint64_t crashes_passed_ = 0;

    // The last crash: the registers as they were, before the kernel took over.
    struct Crash {
        std::uint32_t thread = 0;
        GdbRegisters at;
    };
    std::optional<Crash> crash_;
    // How often a thread was found where, by the clock of the machine.
    struct Sample {
        std::uint32_t process = 0, thread = 0, pc = 0;
        auto operator<=>(const Sample&) const = default;
    };
    std::map<Sample, std::uint64_t> samples_;
    std::uint64_t sampled_ = 0;
    std::optional<Picoseconds> each_;  // the time between two
    std::uint64_t sampler_ = 0;
    void sample();
};

}  // namespace vitaemu
