// The PSP's own start on the bench: its boot ROM, its boot loader and its kernel, from the
// user's firmware files, on the hardware of this directory. What the ARM does for them is
// played here as far as they need it before a title: the banks, the memory, the handshake,
// and a note of every call. No service of the ARM's is behind the calls; `on_call` may give
// an answer, and a call without one stays open, as with an ARM that is busy.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "firmware/keys.h"
#include "hw/display/picture.h"
#include "hw/psp/kermit.h"

namespace vitaemu {

class PspBoot {
public:
    // Of compat_sm: the boot ROM (4 KiB), what lies at the SRAM's end when the core starts,
    // and what the boot loader has to leave there. Of pcbc and pcff: what the console's
    // loader puts into memory of each.
    struct Files {
        Bytes boot_rom, challenge, answer;
        Bytes boot_loader, flash;
    };
    enum class Step { Started, Answered, Through };  // of the handshake

    struct Call {
        unsigned pipe = 0;
        std::uint32_t mode = 0, command = 0;
        std::uint32_t request = 0;  // physical address, as the PSP has it
        Picoseconds when = 0;
    };

    PspBoot(const Files& files, KeyStore keys, Bytes console_seed);
    ~PspBoot() = default;
    PspBoot(const PspBoot&) = delete;
    PspBoot& operator=(const PspBoot&) = delete;
    PspBoot(PspBoot&&) = delete;
    PspBoot& operator=(PspBoot&&) = delete;

    // The 64 bits a call returns; none leaves it open.
    std::function<std::optional<std::uint64_t>(const Call&)> on_call;

    void run(Picoseconds time) { kermit_->run(time); }
    Picoseconds now() const { return scheduler_.now(); }
    Step step() const { return step_; }
    const std::vector<Call>& calls() const { return calls_; }
    Kermit& kermit() { return *kermit_; }
    const Diagnostics& diag() const { return diag_; }
    const Picture& picture() const { return picture_; }

    std::uint32_t word(std::uint32_t physical);  // of the PSP's memory
    void set_word(std::uint32_t physical, std::uint32_t value);

private:
    void look();  // the ARM's look at the handshake's word, every 100 us
    void line(unsigned n);
    void raise(unsigned n);
    void take_picture();

    Scheduler scheduler_;
    Diagnostics diag_;
    std::shared_ptr<Ram> edram_, main_, buffer_;
    std::unique_ptr<Kermit> kermit_;
    Bytes answer_;
    Step step_ = Step::Started;
    std::vector<Call> calls_;
    Picture picture_;
};

}  // namespace vitaemu
