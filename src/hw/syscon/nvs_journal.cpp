#include "hw/syscon/nvs_journal.h"

#include <algorithm>
#include <span>
#include <string>

namespace vitaemu {
namespace {

constexpr std::size_t kBlock = 0x400, kRecordsOfBlock = 31, kFirst = 8, kHeader = 0x3E8;
constexpr std::size_t kDataBlocks = 4, kFirstSpare = 8, kBlocks = 16;
constexpr std::size_t kEntries = 25, kEntrySize = 40, kEntryData = 4, kEntryMark = 36;
constexpr std::uint32_t kFirstDataMark = 0x55555500, kDataMark = 0x55555555, kSpareMark = 0xAAAAAAAA,
                        kWritten = 0xFF00FFFF;

std::uint32_t mark_of(std::size_t block) {
    if (block < kDataBlocks)
        return block ? kDataMark : kFirstDataMark;
    return block < kFirstSpare ? 0xFFFFFFFF : kSpareMark;
}

void require(ByteSpan data, std::size_t size, const char* what) {
    if (data.size() != size) {
        throw FormatError(std::string(what) + " has " + std::to_string(data.size()) + " bytes, not " +
                          std::to_string(size));
    }
}

}  // namespace

Bytes make_nvs_journal(ByteSpan nvs, ByteSpan own) {
    require(nvs, 0xB60, "the syscon's NVS");
    if (!own.empty())
        require(own, kNvsOwnSize, "the syscon's own NVS");
    Bytes journal(kNvsJournalSize, 0xFF);
    for (std::size_t block = 0; block < kBlocks; ++block) {
        wr32(journal, block * kBlock, mark_of(block));
        if (block < kDataBlocks)
            journal[block * kBlock + kHeader] = 2;
    }
    const auto put = [&](std::size_t at, ByteSpan data) {
        constexpr std::size_t kData = kRecordsOfBlock * kNvsRecordSize;
        for (std::size_t i = 0; i < data.size(); ++i)
            journal[(at + i) / kData * kBlock + kFirst + (at + i) % kData] = data[i];
    };
    put(0, nvs);
    put(kNvsOwn, own);
    return journal;
}

Bytes factory_own_nvs() {
    constexpr std::size_t kCalibration = 0x30;
    constexpr std::size_t kAxes = 4;
    constexpr std::uint16_t kLeast = 0;
    constexpr std::uint16_t kMost = 0xFFC0;  // what the converter gives at the ends of a stick's way
    Bytes own(kNvsOwnSize, 0xFF);
    for (std::size_t axis = 0; axis < kAxes; ++axis) {
        wr16(own, kCalibration + axis * 4, kLeast);
        wr16(own, kCalibration + axis * 4 + 2, kMost);
    }
    return own;
}

Bytes read_nvs_journal(ByteSpan journal) {
    require(journal, kNvsJournalSize, "the NVS journal");
    for (std::size_t block = 0; block < kBlocks; ++block) {
        if ((block < kDataBlocks || block >= kFirstSpare) && rd32(journal, block * kBlock) != mark_of(block))
            throw FormatError("block " + std::to_string(block) + " of the NVS journal has another mark than expected");
    }
    Bytes store;
    for (std::size_t block = 0; block < kDataBlocks; ++block) {
        const ByteSpan data = sub(journal, block * kBlock + kFirst, kRecordsOfBlock * kNvsRecordSize);
        store.insert(store.end(), data.begin(), data.end());
    }
    for (std::size_t block = kFirstSpare; block < kBlocks; ++block) {
        for (std::size_t entry = 0; entry < kEntries; ++entry) {
            const std::size_t at = block * kBlock + kFirst + entry * kEntrySize;
            const std::size_t record = rd16(journal, at);
            if (rd32(journal, at + kEntryMark) == kWritten && record < kNvsStoreSize / kNvsRecordSize) {
                std::ranges::copy(journal.subspan(at + kEntryData, kNvsRecordSize),
                                  std::span(store).subspan(record * kNvsRecordSize).begin());
            }
        }
    }
    return store;
}

Bytes make_kept_ram(ByteSpan scratchpad, std::optional<std::uint32_t> clock) {
    require(scratchpad, 0x100, "the syscon's scratchpad");
    Bytes kept(kKeptScratchpad);
    if (clock) {
        kept[4] = 0x10;  // a reset that was asked for
        wr32(kept, kKeptClock, *clock);
    }
    kept.insert(kept.end(), scratchpad.begin(), scratchpad.end());
    unsigned sum = 0;
    for (std::size_t i = 4; i < 0x100; ++i)
        sum += kept[i];
    wr16(kept, 0, 0xA55A);
    wr16(kept, 2, static_cast<std::uint16_t>(0xFFFF - sum));
    return kept;
}

}  // namespace vitaemu
