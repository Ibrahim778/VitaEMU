// I2C1, the master on the compass's bus: one event for each start, byte and stop.
#pragma once

#include <cstdint>

#include "hw/motion/stm32_block.h"
#include "hw/motion/stm32_dma.h"

namespace vitaemu {

class Stm32I2cSlave {
public:
    virtual ~Stm32I2cSlave() = default;
    virtual bool start(std::uint8_t address_and_direction) = 0;  // true: acknowledged
    virtual bool write(std::uint8_t byte) = 0;
    virtual std::uint8_t read() = 0;
    virtual void stop() = 0;
};

class Stm32I2c : public Stm32Block {  // 0x40005400
public:
    Stm32I2c(Stm32Wires& wires, Stm32Dma& dma, Stm32I2cSlave& slave)
        : Stm32Block(wires, "I2C1", true), dma_(dma), slave_(slave), event_(wires, [this] { step(); }) {}

    void pump();  // serves what asks for DMA
    void reset() override;

private:
    enum class Phase { Idle, Address, AddressNext, Addressed, Sending, Receiving, Over };
    enum class Step { None, Start, Address, Sent, Received, Stop };

    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void control(std::uint32_t value);
    void data(std::uint8_t value);
    std::uint32_t take();
    void addressed();  // ADDR was cleared
    void arm(Step step, unsigned bits);
    void step();
    void kick();  // a start or a stop that has been asked for, if the bus is free
    void receive();
    void release();
    void line();

    Stm32Dma& dma_;
    Stm32I2cSlave& slave_;
    Stm32Event event_;
    Phase phase_ = Phase::Idle;
    Step step_ = Step::None;
    std::uint32_t cr1_ = 0, cr2_ = 0, oar1_ = 0, oar2_ = 0, ccr_ = 0, trise_ = 2, sr1_ = 0, sr2_ = 0;
    std::uint32_t seen_ = 0;  // what SR1 last read as
    std::uint8_t dr_ = 0, shift_ = 0;
    bool full_ = false;   // DR waits to be shifted out
    bool more_ = false;   // the last byte received was acknowledged
    bool held_ = false;   // a byte waits in the shift register for DR
    bool reads_ = false;  // the direction addressed
};

}  // namespace vitaemu
