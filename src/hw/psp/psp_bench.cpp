#include "hw/psp/psp_bench.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace vitaemu {
namespace {

// Where the ARM keeps the two, by its own addresses: ours to choose.
constexpr Addr kMain = 0x40000000, kBuffer = 0x50000000;
constexpr std::uint32_t kMainSize = 0x4000000, kBufferSize = 0x100000, kStride = 2048;
constexpr std::uint32_t kPhysical = 0x1FFFFFFF;
// Main memory as the PSP sees it through its four banks.
constexpr std::uint32_t kMainEnd = pspmap::main + pspmap::banks * pspmap::bank_size;

std::uint32_t le(ByteSpan data, std::size_t at, unsigned size) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < size; i++)
        value |= std::uint32_t{data[at + i]} << (8 * i);
    return value;
}

[[noreturn]] void refuse(const std::string& why) { throw std::runtime_error("not a program for this bench: " + why); }

}  // namespace

PspBench::PspBench()
    : edram_(std::make_shared<Ram>(pspmap::edram_size)),
      main_(std::make_shared<Ram>(kMainSize)),
      buffer_(std::make_shared<Ram>(kBufferSize)) {
    kermit_ = std::make_unique<Kermit>(scheduler_, diag_, edram_,
                                       std::vector<PspBus::Memory>{{kMain, main_}, {kBuffer, buffer_}});
    picture_ = {kWidth, kHeight, std::vector<std::uint32_t>(kWidth * kHeight, 0xFF000000u)};
    kermit_->on_picture = [this] { take_picture(); };
    // The four banks as the ARM's driver sets them: the second one twice.
    const std::uint32_t at[pspmap::banks] = {0, 0x1000000, 0x1000000, 0x3000000};
    for (unsigned n = 0; n < pspmap::banks; n++)
        arm_write(*kermit_->arm_grab(), 0x120 + 4 * n, (kMain + at[n]) | 1);
}

void PspBench::load(ByteSpan elf) {
    if (loaded_)
        throw std::logic_error("PspBench::load twice");
    if (elf.size() < 52 || std::memcmp(elf.data(),
                                       "\x7F"
                                       "ELF",
                                       4) != 0)
        refuse("no ELF header");
    if (elf[4] != 1 || elf[5] != 1)
        refuse("not 32-bit little-endian");
    if (le(elf, 16, 2) != 2 || le(elf, 18, 2) != 8)
        refuse("not a plain MIPS executable");
    const std::uint32_t entry = le(elf, 24, 4);
    const std::uint32_t table = le(elf, 28, 4);
    const std::uint32_t entry_size = le(elf, 42, 2);
    const std::uint32_t count = le(elf, 44, 2);
    if (entry_size < 32 || !count || std::uint64_t{table} + std::uint64_t{entry_size} * count > elf.size())
        refuse("its program headers are not there");

    bool entry_loaded = false;
    for (std::uint32_t n = 0; n < count; n++) {
        const std::size_t h = table + std::size_t{n} * entry_size;
        if (le(elf, h, 4) != 1)  // only PT_LOAD is loaded
            continue;
        const std::uint32_t offset = le(elf, h + 4, 4);
        const std::uint32_t address = le(elf, h + 8, 4);
        const std::uint32_t in_file = le(elf, h + 16, 4);
        const std::uint32_t in_memory = le(elf, h + 20, 4);
        if (in_file > in_memory || std::uint64_t{offset} + in_file > elf.size())
            refuse("a segment is not all in the file");
        const std::uint32_t phys = address & kPhysical;
        if (phys < pspmap::main || std::uint64_t{phys} + in_memory > kMainEnd)
            refuse("a segment is not in main memory");
        std::vector<std::uint8_t> bytes(in_memory, 0);
        std::copy_n(elf.begin() + offset, in_file, bytes.begin());
        // A bank at a time: one is one memory.
        for (std::uint32_t done = 0; done < in_memory;) {
            const std::uint32_t at = phys + done;
            const std::uint32_t here = std::min(in_memory - done, pspmap::bank_size - (at & (pspmap::bank_size - 1)));
            if (!kermit_->bus().bus().write_block(at, ByteSpan(bytes.data() + done, here)))
                refuse("a segment does not fit");
            done += here;
        }
        entry_loaded = entry_loaded || ((entry & kPhysical) >= phys && (entry & kPhysical) - phys < in_memory);
    }
    if (!entry_loaded || (entry & 3))
        refuse("its entry is not in what it loads");

    loaded_ = true;
    kermit_->set_reset(false);
    Allegrex& cpu = kermit_->cpu();
    cpu.write_cop0(c0::status, c0status::cu0 | c0status::cu1 | c0status::cu2);
    cpu.gpr[29] = kStack;
    cpu.set_pc(entry);

    // The ARM's part: the LCD DMA into our buffer, with the values its driver writes.
    Device& dma = *kermit_->lcd_dma();
    const std::pair<Addr, std::uint32_t> writes[] = {
        {0x24, 0xFF0000}, {0x28, 0}, {0xC0, 0},       {0x34, kWidth},    {0x38, 0},
        {0x3C, kHeight},  {0x40, 0}, {0x4C, kBuffer}, {0x78, 0},         {0x84, 0},
        {0x50, kStride},  {0x94, 2}, {0x98, 1},       {0xC0, 0x1000000}, {0x04, 1}};
    for (const auto& [at, value] : writes)
        arm_write(dma, at, value);
}

void PspBench::take_picture() {
    const std::uint8_t* from = buffer_->bytes().data();
    for (unsigned y = 0; y < kHeight; y++)
        std::memcpy(&picture_.pixels[y * kWidth], from + y * kStride, kWidth * 4);
    pictures_++;
}

}  // namespace vitaemu
