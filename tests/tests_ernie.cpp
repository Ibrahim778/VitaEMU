// The syscon's chip around its processor: storage, registers, timers, I2C, the flash
// library and the board, first by themselves and then under the real firmware.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/syscon/nvs_journal.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

Bytes ramp(std::size_t n, unsigned first = 0) {
    Bytes b(n);
    for (std::size_t i = 0; i < n; ++i)
        b[i] = static_cast<std::uint8_t>(first + i + i / 251);
    return b;
}
bool erased(ByteSpan data) {
    return std::all_of(data.begin(), data.end(), [](std::uint8_t b) { return b == 0xFF; });
}

// --- storage -------------------------------------------------------------------------

void nvs_journal_layout() {
    const Bytes nvs = ramp(0xB60, 7), j = make_nvs_journal(nvs);
    CHECK(j.size() == 0x4000);
    CHECK(rd32(j, 0) == 0x55555500 && rd32(j, 0x400) == 0x55555555 && rd32(j, 0x800) == 0x55555555 && rd32(j, 0xC00) == 0x55555555);
    for (std::size_t block = 0; block < 16; ++block) {
        CHECK(rd32(j, block * 0x400 + 4) == 0xFFFFFFFF);
        if (block < 4) {
            CHECK(j[block * 0x400 + 0x3E8] == 2 && erased(sub(j, block * 0x400 + 0x3E9, 0x17)));
        } else {
            CHECK(rd32(j, block * 0x400) == (block < 8 ? 0xFFFFFFFF : 0xAAAAAAAA));
            CHECK(erased(sub(j, block * 0x400 + 8, 0x3F8)));
        }
    }
    CHECK(j[8] == nvs[0] && j[0x3E7] == nvs[0x3DF] && j[0x408] == nvs[0x3E0]);
    CHECK(j[0x800 + 8 + 0xB5F - 2 * 0x3E0] == nvs[0xB5F]);
    CHECK(erased(sub(j, 0x800 + 8 + 0xB60 - 2 * 0x3E0, 0x3E0 - (0xB60 - 2 * 0x3E0))) && erased(sub(j, 0xC08, 0x3E0)));
    CHECK(throws<FormatError>([] { (void)make_nvs_journal(Bytes(0xB5F)); }));
    CHECK(throws<FormatError>([] { (void)make_nvs_journal(Bytes(0xB61)); }));
}

void nvs_journal_reads_back() {
    const Bytes nvs = ramp(0xB60, 7);
    Bytes want = nvs;
    want.resize(kNvsStoreSize, 0xFF);
    Bytes j = make_nvs_journal(nvs);
    CHECK(read_nvs_journal(j) == want);
    const auto entry = [&](std::size_t block, std::size_t n, unsigned record, std::uint8_t fill, bool written) {
        const std::size_t at = block * 0x400 + 8 + n * 40;
        wr16(j, at, static_cast<std::uint16_t>(record));
        std::fill_n(j.begin() + at + 4, 32, fill);
        if (written)
            wr32(j, at + 36, 0xFF00FFFF);
    };
    entry(8, 0, 5, 0x11, true);
    entry(8, 1, 122, 0x22, true);
    entry(9, 0, 5, 0x33, true);
    entry(9, 1, 5, 0x44, false);
    std::fill_n(want.begin() + 5 * 32, 32, std::uint8_t{0x33});
    std::fill_n(want.begin() + 122 * 32, 32, std::uint8_t{0x22});
    CHECK(read_nvs_journal(j) == want);

    Bytes broken = j;
    std::fill_n(broken.begin() + 0x800, 0x400, std::uint8_t{0xFF});
    CHECK(throws<FormatError>([&] { (void)read_nvs_journal(broken); }));
    broken = j;
    wr32(broken, 9 * 0x400, 0x55555555);
    CHECK(throws<FormatError>([&] { (void)read_nvs_journal(broken); }));
    CHECK(throws<FormatError>([] { (void)read_nvs_journal(Bytes(0x3FFF)); }));
}

void kept_ram_layout() {
    const Bytes pad = ramp(0x100, 3), kept = make_kept_ram(pad);
    CHECK(kept.size() == 0x10E && rd16(kept, 0) == 0xA55A);
    CHECK(std::equal(pad.begin(), pad.end(), kept.begin() + 0x0E));
    CHECK(std::all_of(kept.begin() + 4, kept.begin() + 0x0E, [](std::uint8_t b) { return b == 0; }));
    CHECK(rd16(kept, 2) == ((0xFFFF - std::accumulate(kept.begin() + 4, kept.begin() + 0x100, 0u)) & 0xFFFF));
    CHECK(throws<FormatError>([] { (void)make_kept_ram(Bytes(0xFF)); }));
}

}  // namespace

void register_ernie_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["nvs_journal_layout"] = nvs_journal_layout;
    tests["nvs_journal_reads_back"] = nvs_journal_reads_back;
    tests["kept_ram_layout"] = kept_ram_layout;
}
