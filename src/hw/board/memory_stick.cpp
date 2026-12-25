#include "hw/board/memory_stick.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>

namespace vitaemu {
namespace {

constexpr unsigned kType = 0x04, kParameters = 0x10, kCount = 0x11, kAddress = 0x13;
constexpr std::uint8_t kTypePro = 1;           // the class beside it, 0: a Memory Stick PRO
constexpr std::uint8_t kSerial = 0x80;         // of the first parameter; 0: four bits
constexpr std::size_t kInfoAt = 0x1A0, kInfoSize = 96;
constexpr std::uint64_t kMostSectors = 1ull << 26;  // 32 GB
constexpr std::uint32_t kMostBlocks = 0xF800;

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
    if (!sectors || sectors % block)
        throw FormatError("the memory stick's file must be a whole number of " + std::to_string(block / 2) + " KB blocks");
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

}  // namespace

MemoryStick::MemoryStick(std::shared_ptr<BlockDevice> storage, Diagnostics& diag)
    : storage_(std::move(storage)), diag_(diag), attributes_(attributes_for(storage_->sector_count())) {}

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
    auth_command_ = 0;
    cert_phase_ = false;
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

void MemoryStick::set_card_authentication(ByteSpan seed, const CardAuth::Identity& identity,
                                          ByteSpan certificate) {
    auth_.emplace(seed, identity, certificate);
    rng_ = Random::from_host();
}

void MemoryStick::not_modelled(const std::string& what) { diag_.stop("memory stick", what + " is not modelled"); }

bool MemoryStick::take(unsigned packet, ByteSpan data) {
    if (!power_)
        return false;
    switch (packet) {
    case tpc::set_registers:
        if (data.size() != window_.size())
            break;
        std::copy(data.begin(), data.end(), window_.begin());
        return true;
    case tpc::write_register: {
        const unsigned first = window_[2];
        if (data.size() != window_[3])
            break;
        if (first < kParameters || first + data.size() > registers_.size()) {
            not_modelled("a write to register " + hex2(first));
            return false;
        }
        std::copy(data.begin(), data.end(), registers_.begin() + first);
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
        if (auth_ && (auth_command_ == 0x48 || auth_command_ == 0x4A)) {
            if (auth_command_ == 0x48)
                auth_->begin(data);  // the host challenge
            else
                auth_->accept_proof(data);  // the host proof, accepted
            auth_command_ = 0;
            later(kDone, kThink);
            return true;
        }
        break;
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
    switch (command) {
    case 0x20:    // READ_DATA
    case 0x24: {  // READ_ATRB
        attribute_ = command == 0x24;
        const std::uint64_t size = attribute_ ? attributes_.size() / kSectorSize : storage_->sector_count();
        if (!count || std::uint64_t{address} + count > size)
            return later(kDone | kError, kAccess);
        at_ = address;
        left_ = count;
        return later(kData, kAccess);
    }
    case 0x25: return later(kDone, kThink);  // STOP
    // What a Vita memory card proves itself with. These are not among a Memory Stick's commands.
    case 0x48: case 0x49: case 0x4A:
        if (auth_) {  // a genuine card enters the data phase for the challenge
            auth_command_ = command;
            return later(kData, kThink);
        }
        return later(kRefused, kThink);
    case 0x4B:
        // The certificate read. A card given a certificate presents it; without one the card is
        // refused here -- rejected at the certificate stage until a genuine certificate is imported.
        if (auth_ && auth_->certificate()) {
            cert_phase_ = true;
            return later(kData, kThink);
        }
        return later(kRefused, kThink);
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
    case tpc::read_short_data:
        if (auth_ && auth_command_ == 0x49) {
            if (out.size() != 64 || !(interrupt_ & kData))
                break;
            const auto answer = auth_->answer(rng_->bytes(8));
            std::copy(answer.begin(), answer.end(), out.begin());
            auth_command_ = 0;
            later(kDone, kThink);
            return true;
        }
        break;
    case tpc::read_long_data: {
        if (out.size() != kSectorSize)
            break;
        if (!(interrupt_ & kData))
            return false;  // it has nothing to give
        if (cert_phase_) {
            const auto& cert = *auth_->certificate();
            std::copy(cert.begin(), cert.end(), out.begin());
            cert_phase_ = false;
            later(kDone, kGap);
            return true;
        }
        if (attribute_)
            std::copy_n(attributes_.begin() + at_ * kSectorSize, kSectorSize, out.begin());
        else
            storage_->read(at_, 1, out);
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
