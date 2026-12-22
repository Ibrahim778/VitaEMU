#include "machine/arm_standin.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace vitaemu {

namespace {
std::string hex(std::uint32_t v, int digits = 8) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%0*X", digits, static_cast<unsigned>(v));
    return text;
}
}  // namespace

ArmStandIn::ArmStandIn(CmepMachine& machine, const MachineKeys& keys, ArmScript script)
    : m_(machine), keys_(keys), script_(script) {}

void ArmStandIn::step(const std::string& line) {
    if (on_step)
        on_step(line);
}

void ArmStandIn::fail(const std::string& why) {
    if (r_.failure.empty())
        r_.failure = why;
}

void ArmStandIn::took_code(std::uint32_t code) {
    switch (phase_) {
    case Phase::Loading:
        if (code == 1) {
            r_.loaded = true;
            phase_ = Phase::Starting;
            step("first_loader loaded the kernel image (word 1): cleared");
        } else {
            fail("first_loader reported " + hex(code, 4) + " instead of loading the kernel image");
        }
        return;
    case Phase::Starting:
        if (code != 0x101) {
            fail("secure_kernel reported " + hex(code, 4) + " while starting");
            return;
        }
        r_.kernel_up = true;
        // The kernel has taken the image address out of the ARM's word by now; the
        // shared buffer's address goes there next.
        if (m_.mailbox().from_arm() != 0) {
            fail("secure_kernel sent 0x0101 without taking the ARM's word (" + hex(m_.mailbox().from_arm()) + ")");
            return;
        }
        m_.mailbox().arm_post(script_.shared_buffer | 1);
        phase_ = Phase::WaitReady;
        step("secure_kernel is running (0x0101): acknowledged, shared buffer " + hex(script_.shared_buffer) + " posted");
        return;
    case Phase::WaitReady:
        if (code != 0x102) {
            fail("secure_kernel reported " + hex(code, 4) + " instead of ready (0x0102)");
            return;
        }
        r_.ready = true;
        phase_ = Phase::Ready;
        step("secure_kernel is ready for requests (0x0102): acknowledged");
        return;
    case Phase::Ready:
        if (!r_.request_sent || r_.request_answered) {
            fail("secure_kernel sent " + hex(code, 4) + " with no request outstanding");
            return;
        }
        r_.request_answered = true;
        r_.reply = code;
        step("request " + hex(kRequestSetLogBuffer) + " answered " + hex(code, 4));
        return;
    }
}

void ArmStandIn::took_flags(std::uint32_t flags) {
    if (flags & 0x00020000) {
        fail("secure_kernel panicked (mailbox word " + hex(flags) + ")");
        return;
    }
    if (flags & ~0x00040000u) {
        fail("secure_kernel raised " + hex(flags) + ", which this script does not expect");
        return;
    }
    // 0x00040000: a line is in the log buffer, if the kernel has been given one.
    std::string line;
    if (r_.request_answered && r_.reply == 1) {
        for (std::uint32_t i = 0; i < std::min<std::uint32_t>(script_.log_size, 128); i++) {
            std::uint32_t c = 0;
            if (!m_.bus.read(script_.log_buffer + i, 1, c) || c == 0)
                break;
            if (c >= 0x20 && c < 0x7F)
                line.push_back(static_cast<char>(c));
        }
    }
    r_.log.push_back(line);
    step("secure_kernel log line (" + std::to_string(line.size()) + " characters): acknowledged");
}

void ArmStandIn::look() {
    const std::uint32_t word = m_.mailbox().to_arm();
    if (word & 0xFFFF) {
        r_.messages.push_back(word & 0xFFFF);
        m_.mailbox().arm_clear(0x0000FFFF);
        took_code(word & 0xFFFF);
    }
    if (word & 0xFFFF0000) {
        r_.messages.push_back(word & 0xFFFF0000);
        m_.mailbox().arm_clear(0xFFFF0000);
        took_flags(word & 0xFFFF0000);
    }
}

ArmStandIn::Result ArmStandIn::run(std::uint64_t max_instructions) {
    r_ = Result{};
    phase_ = Phase::Loading;
    if (script_.slice == 0) {
        fail("the ARM script's slice is 0 instructions: the Cmep would never run");
        return r_;
    }
    // The ARM runs only once second_loader has released it.
    if (!m_.mailbox().wrote_release() || m_.mailbox().wrote_hold()) {
        fail("second_loader has not released the ARM");
        return r_;
    }
    // second_loader tells the ARM where the kernel image is through the KBL parameters.
    std::uint32_t image = 0, size = 0;
    if (!m_.bus.read(script_.kbl_params + 0x80, 4, image) || !m_.bus.read(script_.kbl_params + 0x84, 4, size) ||
        image == 0 || size == 0) {
        fail("second_loader left no secure_kernel image in the KBL parameters");
        return r_;
    }
    step("the KBL parameters give the secure_kernel image at " + hex(image) + ", " + std::to_string(size) + " bytes");
    m_.cmep_reset();
    m_.mailbox().arm_post(image | 1);
    step("the Cmep is reset and the image address posted");
    try {
        machine_stage0_reload(m_, keys_);
    } catch (const std::runtime_error& e) {
        // A refusal (FormatError, Stage0Error). Anything else is a fault in this
        // program, not in the image, and is not reported as one.
        fail(std::string("first_loader would not load the kernel image: ") + e.what());
        return r_;
    }

    const std::uint64_t start = m_.cpu.instructions();
    for (;;) {
        look();
        if (!r_.failure.empty())
            break;
        const std::uint64_t used = m_.cpu.instructions() - start;
        if (used >= max_instructions) {
            r_.end = CmepMachine::End::Budget;
            r_.out_of_instructions = true;
            fail("still running after " + std::to_string(used) + " instructions (pc " + hex(m_.cpu.pc()) + ")");
            break;
        }
        r_.end = m_.run(std::min<std::uint64_t>(script_.slice, max_instructions - used));
        if (r_.end == CmepMachine::End::Stopped) {
            const StopReport& report = m_.diag.report();
            fail("the Cmep stopped: " + report.kind + ": " + report.detail);
            break;
        }
        if (r_.end == CmepMachine::End::Budget)
            continue;
        // Asleep. Anything it said before it slept is taken first.
        if (m_.mailbox().to_arm() != 0)
            continue;
        if (r_.end == CmepMachine::End::Idle) {
            fail("the Cmep went to sleep where nothing can wake it");
            break;
        }
        if (r_.request_answered)
            break;  // the script's end: the kernel sleeps, waiting for more
        if (!r_.ready) {
            fail("secure_kernel went to sleep before it reported ready");
            break;
        }
        if (r_.request_sent) {
            fail("secure_kernel went back to sleep without answering the request");
            break;
        }
        // The mailbox has one word for the ARM: posting over what the kernel has not
        // taken would lose it.
        if (m_.mailbox().from_arm() != 0) {
            fail("the ARM's word still holds " + hex(m_.mailbox().from_arm()) +
                 " though secure_kernel sleeps: a request would replace it");
            break;
        }
        // One request: set the debug log buffer. Its arguments, address and size, go in
        // the shared buffer; the word in the mailbox raises the Cmep's interrupt 8.
        if (!m_.bus.write(script_.shared_buffer, 4, static_cast<std::uint32_t>(script_.log_buffer)) ||
            !m_.bus.write(script_.shared_buffer + 4, 4, script_.log_size)) {
            fail("the shared buffer at " + hex(script_.shared_buffer) + " is not memory");
            break;
        }
        m_.mailbox().arm_post(kRequestSetLogBuffer);
        r_.request_sent = true;
        step("secure_kernel sleeps; request " + hex(kRequestSetLogBuffer) + " (set the log buffer) posted");
    }
    return r_;
}

}  // namespace vitaemu
