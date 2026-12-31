#include "firmware/syscon_update.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "common/numbers.h"
#include "crypto/crypto.h"
#include "firmware/sce.h"

namespace vitaemu {

namespace {

constexpr std::uint8_t kVersion = 0x01, kFirmwareType = 0x02, kBlock = 0x10, kChecksum = 0x20;
constexpr std::size_t kPacketHeader = 0x10, kChecksumPacket = 0x18;
constexpr std::uint32_t kLastBlock = 0x17F;  // the highest number the format allows

[[noreturn]] void bad(const std::string& what) { throw FormatError("syscon update: " + what); }

// `size` bytes at `at`, or an error that speaks of the package.
ByteSpan part(ByteSpan package, std::size_t at, std::size_t size) {
    if (at > package.size() || size > package.size() - at)
        bad("the packet at offset " + hex_number(static_cast<std::uint32_t>(at)) + " goes on outside the package");
    return sub(package, at, size);
}

// The size of a packet's data is the one number here with its high byte first.
std::uint16_t data_size(ByteSpan packet) { return static_cast<std::uint16_t>(rd8(packet, 2) << 8 | rd8(packet, 3)); }

void need_layout(ByteSpan packet, std::uint8_t offset, std::size_t at) {
    if (rd8(packet, 1) != offset || data_size(packet) != 0)
        bad(std::format("the packet at offset 0x{:08x} has a layout this format does not use", at));
}

// A packet without data that has to be at `at`.
ByteSpan expect(ByteSpan package, std::size_t at, std::uint8_t type) {
    const ByteSpan packet = part(package, at, kPacketHeader);
    if (rd8(packet, 0) != type) {
        bad("expected type " + hex_number(type, 2) + " at offset " + hex_number(static_cast<std::uint32_t>(at)) +
            ", found " + hex_number(rd8(packet, 0), 2));
    }
    need_layout(packet, kPacketHeader, at);
    return packet;
}

}  // namespace

SysconUpdateHeader syscon_update_header(ByteSpan package) {
    if (package.size() < 4)
        bad("too short to be a package");
    const ByteSpan version = expect(package, 0, kVersion);
    const ByteSpan type = expect(package, kPacketHeader, kFirmwareType);
    return {rd32(version, 4), rd32(version, 8), rd32(type, 8)};
}

SysconUpdate decrypt_syscon_update(ByteSpan package, const KeyIv& key) {
    SysconUpdate update;
    update.header = syscon_update_header(package);

    // The whole layout first, then the decryption: one CBC chain over all blocks in the
    // order of the file, whatever their numbers.
    std::vector<std::uint32_t> order;
    Bytes data;
    Bytes checksum;
    std::size_t at = 2 * kPacketHeader;
    while (checksum.empty()) {
        if (at == package.size())
            bad("the package ends without a packet of type 0x20");
        const std::uint8_t type = rd8(package, at);
        if (type == kChecksum) {
            const ByteSpan packet = part(package, at, kChecksumPacket);
            need_layout(packet, kChecksumPacket, at);
            const ByteSpan sum = sub(packet, 4, 20);
            checksum.assign(sum.begin(), sum.end());
            at += kChecksumPacket;
        } else if (type == kBlock) {
            const ByteSpan packet = part(package, at, kPacketHeader);
            const std::uint32_t number = rd32(packet, 4);
            const std::string block = "block " + hex_number(number);
            if (rd8(packet, 1) != kPacketHeader || data_size(packet) != kSysconBlockSize ||
                rd32(packet, 8) != kSysconBlockSize)
                bad(block + " is not laid out as a block of 0x400 bytes");
            if (number > kLastBlock)
                bad(block + " lies outside any syscon's flash");
            if (std::ranges::find(order, number) != order.end())
                bad(block + " is there twice");
            const ByteSpan secret = part(package, at + kPacketHeader, kSysconBlockSize);
            order.push_back(number);
            data.insert(data.end(), secret.begin(), secret.end());
            at += kPacketHeader + kSysconBlockSize;
        } else {
            bad("a packet of type " + hex_number(type, 2) + " at offset " + hex_number(static_cast<std::uint32_t>(at)) +
                ", where only blocks and the checksum can be");
        }
    }
    if (at != package.size())
        bad("there are bytes after the end");
    if (order.empty())
        bad("the package has no block");

    data = aes_cbc_decrypt(key.key, key.iv, data);
    if (sha1(data) != checksum) {
        throw KeyError("syscon update for board " + hex_number(update.header.hardware_info) +
                       ": the checksum does not match: the wrong key, or a damaged package");
    }
    for (std::size_t n = 0; n < order.size(); n++) {
        const auto first = data.begin() + static_cast<std::ptrdiff_t>(n * kSysconBlockSize);
        update.blocks.emplace(order[n], Bytes(first, first + kSysconBlockSize));
    }
    return update;
}

Bytes syscon_flash_image(const SysconUpdate& update) {
    constexpr std::uint32_t kInfo = 0xF00;  // the board, then the version
    Bytes flash(kSysconFlashSize, 0xFF);
    for (const auto& [number, data] : update.blocks) {
        if (number >= kSysconFlashSize / kSysconBlockSize || data.size() != kSysconBlockSize)
            bad("block " + hex_number(number) + " does not fit a flash of 256 KiB");
        std::ranges::copy(data, flash.begin() + static_cast<std::ptrdiff_t>(number * kSysconBlockSize));
    }
    for (std::uint32_t needed : {0u, kInfo / static_cast<std::uint32_t>(kSysconBlockSize)}) {
        if (!update.blocks.contains(needed))
            bad("block " + hex_number(needed) + " is missing");
    }
    if (rd32(flash, kInfo) != update.header.hardware_info) {
        bad("the firmware is for board " + hex_number(rd32(flash, kInfo)) + ", the package for " +
            hex_number(update.header.hardware_info));
    }
    if (rd32(flash, kInfo + 4) != update.header.version) {
        bad(std::format("the firmware has version 0x{:08x}, the package 0x{:08x}", rd32(flash, kInfo + 4),
                        update.header.version));
    }
    const std::uint16_t reset = rd16(flash, 0);
    if (!update.blocks.contains(reset / static_cast<std::uint32_t>(kSysconBlockSize)))
        bad("the reset vector " + hex_number(reset, 4) + " points at nothing the package holds");
    return flash;
}

}  // namespace vitaemu
