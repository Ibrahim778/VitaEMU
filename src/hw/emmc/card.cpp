#include "hw/emmc/card.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>

namespace vitaemu {

namespace {

// Writes `count` bits of `value` at bit `offset` of a 128-bit register kept as
// byte k = bits 8k+7..8k.
void put_bits(std::array<std::uint8_t, 16>& reg, unsigned offset, unsigned count, std::uint32_t value) {
    for (unsigned i = 0; i < count; i++) {
        const unsigned bit = offset + i;
        const auto mask = static_cast<std::uint8_t>(1u << (bit % 8));
        if ((value >> i) & 1) {
            reg[bit / 8] |= mask;
        } else {
            reg[bit / 8] &= static_cast<std::uint8_t>(~mask);
        }
    }
}

std::string hex32(std::uint32_t v) {
    char buf[12];
    std::snprintf(buf, sizeof buf, "%08x", v);
    return buf;
}

}  // namespace

EmmcCard::EmmcCard(BlockDevice& device, Diagnostics& diag) : device_(device), diag_(diag) {
    // CID: a made-up card. Manufacturer 0x15, embedded, product name "VEMMC0".
    put_bits(cid_, 120, 8, 0x15);
    put_bits(cid_, 112, 2, 1);
    put_bits(cid_, 104, 8, 0x01);
    const char name[] = "VEMMC0";
    for (unsigned i = 0; i < 6; i++)
        put_bits(cid_, 96 - 8 * i, 8, static_cast<std::uint8_t>(name[i]));
    put_bits(cid_, 48, 8, 0x10);         // product revision 1.0
    put_bits(cid_, 16, 32, 0x00C0FFEE);  // serial number
    put_bits(cid_, 8, 8, 0x1F);          // manufacturing date

    // CSD of a high-capacity MMC 4.x card; the capacity itself is in EXT_CSD.
    put_bits(csd_, 126, 2, 3);    // CSD_STRUCTURE: see EXT_CSD
    put_bits(csd_, 122, 4, 4);    // SPEC_VERS 4
    put_bits(csd_, 115, 4, 0x4);  // TAAC 2.0 * 10 ms (a table entry either way)
    put_bits(csd_, 112, 3, 0x7);
    put_bits(csd_, 104, 8, 1);   // NSAC
    put_bits(csd_, 99, 4, 0x6);  // TRAN_SPEED 2.6 * 10 MHz
    put_bits(csd_, 96, 3, 0x2);
    put_bits(csd_, 84, 12, 0x0F5);  // CCC
    put_bits(csd_, 80, 4, 9);       // READ_BL_LEN: 512
    put_bits(csd_, 62, 12, 0xFFF);  // C_SIZE: more than 2 GiB
    put_bits(csd_, 47, 3, 7);       // C_SIZE_MULT
    put_bits(csd_, 26, 3, 2);       // R2W_FACTOR
    put_bits(csd_, 22, 4, 9);       // WRITE_BL_LEN

    const std::uint64_t sectors = device_.sector_count();
    for (unsigned i = 0; i < 4; i++)
        ext_csd_[212 + i] = static_cast<std::uint8_t>(sectors >> (8 * i));  // SEC_COUNT
    ext_csd_[192] = 5;                                                      // EXT_CSD_REV: 4.41
    ext_csd_[194] = 2;                                                      // CSD_STRUCTURE
    ext_csd_[196] = 3;                                                      // CARD_TYPE: 26 and 52 MHz
    ext_csd_[224] = 1;                                                      // HC_ERASE_GRP_SIZE: 512 KiB
    ext_csd_[221] = 8;                                                      // HC_WP_GRP_SIZE: 8 of those, 4 MiB
}

void EmmcCard::power_on() {
    state_ = State::Idle;
    rca_ = 0;
    block_count_ = write_count_ = 0;
    ext_csd_[175] = ext_csd_[183] = ext_csd_[185] = 0;
}

std::uint32_t EmmcCard::status() const {
    // Ready for data, and the state the command found the card in.
    return 0x100 | static_cast<std::uint32_t>(state_) << 9;
}

bool EmmcCard::stop(unsigned index, const std::string& why) {
    diag_.stop("emmc card", "CMD" + std::to_string(index) + ": " + why);
    return false;
}

void EmmcCard::take(ByteSpan data) {
    if (!write_count_ || data.size() != std::size_t{write_count_} * kSectorSize) {
        diag_.stop("emmc card", "data the card did not ask for");
        return;
    }
    device_.write(write_at_, write_count_, data);
    write_count_ = 0;
    diag_.payload(Channel::Emmc, "emmc data to the card", data.size());
}

bool EmmcCard::command(unsigned index, std::uint32_t argument, Reply& reply) {
    reply = Reply{};
    diag_.event(Channel::Emmc, "emmc CMD" + std::to_string(index) + " " + hex32(argument));
    const auto rca = static_cast<std::uint16_t>(argument >> 16);
    const auto r1 = [&](Kind kind = Kind::R1) {
        reply.kind = kind;
        reply.word = status();
        return true;
    };
    const auto read = [&](std::uint32_t lba, std::uint32_t count) {
        if (std::uint64_t{lba} + count > device_.sector_count()) {
            return stop(index, "a read of " + std::to_string(count) + " sectors at sector " + std::to_string(lba) +
                                   " runs past the end of the device");
        }
        Bytes data(std::size_t{count} * kSectorSize);
        device_.read(lba, count, data);
        r1();
        reply.data = std::move(data);
        reply.access = kAccess;
        reply.reading = reply.data.size() * kByte;
        diag_.payload(Channel::Emmc, "emmc data", reply.data.size());
        return true;
    };
    const auto write = [&](std::uint32_t lba, std::uint32_t count) {
        if (std::uint64_t{lba} + count > device_.sector_count()) {
            return stop(index, "a write of " + std::to_string(count) + " sectors at sector " + std::to_string(lba) +
                                   " runs past the end of the device");
        }
        r1();
        write_at_ = lba;
        write_count_ = count;
        reply.wants = std::size_t{count} * kSectorSize;
        if (slow_)
            reply.writing = reply.wants * kWrittenByte;
        return true;
    };

    switch (index) {
    case 0:  // GO_IDLE_STATE
        power_on();
        return true;
    case 1:  // SEND_OP_COND
        if (state_ != State::Idle && state_ != State::Ready)
            return stop(index, "sent to a card that has left the idle state");
        reply.kind = Kind::R3;
        reply.word = kOcr;
        state_ = State::Ready;
        return true;
    case 2:  // ALL_SEND_CID
        if (state_ != State::Ready)
            return stop(index, "sent before the card is ready");
        reply.kind = Kind::R2;
        reply.wide = cid_;
        state_ = State::Identification;
        return true;
    case 3:  // SET_RELATIVE_ADDR
        if (state_ != State::Identification)
            return stop(index, "sent outside identification");
        r1();
        rca_ = rca;
        state_ = State::Standby;
        return true;
    case 7:  // SELECT/DESELECT_CARD
        if (state_ != State::Standby && state_ != State::Transfer)
            return stop(index, "sent before the card has an address");
        r1();
        state_ = rca == rca_ ? State::Transfer : State::Standby;
        return true;
    case 9:  // SEND_CSD
        if (state_ != State::Standby || rca != rca_)
            return stop(index, "sent to a card that is not in standby under that address");
        reply.kind = Kind::R2;
        reply.wide = csd_;
        return true;
    case 13:  // SEND_STATUS
        if ((state_ != State::Standby && state_ != State::Transfer) || rca != rca_)
            return stop(index, "sent to a card that has no such address");
        return r1();
    default: break;
    }

    // The questions that find an SD card (CMD8, CMD55) or an SDIO card (CMD5), before the
    // card has been told to start. This one is neither, and does not answer.
    if (state_ == State::Idle && (index == 5 || index == 8 || index == 55))
        return false;

    // Everything else needs the card selected.
    static constexpr unsigned kKnown[] = {6, 8, 12, 16, 17, 18, 23, 24, 25, 30};
    if (std::ranges::find(kKnown, index) == std::end(kKnown))
        return stop(index, "this command is not modelled (argument " + hex32(argument) + ")");
    if (state_ != State::Transfer)
        return stop(index, "sent to a card that is not selected");

    switch (index) {
    case 6: {  // SWITCH: write one EXT_CSD byte
        const unsigned access = (argument >> 24) & 3;
        const unsigned field = (argument >> 16) & 0xFF;
        const unsigned value = (argument >> 8) & 0xFF;
        if (access != 3 || (field != 175 && field != 183 && field != 185)) {
            return stop(index,
                        "a switch other than a write of the erase group size, the bus width or the timing (argument " +
                            hex32(argument) + ")");
        }
        r1(Kind::R1b);
        ext_csd_[field] = static_cast<std::uint8_t>(value);
        return true;
    }
    case 8:  // SEND_EXT_CSD
        r1();
        reply.data.assign(ext_csd_.begin(), ext_csd_.end());
        diag_.payload(Channel::Emmc, "emmc data", reply.data.size());
        return true;
    case 12:  // STOP_TRANSMISSION
        block_count_ = 0;
        return r1(Kind::R1b);
    case 16:  // SET_BLOCKLEN
        if (argument != kSectorSize)
            return stop(index, "a block length of " + std::to_string(argument) + " bytes");
        return r1();
    case 17:  // READ_SINGLE_BLOCK
        return read(argument, 1);
    case 18: {  // READ_MULTIPLE_BLOCK, after CMD23
        if (block_count_ == 0)
            return stop(index, "a read with no block count set first is not modelled");
        const std::uint32_t count = block_count_;
        block_count_ = 0;
        return read(argument, count);
    }
    case 24:  // WRITE_BLOCK
        return write(argument, 1);
    case 25: {  // WRITE_MULTIPLE_BLOCK, after CMD23
        if (block_count_ == 0)
            return stop(index, "a write with no block count set first is not modelled");
        const std::uint32_t count = block_count_;
        block_count_ = 0;
        return write(argument, count);
    }
    case 30:  // SEND_WRITE_PROT: a bit for each of 32 groups. None is protected.
        r1();
        reply.data.assign(4, 0);
        return true;
    case 23:  // SET_BLOCK_COUNT
        if ((argument & 0xFFFF) == 0 || (argument >> 16) != 0)
            return stop(index, "a block count of " + hex32(argument));
        r1();
        block_count_ = argument;
        return true;
    default: break;
    }
    return stop(index, "this command is not modelled");
}

}  // namespace vitaemu
