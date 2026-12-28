#include "hw/gpu/pds.h"

#include "common/numbers.h"

namespace vitaemu {

namespace {
constexpr std::uint32_t kHalt = 0xAF00'0000;
constexpr unsigned kIterate = 2, kLoad = 3, kTexture = 4, kShader = 5, kState = 6;  // where a move sends its words

}  // namespace

PdsProgram read_pds(GpuView& memory, std::uint32_t at, unsigned data) {
    // The data are two banks: words 0 and 1 of every four, and words 2 and 3.
    std::vector<std::uint32_t> words(data * 4 + 4);
    asking(kAsksConstants, [&] { memory.read(at, words.data(), data * 16); });
    const auto instruction = [&](std::uint32_t n) {
        return asking(kAsksPrograms, [&] { return memory.word(at + data * 16 + 4 * n); });
    };
    const auto bank0 = [&](std::uint32_t n) {
        return n < data ? &words[4 * n] : throw GpuUnknown("a PDS program that reads past its data");
    };
    const auto bank1 = [&](std::uint32_t n) { return bank0(n) + 2; };

    PdsProgram program;
    std::uint32_t stride = 0;  // of the vertex stream whose place was computed last
    bool by_copy = false;
    constexpr unsigned kLongest = 256;
    for (unsigned n = 0; n < kLongest; n++) {
        const std::uint32_t code = instruction(n);
        if (code == kHalt)
            return program;
        if ((code & 0xFFFD'E1FF) ==
            0x6780'0070) {  // the number of the vertex, or of its copy, times the stream's stride
            by_copy = code >> 17 & 1;
            const std::uint32_t stream = code >> 9 & 15;
            stride = bank1(stream / 2)[stream & 1];
            // The products are of 16 bits of the number. For numbers of 32 bits the upper half
            // is multiplied too, moved up and added; the number here is always the whole one.
            if (instruction(n + 1) == (code ^ 0x0001'0040)) {
                for (const std::uint32_t next : {code ^ 0x0001'0040, 0xF730'1030u, 0x4760'6070u}) {
                    if (const std::uint32_t word = instruction(++n); word != next)
                        throw GpuUnknown("PDS instruction " + hex_number(word));
                }
            }
            continue;
        }
        if ((code & 0xFF03'FFFF) == 0x2F01'81A3) {  // an attribute, from there
            const std::uint32_t* const from = bank0(code >> 18 & 63);
            program.loads.push_back({from[0], (from[1] & 0xFF) + 1, from[1] >> 8 & 0xFF, stride, by_copy});
            continue;
        }
        if (code >> 27)
            throw GpuUnknown("PDS instruction " + hex_number(code));
        // Two words of each bank are at hand; four fields choose among them.
        const auto from = [&](std::uint32_t which) {
            return (which & 2 ? bank1(code >> 12 & 63) : bank0(code >> 18 & 63))[which & 1];
        };
        const auto moved = [&](unsigned word) { return from(code >> (10 - 2 * word) & 3); };
        switch (code & 15) {
        case kIterate:
            // Only the first of the four words counts; the bits that would choose the others
            // say how it is wanted.
            program.inputs.push_back({moved(0), (code >> 4 & 3) + 1, (code >> 6 & 3) + 1});
            break;
        case kLoad:
            if (moved(1) >> 16)
                throw GpuUnknown("a PDS load of " + hex_number(moved(1)));
            program.loads.push_back({moved(0), (moved(1) & 0xFF) + 1, moved(1) >> 8 & 0xFF, 0});
            break;
        case kTexture: {
            PdsInput* const input = program.inputs.empty() ? nullptr : &program.inputs.back();
            if (!input || input->textured)
                throw GpuUnknown("a texture that is read without a place");
            input->textured = true;
            input->format = code >> 4 & 3;
            input->partial = code >> 6 & 1;
            if (code & 0xF80)
                throw GpuUnknown("PDS instruction " + hex_number(code));
            input->texture = {from(0), from(1), from(2), from(3)};
            break;
        }
        case kShader:
            program.shader = moved(0);
            program.has_shader = true;
            break;
        case kState: {
            constexpr std::uint32_t kNumber =
                0x0080'0000;  // what is moved is no data, but a number that the program is started with
            if (!(code & kNumber))
                break;  // the tiles that the end of a scene concerns
            const std::uint32_t which = code >> 18 & 31;
            const std::uint32_t to = moved(1);
            if (which > 1 || (code & 0xCC0) || (code >> 4 & 3) != (code >> 8 & 3) || !(code & 0x200) || (to & ~0xFF00u))
                throw GpuUnknown("PDS instruction " + hex_number(code) + " with " + hex_number(to));
            const PdsNumber number{to >> 8, which == 1};
            if (program.numbers.empty() ||
                program.numbers.back() != number)  // the library has the last one three times
                program.numbers.push_back(number);
            break;
        }
        default: throw GpuUnknown("PDS instruction " + hex_number(code));
        }
    }
    throw GpuUnknown("a PDS program without an end");
}

}  // namespace vitaemu
