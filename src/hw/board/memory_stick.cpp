#include "hw/board/memory_stick.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

namespace vitaemu {
namespace {

constexpr unsigned kType = 0x04, kParameters = 0x10, kCount = 0x11, kAddress = 0x13;
constexpr std::uint8_t kTypePro = 1;    // the class beside it, 0: a Memory Stick PRO
constexpr std::uint8_t kSerial = 0x80;  // of the first parameter; 0: four bits
constexpr std::size_t kInfoAt = 0x1A0, kInfoSize = 96, kIdAt = 64;
constexpr std::uint64_t kMostSectors = 1ull << 26;  // 32 GB
constexpr std::uint32_t kMostBlocks = 0xF800;
constexpr std::uint32_t kCardBlock = 32;  // sectors

std::string hex2(unsigned v) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "%02x", v);
    return buf;
}

std::uint32_t big32(const std::uint8_t* p) { return std::uint32_t{p[0]} << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

void put16(Bytes& out, std::size_t at, unsigned v) {
    out[at] = static_cast<std::uint8_t>(v >> 8);
    out[at + 1] = static_cast<std::uint8_t>(v);
}

// What a stick says of itself: a list with one entry, the system information. All that would
// name a maker is 0.
Bytes attributes_for(std::uint64_t sectors) {
    if (sectors > kMostSectors)
        throw FormatError("a Memory Stick PRO holds at most 32 GB");
    std::uint32_t block = 32;  // sectors, 16 KB
    while (sectors / block > kMostBlocks)
        block *= 2;
    if (!sectors || sectors % block) {
        throw FormatError("the memory stick's file must be a whole number of " + std::to_string(block / 2) +
                          " KB blocks");
    }
    const auto blocks = static_cast<std::uint32_t>(sectors / block);
    Bytes a(kSectorSize);
    put16(a, 0, 0xA5C3);
    put16(a, 2, 0x0100);
    a[4] = 1;
    put16(a, 0x12, kInfoAt);  // the lower halves of where and how long, and what
    put16(a, 0x16, kInfoSize);
    a[0x18] = 0x10;
    a[kInfoAt] = 2;  // a PRO
    put16(a, kInfoAt + 2, block);
    put16(a, kInfoAt + 4, blocks + blocks / 64 + 1);  // with the spare ones
    put16(a, kInfoAt + 6, blocks);
    put16(a, kInfoAt + 8, kSectorSize);
    put16(a, kInfoAt + 44, kSectorSize);
    return a;
}

// The extended kind, whose sizes have 32 bits.
Bytes extended_attributes_for(std::uint64_t sectors) {
    const auto put32 = [](Bytes& out, std::size_t at, std::uint32_t v) {
        put16(out, at, v >> 16);
        put16(out, at + 2, v & 0xFFFF);
    };
    Bytes a(kSectorSize);
    put16(a, 0, 0xA5C3);
    put16(a, 2, 0x0100);
    a[4] = 1;
    put32(a, 0x10, kInfoAt);
    put32(a, 0x14, kInfoSize);
    a[0x18] = 0x13;
    a[kInfoAt] = 3;  // the extended kind
    put32(a, kInfoAt + 6, static_cast<std::uint32_t>(sectors / kCardBlock));
    put32(a, kInfoAt + 32, kCardBlock);
    put16(a, kInfoAt + 44, kSectorSize);
    return a;
}

// An SD card in this slot. The driver counts its sectors in 32 bits. The name stands where a card has
// its media id, which the firmware takes from here when there is no proof.
Bytes sd_attributes_for(std::uint64_t sectors) {
    if (!sectors || sectors % kCardBlock || sectors >> 32) {
        throw FormatError("the SD card's file must be a whole number of " + std::to_string(kCardBlock / 2) +
                          " KB blocks, and less than 2 TB");
    }
    Bytes a = extended_attributes_for(sectors);
    constexpr std::string_view kName = "VitaEMU SD card";
    std::ranges::copy(kName, a.begin() + kInfoAt + kIdAt);
    return a;
}

// The same of a Vita memory card. It is the extended kind, whose sizes have 32 bits. The driver asks
// only that kind for its certificate: a card that called itself ordinary would get by without one.
// Which of the two entries a real card has, 0x13 or 0x14, is not known; the driver takes both.
Bytes card_attributes_for(std::uint64_t sectors, unsigned exponent) {
    // The driver's own rule: no more than the card's identity says, and at least half of it.
    const std::uint64_t most = exponent >= 10 && exponent <= 40 ? (1ull << exponent) / kSectorSize : 0;
    if (!most) {
        throw FormatError("a memory card cannot hold 2^" + std::to_string(exponent) +
                          " bytes, as this one's identity says");
    }
    if (sectors > most || sectors < most / 2 || sectors % kCardBlock) {
        throw FormatError("this memory card's identity says 2^" + std::to_string(exponent) +
                          " bytes: its file must have " + std::to_string(most / 2) + " to " + std::to_string(most) +
                          " sectors of 512 bytes, in blocks of " + std::to_string(kCardBlock));
    }
    return extended_attributes_for(sectors);
}

}  // namespace

MemoryStick::MemoryStick(std::shared_ptr<BlockDevice> storage, Diagnostics& diag, Bytes attributes)
    : storage_(std::move(storage)), diag_(diag), attributes_(std::move(attributes)) {}

MemoryStick::MemoryStick(const std::shared_ptr<BlockDevice>& storage, Diagnostics& diag, SdCard /*unused*/)
    : MemoryStick(storage, diag, sd_attributes_for(storage->sector_count())) {}

MemoryStick::MemoryStick(std::shared_ptr<BlockDevice> storage, Diagnostics& diag, std::optional<CardAuth> card)
    : storage_(std::move(storage)),
      diag_(diag),
      attributes_(card ? card_attributes_for(storage_->sector_count(), card->identity().capacity_exponent)
                       : attributes_for(storage_->sector_count())),
      auth_(card) {
    if (auth_)
        rng_ = Random::from_seed(auth_->identity().media_id);
}

void MemoryStick::set_power(bool on) {
    if (std::exchange(power_, on) == on)
        return;
    registers_.fill(0);
    registers_[kType] = kTypePro;
    registers_[kParameters] = kSerial;
    window_.fill(0);
    width_ = 1;
    interrupt_ = 0;
    left_ = 0;
    writing_ = false;
    auth_command_ = 0;
    challenged_ = false;
    begun_.reset();
    starts_ = on;
    if (diag_.wants(Channel::Emmc))
        diag_.event(Channel::Emmc, on ? "memory stick: power on" : "memory stick: power off");
    if (on)
        later(kDone, kStart);
}

void MemoryStick::later(std::uint8_t interrupt, Picoseconds time) {
    interrupt_ = 0;
    next_ = interrupt;
    begun_ = time;
}

std::optional<Picoseconds> MemoryStick::begun() { return std::exchange(begun_, std::nullopt); }

bool MemoryStick::finish() {
    interrupt_ = next_;
    return !std::exchange(starts_, false);
}

void MemoryStick::not_modelled(const std::string& what) { diag_.stop("memory stick", what + " is not modelled"); }

bool MemoryStick::take(unsigned packet, ByteSpan data) {
    if (!power_)
        return false;
    switch (packet) {
    case tpc::set_registers:
        if (data.size() != window_.size())
            break;
        std::ranges::copy(data, window_.begin());
        return true;
    case tpc::write_register: {
        const unsigned first = window_[2];
        if (data.size() != window_[3])
            break;
        if (first < kParameters || first + data.size() > registers_.size()) {
            not_modelled("a write to register " + hex2(first));
            return false;
        }
        std::ranges::copy(data, registers_.begin() + first);
        if (first == kParameters) {
            if (data[0] & ~kSerial)
                not_modelled("the bus of register 10's value " + hex2(data[0]));
            width_ = data[0] & kSerial ? 1 : 4;
        }
        return true;
    }
    case tpc::command: {
        if (data.size() != 1)
            break;
        const std::uint8_t* r = registers_.data();
        run(data[0], r[kCount] << 8 | r[kCount + 1], big32(r + kAddress));
        return true;
    }
    case tpc::write_short_data:
        if (data.size() != 32 || (auth_command_ != 0x48 && auth_command_ != 0x4A))
            break;
        if (auth_command_ == 0x48) {
            auth_->begin(data);
            challenged_ = true;
        } else {
            auth_->accept_proof(data);
        }
        auth_command_ = 0;
        later(kDone, kThink);
        return true;
    case tpc::write_long_data:
        if (data.size() != kSectorSize)
            break;
        if (!writing_ || !(interrupt_ & kData))
            return false;  // it did not ask for any
        storage_->write(at_, 1, data);
        at_++;
        left_--;
        later(left_ ? kData : kDone, kGap);
        return true;
    case tpc::long_command:
        if (data.size() != 7)
            break;
        run(data[0], data[1] << 8 | data[2], big32(data.data() + 3));
        return true;
    default: break;
    }
    not_modelled("a packet " + hex2(packet) + " of " + std::to_string(data.size()) + " bytes to it");
    return false;
}

void MemoryStick::run(unsigned command, std::uint32_t count, std::uint32_t address) {
    if (diag_.wants(Channel::Emmc))
        diag_.event(Channel::Emmc, "memory stick: command " + hex2(command));
    left_ = 0;
    writing_ = false;
    auth_command_ = 0;
    switch (command) {
    case 0x20:    // READ_DATA
    case 0x21:    // WRITE_DATA
    case 0x24: {  // READ_ATRB
        attribute_ = command == 0x24;
        const std::uint64_t size = attribute_ ? attributes_.size() / kSectorSize : storage_->sector_count();
        if (!count || std::uint64_t{address} + count > size) {
            later(kDone | kError, kAccess);
            return;
        }
        at_ = address;
        left_ = count;
        writing_ = command == 0x21;
        later(kData, kAccess);
        return;
    }
    case 0x25: {
        later(kDone, kThink);
        return;  // STOP
    }
    // SET_POWER_CLASS, an extended command a mounted Vita card is sent: it takes the
    // performance mode the console picked from what the card advertised, and reports done.
    // It reads and writes nothing; the value is not checked here (docs/STANDINS.md).
    case 0x16: {
        later(kDone, kThink);
        return;
    }
    // SLEEP: a mounted card is told to sleep when the console suspends. It reports done. The
    // model keeps answering afterward: it tracks no sleeping card (docs/STANDINS.md).
    case 0x11: {
        later(kDone, kThink);
        return;
    }
    // FORMAT, an extended command a mounted card is sent (the console writes register 23 first). It
    // reports done, as for a STOP. The model neither erases nor re-lays the card: the console reads
    // the existing MBR and writes the fresh filesystem itself with ordinary sector writes. Quick and
    // full, and any progress, are not told apart (docs/STANDINS.md).
    case 0x10: {
        later(kDone, kThink);
        return;
    }
    // What a Vita memory card proves itself with. These are not among a Memory Stick's commands.
    // The last is for its certificate, which a card may lack here.
    case 0x48:
    case 0x49:
    case 0x4A:
    case 0x4B:
        if (!auth_ || (command == 0x4B && !auth_->certificate())) {
            later(kRefused, kThink);
            return;
        }
        auth_command_ = command;
        later(kData, kThink);
        return;
    default: not_modelled("its command " + hex2(command));
    }
}

bool MemoryStick::give(unsigned packet, std::span<std::uint8_t> out) {
    if (!power_)
        return false;
    switch (packet) {
    case tpc::get_interrupt:
        if (out.size() != 1)
            break;
        out[0] = interrupt_;
        return true;
    case tpc::read_register: {
        const unsigned first = window_[0];
        if (out.size() != window_[1])
            break;
        if (first + out.size() > registers_.size()) {
            not_modelled("a read of register " + hex2(first));
            return false;
        }
        registers_[1] = interrupt_;
        std::copy_n(registers_.begin() + first, out.size(), out.begin());
        return true;
    }
    case tpc::read_short_data: {
        if (auth_command_ != 0x49 || out.size() != 64)
            break;
        if (!challenged_) {
            not_modelled("a memory card's answer without a challenge");
            return false;
        }
        if (!(interrupt_ & kData))
            return false;
        const auto answer = auth_->answer(rng_->bytes(8));
        std::ranges::copy(answer, out.begin());
        auth_command_ = 0;
        later(kDone, kThink);
        return true;
    }
    case tpc::read_long_data: {
        if (out.size() != kSectorSize)
            break;
        if (!(interrupt_ & kData))
            return false;  // it has nothing to give
        if (auth_command_ == 0x4B) {
            const auto& cert = *auth_->certificate();
            std::ranges::copy(cert, out.begin());
            auth_command_ = 0;
            later(kDone, kGap);
            return true;
        }
        if (writing_ || !left_)
            return false;  // the data that it waits for are others
        if (attribute_) {
            std::copy_n(attributes_.begin() + at_ * kSectorSize, kSectorSize, out.begin());
        } else {
            storage_->read(at_, 1, out);
        }
        at_++;
        left_--;
        later(left_ ? kData : kDone, kGap);
        return true;
    }
    default: break;
    }
    not_modelled("a packet " + hex2(packet) + " of " + std::to_string(out.size()) + " bytes from it");
    return false;
}

}  // namespace vitaemu
