// What runs on the console, as a debugger wants to see it: the processes, their threads and modules, read from the
// kernel's own memory. Nothing is asked of the firmware and nothing is changed. The layouts are those of 3.65, found
// by looking (docs/debugging.md); what does not look like them is taken for nothing.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

struct ProgramThread {
    std::uint32_t object = 0;  // where the kernel keeps it
    std::uint32_t id = 0;      // as the program knows it, 0x4001....
    std::uint32_t kernel_id = 0;
    std::uint32_t process = 0;
    std::uint32_t state = 0;  // 1 running, 2 ready, 8 waiting, 16 at rest
    std::uint32_t priority = 0;
    std::uint32_t entry = 0, stack = 0, stack_size = 0;
    std::uint32_t saved = 0;    // the registers it had as it went into the kernel; 0: it has not
    std::uint32_t context = 0;  // and those it had when it last lost its core
    std::string name;
};

struct ProgramModule {
    std::string name, path;
    std::uint32_t id = 0, entry = 0;
    struct Segment {
        std::uint32_t from = 0, size = 0;
    };
    std::vector<Segment> segments;
};

// The first gigabyte of the address space is the kernel's, by the table of TTBR0; the rest is the process's.
class Programs {
public:
    // The page of 4 KiB at a physical address; null if it is not memory, or not to be shown.
    using Page = std::function<const std::uint8_t*(std::uint32_t physical)>;
    explicit Programs(Page page) : page_(std::move(page)) {}

    struct Core {
        std::uint32_t kernel_table = 0, process_table = 0;  // TTBR0 and TTBR1
        std::uint32_t context = 0, thread = 0;              // CONTEXTIDR and TPIDRPRW
    };
    // What a core of the non-secure world is doing. The thread it is with, if it is one.
    std::optional<ProgramThread> look(const Core& core);

    // The table of a process; 0 for one that has not been seen on a core yet.
    std::uint32_t table(std::uint32_t process) const;
    std::vector<std::uint32_t> processes() const;
    std::optional<std::uint32_t> process_of(std::uint32_t table) const;  // whose it is
    void forget();

    std::optional<std::uint32_t> physical(std::uint32_t address, std::uint32_t process_table) const;
    Bytes read(std::uint32_t address, std::uint32_t size, std::uint32_t process_table) const;
    std::optional<std::uint32_t> word(std::uint32_t address, std::uint32_t process_table = 0) const;

    std::optional<ProgramThread> thread(std::uint32_t object) const;
    // All of a process, without their names, and those.
    std::vector<ProgramThread> threads(std::uint32_t process) const;
    void name(std::vector<ProgramThread>& all);
    // The program itself first. Looks through the kernel's memory.
    std::vector<ProgramModule> modules(std::uint32_t process) const;

    static constexpr std::uint32_t kFrame = 0x60;  // of what is saved: see frame_register
    // Where in it a register is, r0 to r15 and 16 for the CPSR.
    static constexpr std::uint32_t frame_register(unsigned n) {
        if (n > 12)
            return 0x50 + 4 * (n - 13);
        return n == 12 ? 0x30 : 4 * n;
    }

    // r0 to r15 and the CPSR of a thread that is on no core, as they are when it goes on in the program. One that has
    // not begun is at its entry.
    std::optional<std::array<std::uint32_t, 17>> registers(const ProgramThread& of) const;

private:
    std::string text(std::uint32_t address, std::size_t most) const;
    // For each page of the kernel's that is there, its address and what is in it.
    void each_page(const std::function<void(std::uint32_t, const std::uint8_t*)>& told) const;

    Page page_;
    std::uint32_t kernel_table_ = 0;
    struct Seen {
        std::uint32_t table = 0, thread = 0;
    };
    std::map<std::uint32_t, Seen> seen_;
    std::map<std::uint32_t, std::string> names_;  // of threads, by kernel_id
};

}  // namespace vitaemu
