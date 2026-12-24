// Venezia's H.264 encoder side: the cores' bin writer, the CABAC engine and the variable
// length writer, against bytes worked out from ITU-T H.264 by hand.
#include <cstring>
#include <memory>
#include <vector>

#include "cpu/mep/bin_writer.h"
#include "hw/venezia/avc_writer.h"
#include "hw/venezia/cabac_unit.h"
#include "test_util.h"

using namespace vitaemu;

namespace {
void avcenc_bins() {
    BinWriter w;
    const auto op = [&w](std::uint16_t code, std::uint32_t rn, std::uint32_t rm) {
        CHECK(w.execute(code, rn, rm));
        return rn;
    };
    CHECK(op(0x0000, 0x5, 3) == 0);        // 101
    CHECK(op(0x0000, 0xFFFF'FFFF, 28) == 0);
    CHECK(op(0x0000, 0x3, 2) == 1);        // the 32nd bit is the first of these two
    CHECK(op(0x8002, 0, 0) == 0xBFFF'FFFF);
    CHECK(op(0x8003, 0, 0) == 31);
    op(0x0001, 0, 0);
    CHECK(op(0x8002, 0, 0) == 0x8000'0000);  // the one bit left over
    CHECK(op(0x4000, 0, 0x0102'0304) == 0x0403'0201);
    std::uint32_t rn = 0;
    CHECK(!w.execute(0x8007, rn, 0) && !w.execute(0x2000, rn, 0) && !w.execute(0x0000, rn, 33));
}

// A P slice of one skipped macroblock: the header, then mb_skip_flag (context 11, state 6
// with 1 the likelier at QP 26) and end_of_slice_flag through the arithmetic coder.
void avcenc_cabac() {
    const auto ram = std::make_shared<Ram>(CabacUnit::kBuffersSize);
    CabacUnit unit(ram);
    unit.reset();
    std::uint32_t word = 0;  // the output's buffer and bytes, as the program carries them
    const auto command = [&](unsigned operation) {
        unit.write(0x04, 4, word | operation);
        const std::uint32_t status = unit.read(0x08, 4);
        word = (status & 0x01FF'0000);
        return status >> 8 & 3;
    };
    unit.write(0x48, 4, 0x1042'0001);                // log2(MaxFrameNum) is 4
    command(15);
    unit.write(0x50, 4, 8);
    unit.write(0x54, 4, 0x41);
    unit.write(0x5C, 4, 1);
    command(3);
    unit.write(0x1000, 4, 0x4 | 5u << 12);           // P, first_mb_in_slice 0
    unit.write(0x1004, 4, 1u << 16);                 // frame_num 1
    command(10);
    unit.write(0x44, 4, 26);
    command(5);
    unit.write(0x40, 4, 0);
    unit.write(0x4C, 4, 0);                          // one macroblock wide
    ram->bytes()[3] = 0xC0;                          // the bins: 1, 1
    CHECK(command(6) == 0);
    command(11);
    static constexpr std::uint8_t kWanted[] = {0, 0, 0, 1, 0x41, 0x9A, 0x23, 0xFF, 0xA6, 0x80};
    CHECK(unit.read(0x58, 4) == sizeof kWanted);
    for (unsigned i = 0; i < sizeof kWanted; i++)
        CHECK(ram->bytes()[2 * CabacUnit::kBuffer + (i ^ 3)] == kWanted[i]);
    CHECK(throws<UnmappedOffset>([&] { unit.write(0x04, 4, 12); }));
    CHECK(throws<UnmappedOffset>([&] { unit.read(0x40, 4); }));

    // Two zeros are in the buffer already, and a slice's header that begins with 1 follows:
    // the three that keeps them from being a start code comes between.
    ram->bytes()[2 * CabacUnit::kBuffer + 2] = ram->bytes()[2 * CabacUnit::kBuffer + 3] = 0;
    unit.write(0x00, 4, 1);
    unit.write(0x48, 4, 0x1042'0001);
    unit.write(0x58, 4, 2);
    word = 2u << 16;
    command(15);
    unit.write(0x1000, 4, 0x4 | 5u << 12 | 127u << 16);  // first_mb_in_slice 127: seven zeros, a one
    unit.write(0x1004, 4, 1u << 16);
    command(10);
    CHECK(ram->bytes()[2 * CabacUnit::kBuffer + (2 ^ 3)] == 3);
    CHECK(ram->bytes()[2 * CabacUnit::kBuffer + (3 ^ 3)] == 1);
}

// One row's tables, as the firmware lays a macroblock's parts out.
struct Row {
    std::array<std::vector<std::uint8_t>, AvcSlice::kTables> data;
    AvcSlice::Tables tables() {
        AvcSlice::Tables t = {};
        for (unsigned i = 0; i < AvcSlice::kTables; i++)
            t[i] = {data[i].data(), data[i].data() + data[i].size()};
        return t;
    }
};

void avcenc_cavlc() {
    AvcWriter w;
    std::vector<std::uint8_t> out(16);
    // Two skipped macroblocks: a run of 2, and the stop bit.
    Row skipped;
    skipped.data[AvcSlice::kMacroblocks].assign(32, 0);
    skipped.data[AvcSlice::kMacroblocks][0] = skipped.data[AvcSlice::kMacroblocks][16] = 1;
    AvcSlice::Tables t = skipped.tables();
    w.begin(true, 2);
    w.load(out, 0xFF, 0xFF);
    CHECK(w.macroblock(t) && w.macroblock(t));
    w.end();
    CHECK(w.bytes() == 1 && out[0] == 0x70);

    // Intra16x16 with its DC alone: the much printed block 0 3 -1 0 / 0 -1 1 0 / 1 0 0 0,
    // whose code at nC 0 is 000010001110010111101101.
    Row intra;
    intra.data[AvcSlice::kMacroblocks].assign(16, 0);
    intra.data[AvcSlice::kMacroblocks][1] = 3;
    intra.data[AvcSlice::kMacroblocks][15] = 1;  // coded: the luma DC
    intra.data[AvcSlice::kChromaModes] = {0};
    const std::int16_t dc[16] = {0, 3, -1, 0, 0, -1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    intra.data[AvcSlice::kLuma].resize(32);
    std::memcpy(intra.data[AvcSlice::kLuma].data(), dc, 32);
    t = intra.tables();
    w.begin(false, 1);
    w.load(out, 0xFF, 0xFF);
    CHECK(w.macroblock(t));
    w.end();
    static constexpr std::uint8_t kWanted[] = {0x26, 0x11, 0xCB, 0xDB};
    CHECK(w.bytes() == 4 && std::memcmp(out.data(), kWanted, 4) == 0);

    // What would read as a start code is kept apart, also from the bytes before.
    w.load(out, 0, 0);
    w.put(1, 24);
    CHECK(w.bytes() == 5 && out[0] == 3 && out[1] == 0 && out[2] == 0 && out[3] == 3 && out[4] == 1);
    w.load(std::span(out).first(1), 0xFF, 0xFF);
    w.put(0xFFFF, 16);
    CHECK(w.overflowed() && w.bytes() == 1);
}
}  // namespace

void register_avcenc_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["avcenc_bins"] = avcenc_bins;
    tests["avcenc_cabac"] = avcenc_cabac;
    tests["avcenc_cavlc"] = avcenc_cavlc;
}
