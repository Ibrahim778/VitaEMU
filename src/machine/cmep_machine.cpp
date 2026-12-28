#include "machine/cmep_machine.h"

#include <stdexcept>

#include "common/numbers.h"

namespace vitaemu {

std::uint32_t number_of(const MachineEvent& event) {
    if (const auto number = read_hex(event.text))
        return *number;
    throw std::logic_error("the event \"" + event.kind + "\" tells no number: " + event.text);
}

namespace {
Random seeded(std::uint64_t seed) {
    Bytes bytes = {'c', 'm', 'e', 'p', ' ', 'r', 'n', 'g'};
    for (int i = 0; i < 8; i++)
        bytes.push_back(static_cast<std::uint8_t>(seed >> (8 * i)));
    return Random::from_seed(bytes);
}
// What memory and devices take a MeP core here: Venezia's cores wait 0.40 us for memory and the VIP's 0.32, measured
// on a dev kit (docs/hardware/venezia.md, vip.md). For the Cmep it is assumed to be the same.
constexpr std::uint64_t kFarNs = 360;
}  // namespace

CmepMachine::CmepMachine(const MachineOptions& options)
    : diagnostics(options.diagnostics ? options.diagnostics : std::make_shared<Diagnostics>()),
      diag(*diagnostics),
      cpu(bus, diag),
      random_(seeded(options.seed)) {
    const EventSink sink = [this](const std::string& kind, const std::string& text) { event(kind, text); };
    diag.begin_anew();

    auto sram_ram = std::make_shared<Ram>(cmepmap::sram_size);
    bus.map_ram(cmepmap::sram, sram_ram, 0, cmepmap::sram_size, "sram");
    bus.map_ram(cmepmap::sram_cached, sram_ram, 0, cmepmap::sram_size, "sram (cached)");
    bus.map_ram(cmepmap::cache_tags, std::make_shared<Ram>(cmepmap::cache_tags_size), 0, cmepmap::cache_tags_size,
                "cache tags");
    secure_ram0_ = std::make_shared<Ram>(cmepmap::secure_ram0_size);
    bus.map_ram(cmepmap::secure_ram0, secure_ram0_, 0, cmepmap::secure_ram0_size, "secure sram 0");
    secure_ram1_ = std::make_shared<Ram>(cmepmap::secure_ram1_size);
    bus.map_ram(cmepmap::secure_ram1, secure_ram1_, 0, cmepmap::secure_ram1_size, "secure sram 1");
    dram_ = options.kept.dram ? options.kept.dram : std::make_shared<Ram>(options.dram_bytes, Ram::Kind::Gated);
    bus.map_ram(cmepmap::dram, dram_, 0, options.dram_bytes, "dram");

    mailbox_ = std::make_shared<Mailbox>();
    boot_status_ = std::make_shared<BootStatus>();
    status_block_ = std::make_shared<StatusBlock>();
    emmc_engine_ = std::make_shared<EmmcEngine>();
    bigmac_ = std::make_shared<Bigmac>(bus, keyring, diag, random_, sink);
    pervasive_ = std::make_shared<Pervasive>(diag, sink, options.pervasive_revision);
    pervasive_->on_cmep_clock = [this](unsigned mhz) { set_clock(std::uint64_t{mhz} * 1'000'000); };
    gpios_[0] = std::make_shared<Gpio>(0, sink);
    gpios_[1] = std::make_shared<Gpio>(1, sink);
    sdif_ = std::make_shared<Sdif>(bus, diag);
    spi_ = std::make_shared<Spi>();
    ddrc_ = std::make_shared<Ddrc>();
    bignum_ = std::make_shared<Bignum>(diag);
    bignum_->on_done = [this] { status_block_->set_bignum_done(1); };
    spi_->on_transfer = [this](ByteSpan sent) -> Bytes {
        if (!syscon_) {
            diag.stop("syscon", "a transfer on SPI 0 with no syscon attached");
            return {};
        }
        return syscon_->exchange(sent);
    };
    // Pin 4 is the syscon's "busy": high while it works, falling when the answer is there.
    spi_->on_ready = [this](bool level) { gpios_[0]->set_input(4, !level); };
    gpios_[0]->on_output = [this](unsigned pin, bool level) {
        if (pin != 3) {
            if (on_board_pin)
                on_board_pin(pin, level);
            return;
        }
        if (on_syscon_request) {
            on_syscon_request(level);
        } else {
            spi_->request(level);
        }
    };

    bus.map_device(cmepmap::mailbox, 0x50, mailbox_);
    mailbox_->on_request_line = [this](bool level) { cpu.set_irq(8, level); };
    mailbox_->on_second_request_line = [this](bool level) { cpu.set_irq(9, level); };
    bus.map_device(cmepmap::boot_status, 0x10, boot_status_);
    bus.map_device(cmepmap::status_block, 0x200, status_block_);
    bus.map_device(cmepmap::keyring, 0x30, keyring.control());
    bus.map_device(cmepmap::bigmac, 0x300, bigmac_);
    bus.map_device(cmepmap::keyring_readout, 0x8000, keyring.readout());
    bus.map_device(cmepmap::emmc_engine, 0x20, emmc_engine_);
    bus.map_device(cmepmap::gpio1, 0x100, gpios_[1]);
    bus.map_device(cmepmap::sdif0, 0x100, sdif_);
    bus.map_device(cmepmap::spi0, 0x100, spi_);
    bus.map_device(cmepmap::ddrc, 0x10000, ddrc_);
    bus.map_device(cmepmap::bignum, 0x1000, bignum_);
    bus.map_device(cmepmap::dmac5_keyring, 0x1000, dma_keyring);
    diag.mask_range(cmepmap::bignum, 0x800);      // operands and results
    diag.mask_range(cmepmap::bignum + 0x808, 4);  // exponent words: a private key, in a signing operation
    diag.mask_range(cmepmap::spi0, 8);            // the FIFOs carry syscon payloads
    diag.mask_range(cmepmap::sdif0 + 0x20, 4);    // the data register carries eMMC sectors
    bus.map_device(cmepmap::gpio0, 0x100, gpios_[0]);
    bus.map_device(cmepmap::pervasive, 0x11000, pervasive_);
    for (unsigned port = 0; port < cmepmap::uart_ports; port++) {
        uarts_[port] = std::make_shared<Uart>(port, sink);
        bus.map_device(cmepmap::uart0 + 0x10000 * port, 0x100, uarts_[port]);
    }

    // Values that must never reach a trace or a stop report.
    diag.mask_range(cmepmap::keyring, 0x20);            // the keyring's data port
    diag.mask_range(cmepmap::keyring_readout, 0x8000);  // slot contents
    diag.mask_range(cmepmap::bigmac + 0x200, 0x100);    // external keys
    diag.mask_range(cmepmap::bigmac + 0x3C, 4);         // random numbers
    diag.mask_range(cmepmap::bigmac + 0xBC, 4);
    diag.mask_range(cmepmap::status_block + 0x100, 0x40);  // key words
    diag.mask_range(cmepmap::dmac5_keyring, 0x400);        // DMA controller 5's key slots
    diag.mask_range(cmepmap::dmac5 + 0x200, 0x100);        // its external keys, on the ARM's bus
    diag.mask_range(cmepmap::dmac5 + 0x3C, 4);             // its random numbers
    diag.mask_range(cmepmap::dmac5 + 0xBC, 4);

    bus.set_observer(&diag);
    cpu.reset();
}

void CmepMachine::attach_emmc(BlockDevice& storage) {
    card_ = std::make_unique<EmmcCard>(storage, diag);
    sdif_->attach(card_.get());
}

void CmepMachine::attach_syscon(SysconInputs inputs) {
    syscon_inputs_ = std::move(inputs);
    build_syscon();
    gpios_[0]->set_input(4, true);  // idle: no answer waits
}

void CmepMachine::build_syscon() {
    voltages_.clear();
    syscon_.reset();
    if (!syscon_inputs_)
        return;
    syscon_ =
        std::make_unique<SysconModel>(*syscon_inputs_, random_, diag,
                                      [this](const std::string& kind, const std::string& text) { event(kind, text); });
    syscon_->on_voltage = [this](unsigned rail, unsigned code) { voltages_.emplace_back(rail, code); };
}

void CmepMachine::power_on() {
    keyring.power_on();
    spi_->reset();
    ddrc_->reset();
    bignum_->reset();
    build_syscon();
    sdif_->reset();
    if (card_)
        card_->power_on();
    mailbox_->reset();
    boot_status_->set(0);
    status_block_->reset();
    emmc_engine_->reset();
    bigmac_->reset();
    dma_keyring->reset();
    pervasive_->reset();
    for (auto& g : gpios_)
        g->reset();
    gpios_[0]->set_input(4, true);  // the syscon's line idles high
    for (auto& u : uarts_)
        u->reset();
    events_.clear();
    cpu.reset();
    for (std::uint32_t& r : cpu.gpr)
        r = 0;
    set_clock(56'000'000);
}

void CmepMachine::cmep_reset() {
    keyring.cmep_reset();
    bigmac_->reset();
    bignum_->reset();
    status_block_->reset();
    boot_status_->set(0);
    mailbox_->cmep_reset();
    cpu.reset();
    for (std::uint32_t& r : cpu.gpr)
        r = 0;
    set_clock(56'000'000);
    // The ARM's word is still there, and the interrupt lines belong to the devices that
    // drive them: a request posted before the reset still asks after it.
    event("cmep reset", "the ARM side reset the Cmep");
}

void CmepMachine::event(const std::string& kind, const std::string& text) {
    MachineEvent e;
    e.kind = kind;
    e.text = text;
    e.instruction = cpu.instructions();
    if (annotate)
        annotate(e);
    events_.push_back(std::move(e));
    // In a machine with several processors (one that annotates) the trace says whose it is.
    diag.event(kind == "uart" ? Channel::Uart : Channel::Event,
               (annotate ? events_.back().source + ": " : std::string()) + kind + ": " + text);
    if (on_event)
        on_event(events_.back());
}

void CmepMachine::set_clock(std::uint64_t hz) {
    cpu.set_clock_hz(hz);
    if (clock_)
        clock_->far_clocks = static_cast<unsigned>(hz * kFarNs / 1'000'000'000);
}

void CmepMachine::take_time() {
    clock_ = std::make_unique<MepClock>(MepClock::Kind{.reach = [](std::uint32_t addr) {
        const auto in = [addr](Addr at) { return addr >= at && addr - at < cmepmap::sram_size; };
        return in(cmepmap::sram) || in(cmepmap::sram_cached) ? 0 : MepClock::kFar;
    }});
    cpu.clock = clock_.get();
    set_clock(cpu.clock_hz());
}

CmepMachine::End CmepMachine::run(std::uint64_t max_instructions) {
    if (diag.stopped())
        return End::Stopped;
    const RunResult result = cpu.run(max_instructions);
    if (diag.stopped() || result.reason == StopReason::Fault)
        return End::Stopped;
    // Asleep with nothing asking: either something can still wake it, or this is the end.
    if (result.reason == StopReason::Sleep)
        return cpu.can_wake() ? End::Waiting : End::Idle;
    return End::Budget;
}

}  // namespace vitaemu
