// DMA controller 5 under the driver that uses it: the firmware's ss_mgr, from the user's own files,
// makes the commands, the controller carries them out, and published examples have to come out.
// What ss_mgr needs from the rest of the kernel is done here, and only that.
// docs/hardware/dmac.md.
#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "common/io.h"
#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "cpu/arm/arm_core.h"
#include "crypto/crypto.h"
#include "hw/soc/dma_keyring.h"
#include "hw/soc/dmac.h"
#include "test_util.h"

namespace vitaemu {

namespace {

constexpr Addr kModule = 0x8100'0000, kRam = 0x1000'0000, kHost = 0xE000'0000;
constexpr std::uint32_t kModuleSize = 0x10000, kRamSize = 0x20000;
constexpr Addr kIn = kRam, kOut = kRam + 0x1000, kKey = kRam + 0x2000, kIv = kRam + 0x3000, kGlue = kRam + 0x8000,
               kStack = kRam + kRamSize;

// The rest of the kernel: a call puts its four arguments at 0x20 * n and reads the result behind them.
struct Host : Device {
    std::vector<std::function<std::uint32_t(const std::array<std::uint32_t, 4>&)>> calls;
    std::array<std::uint32_t, 4> given{};
    std::uint32_t result = 0;
    const char* name() const override { return "host"; }
    std::uint32_t read(Addr offset, unsigned /*size*/) override {
        if (offset % 0x20 != 0x10)
            throw UnmappedOffset(name(), offset);
        return result;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        if (size != 4 || offset % 0x20 > 0xC || offset / 0x20 >= calls.size())
            throw UnmappedOffset(name(), offset);
        given[offset % 0x20 / 4] = value;
        if (offset % 0x20 == 0xC) {
            if (!calls[offset / 0x20])
                throw UnmappedOffset("a function of the kernel that is not here", offset / 0x20);
            result = calls[offset / 0x20](given);
        }
    }
};

struct Driver {
    Diagnostics diag;
    Bus bus;
    Scheduler scheduler;
    std::shared_ptr<Ram> low = std::make_shared<Ram>(0x1000), module = std::make_shared<Ram>(kModuleSize),
                         ram = std::make_shared<Ram>(kRamSize);
    std::shared_ptr<Host> host = std::make_shared<Host>();
    Random random = Random::from_seed(hex("01"));
    std::shared_ptr<DmaKeyring> keys = std::make_shared<DmaKeyring>();
    Dmac dmac{5, bus, diag, scheduler, [this] { return scheduler.now(); }, &random};
    ArmCore core{0, bus, diag};
    std::map<std::uint32_t, Addr> exports;
    std::set<std::uint32_t> commands;  // the low bits of what the driver asked for
    unsigned done = 0;

    explicit Driver(const std::filesystem::path& image) {
        dmac.keys = keys;
        dmac.on_interrupt = [this](unsigned line, bool level) { done += !line && level; };
        map(0, low);
        map(kModule, module);
        map(kRam, ram);
        bus.map_device(kHost, 0x4000, host);
        load(read_file(image.string()));
        CHECK(bus.write(kGlue, 4, 0xE320F003));  // wfi: where a call comes back to
    }
    void map(Addr at, const std::shared_ptr<Ram>& what) {
        bus.map_ram(at, what, 0, what->bytes().size(), "ram");
        core.map_ram(at, what->bytes().data(), what->bytes().size());
    }
    std::uint32_t word(Addr at) {
        std::uint32_t v = 0;
        CHECK(bus.read(at, 4, v));
        return v;
    }
    std::uint32_t half(Addr at) {
        std::uint32_t v = 0;
        CHECK(bus.read(at, 2, v));
        return v;
    }
    Bytes get(Addr at, std::size_t size) const {
        Bytes out(size);
        CHECK(bus.read_block(at, out));
        return out;
    }
    void put(Addr at, ByteSpan bytes) { CHECK(bus.write_block(at, bytes)); }

    void load(const Bytes& elf) {
        const std::uint32_t entry = rd32(elf, 24);
        const std::uint32_t headers = rd32(elf, 28);
        Addr first = 0;
        for (unsigned n = 0; n < rd16(elf, 44); n++) {
            const std::size_t h = headers + 32 * n;
            if (rd32(elf, h) != 1)
                continue;
            if (n == entry >> 30)
                first = rd32(elf, h + 8);
            if (rd32(elf, h + 16))
                put(rd32(elf, h + 8), ByteSpan(elf).subspan(rd32(elf, h + 4), rd32(elf, h + 16)));
        }
        const Addr info = first + (entry & 0x3FFF'FFFF);
        for (Addr at = first + word(info + 0x24); at < first + word(info + 0x28); at += half(at) & 0xFF) {
            for (unsigned n = 0; n < half(at + 6); n++)
                exports[word(word(at + 0x18) + 4 * n)] = word(word(at + 0x1C) + 4 * n);
        }
        const auto known = kernel();
        for (Addr at = first + word(info + 0x2C); at < first + word(info + 0x30); at += half(at) & 0xFF) {
            const Addr table = at + ((half(at) & 0xFF) == 0x24 ? 0x14 : 0x1C);
            for (unsigned n = 0; n < half(at + 6); n++) {
                const auto found = known.find(word(word(table) + 4 * n));
                const Addr stub = word(word(table + 4) + 4 * n) & ~3u;
                const auto index = static_cast<std::uint32_t>(host->calls.size());
                const Addr glue = kGlue + 0x20 + 0x20 * index;
                host->calls.push_back(found == known.end() ? nullptr : found->second);
                CHECK(bus.write(stub, 4, 0xE51FF004) && bus.write(stub + 4, 4, glue));  // ldr pc, [pc, #-4]
                // ldr ip, [pc, #8]; stm ip, {r0-r3}; ldr r0, [ip, #16]; bx lr
                std::uint32_t code[] = {0xE59FC008, 0xE88C000F, 0xE59C0010, 0xE12FFF1E, kHost + 0x20 * index};
                for (unsigned w = 0; w < 5; w++)
                    CHECK(bus.write(glue + 4 * w, 4, code[w]));
            }
        }
    }

    std::map<std::uint32_t, std::function<std::uint32_t(const std::array<std::uint32_t, 4>&)>> kernel() {
        using Given = const std::array<std::uint32_t, 4>&;
        const auto nothing = [](Given) { return 0u; };
        return {
            {0x0AB9BF5C,
             [this](Given a) {
                 put(a[0], Bytes(a[2], static_cast<std::uint8_t>(a[1])));
                 return a[0];
             }},  // memset
            {0x40C88316,
             [this](Given a) {
                 put(a[0], get(a[1], a[2]));
                 return a[0];
             }},  // memcpy
            {0x8D160E65,
             [this](Given a) {
                 store(a[1], a[0]);
                 return 0u;
             }},  // the physical address
            {0x4DF40893, nothing},
            {0x2BB92967, nothing},
            {0xEE934615, nothing},
            {0xEEF091A7, nothing},  // no sleep, no slower clock
            {0x70627F3A, nothing},
            {0xDB395782, nothing},  // a mutex
            {0x7CD5088A, [](Given) { return 1u; }},
            {0xADFF1186, nothing},  // an operation of dmacmgr, and its end
            {0xFCE4171A,
             [](Given a) {
                 CHECK(a[0] == 1 && a[1] == 0x13);
                 return 0u;
             }},  // it is for controller 5
            {0x01A599E0,
             [this](Given a) {
                 setup(a[1]);
                 return 0u;
             }},
            {0x543F54CF,
             [this](Given) {
                 dmac.write(0x1C, 4, 1);
                 return 0u;
             }},  // start
            {0x397A917C,
             [this](Given) {
                 CHECK(done == 1);
                 done = 0;
                 dmac.write(0x28, 4, 1);
                 return 0u;
             }},  // wait
            // Its secure module puts a key into a slot: here as it is, there after a decryption.
            {0x122ACDEA,
             [this](Given a) {
                 for (std::uint32_t at = 0; at < a[1]; at += 4)
                     keys->write(a[2] * 0x20 + at, 4, word(a[0] + at));
                 return 0u;
             }},
        };
    }
    void store(Addr at, std::uint32_t value) { CHECK(bus.write(at, 4, value)); }

    // What dmacmgr does with one operation in one piece
    void setup(Addr param) {
        const Addr cipher = param + 0x1C;
        for (const auto& [to, from] : {std::pair{0x00u, param},
                                       {0x04u, param + 4},
                                       {0x08u, param + 8},
                                       {0x0Cu, param + 0xC},
                                       {0x10u, cipher},
                                       {0x14u, cipher + 4},
                                       {0x30u, cipher + 8},
                                       {0x2Cu, param + 0x14}})
            dmac.write(to, 4, word(from));
        for (unsigned n = 0; n < 16; n++)
            dmac.write(0x200 + 4 * n, 4, word(cipher + 0x10 + 4 * n));
        commands.insert(word(param + 0xC) & 0xFFF);
    }

    std::uint32_t call(std::uint32_t function, const std::vector<std::uint32_t>& arguments) {
        const Addr stack = kStack - 0x100;
        for (std::size_t n = 0; n < arguments.size(); n++) {
            if (n < 4) {
                core.set_reg(static_cast<unsigned>(n), arguments[n]);
            } else {
                CHECK(bus.write(stack + 4 * static_cast<Addr>(n - 4), 4, arguments[n]));
            }
        }
        core.set_reg(13, stack);
        core.set_reg(14, kGlue);
        core.set_reg(15, exports.at(function));
        core.set_irq(0, true);  // wakes it from the last call's end; it is masked
        core.run(1);
        core.set_irq(0, false);
        core.run(1'000'000);
        CHECK(!diag.stopped() && core.halted());
        return core.reg(0);
    }
};

const Bytes kPlain =
    hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
const Bytes k128 = hex("2b7e151628aed2a6abf7158809cf4f3c"),
            k192 = hex("8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b");
const Bytes k256 = hex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4");

std::filesystem::path driver_image() {
    const auto image = std::filesystem::path(env_or_skip("VITAEMU_FW_365")) / "fs_dec" / "os0" / "kd" / "ss_mgr.elf";
    if (!std::filesystem::exists(image))
        throw TestSkip("no fs_dec/os0/kd/ss_mgr.elf");
    return image;
}

// SP 800-38A, FIPS 81 and SP 800-67, through the driver's functions
TEST(dmac_driver_ciphers) {
    Driver d(driver_image());
    const auto run = [&](std::uint32_t function, ByteSpan in, std::uint32_t key, std::uint32_t bits, bool chained) {
        d.put(kIn, in);
        std::vector<std::uint32_t> a{kIn, kOut, static_cast<std::uint32_t>(in.size()), key, bits};
        if (chained)
            a.push_back(kIv);
        a.push_back(1);
        CHECK(d.call(function, a) == 0);
        return d.get(kOut, in.size());
    };
    const Bytes counter = hex("fffefdfcfbfaf9f8f7f6f5f4f3f2f1f0");
    const Bytes iv = hex("000102030405060708090a0b0c0d0e0f");
    for (const auto& [key, ctr, cbc] :
         {std::tuple{k128, "874d6191b620e3261bef6864990db6ce", "7649abac8119b246cee98e9b12e9197d"},
          {k192, "1abc932417521ca24f2b0459fe7e6e0b", "4f021db243bc633d7178183a9fa071e8"},
          {k256, "601ec313775789a5b7a7f504bbf3d228", "f58c4c04d6e5f1ba779eabfb5f7bfbd6"}}) {
        const auto bits = static_cast<std::uint32_t>(key.size() * 8);
        d.put(kKey, key);
        // With a counter: 0x82B5DCEF and 0x7D46768C
        d.put(kIv, counter);
        const Bytes out = run(0x82B5DCEF, kPlain, kKey, bits, true);
        CHECK(Bytes(out.begin(), out.begin() + 16) == hex(ctr) &&
              d.get(kIv, 16) == hex("03fffdfcfbfaf9f8f7f6f5f4f3f2f1f0"));
        d.put(kIv, counter);
        CHECK(run(0x7D46768C, out, kKey, bits, true) == kPlain);
        // Chained, and blocks by themselves
        d.put(kIv, iv);
        const Bytes chained = run(0xE6E1AD15, kPlain, kKey, bits, true);
        CHECK(Bytes(chained.begin(), chained.begin() + 16) == hex(cbc) &&
              d.get(kIv, 16) == Bytes(chained.end() - 16, chained.end()));
        d.put(kIv, iv);
        CHECK(run(0x121FA69F, chained, kKey, bits, true) == kPlain);
        CHECK(run(0xC517770D, kPlain, kKey, bits, false) == aes_ecb_encrypt(key, kPlain));
        CHECK(run(0x7C978BE7, aes_ecb_encrypt(key, kPlain), kKey, bits, false) == kPlain);
    }
    // DES takes its keys out of slots only.
    const auto slot = [&](unsigned number, ByteSpan key) {
        for (std::uint32_t at = 0; at < key.size(); at += 4)
            d.keys->write(number * 0x20 + at, 4, rd32(key, at));
    };
    const Bytes text = hex("4e6f77206973207468652074696d6520666f7220616c6c20");
    const Bytes one = hex("e5c7cdde872bf27c43e934008c389c0f683788499a7c05f6");
    slot(0x1C, hex("0123456789abcdef"));
    d.put(kIv, hex("1234567890abcdef"));
    CHECK(run(0x05B38698, text, 0x1C, 64, true) == one && d.get(kIv, 8) == Bytes(one.end() - 8, one.end()));
    d.put(kIv, hex("1234567890abcdef"));
    CHECK(run(0x926BCCF0, one, 0x1C, 64, true) == text);
    slot(0x1D, hex("0123456789abcdef23456789abcdef01456789abcdef0123"));
    const Bytes fox = hex("54686520717566636b2062726f776e20666f78206a756d70");
    const Bytes hidden = hex("a826fd8ce53b855fcce21c8112256fe668d5c05dd9b6b900");
    CHECK(run(0x37DD5CBF, fox, 0x1D, 192, false) == hidden && run(0x8EAFB18A, hidden, 0x1D, 192, false) == fox);
    slot(0x1E, hex("4cf15134a2850dd58a3d10ba80570d38"));
    CHECK(run(0x37DD5CBF, Bytes(8), 0x1E, 128, false) == hex("c7679b9f6b8d7d7a"));
    const std::set<std::uint32_t> all{0x1A1, 0x1A2, 0x2A1, 0x2A2, 0x3A1, 0x3A2, 0x189, 0x18A,
                                      0x289, 0x28A, 0x389, 0x38A, 0x181, 0x182, 0x281, 0x282,
                                      0x381, 0x382, 0x49,  0x4A,  0x241, 0x242, 0x141};
    CHECK(d.commands == all);
}

// FIPS 180, RFC 2202, RFC 4231, RFC 4493 and SP 800-38B
TEST(dmac_driver_hashes) {
    Driver d(driver_image());
    const auto text = [&](std::string_view t) { d.put(kIn, Bytes(t.begin(), t.end())); };
    text("abc");
    CHECK(d.call(0xEB3AF9B5, {kIn, kOut, 3, 0, 1, 0}) == 0 &&
          d.get(kOut, 20) == hex("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK(d.call(0x9641374E, {kIn, kOut, 3, 0, 1, 0x13, 0}) == 0 &&
          d.get(kOut, 32) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    d.put(kKey, Bytes(32));
    d.put(kKey, Bytes(20, 0x0B));
    text("Hi There");
    CHECK(d.call(0x6704D985, {kIn, kOut, 8, kKey, 0, 1, 0}) == 0 &&
          d.get(kOut, 20) == hex("b617318655057264e28bc0b6fb378c8ef146be00"));
    CHECK(d.call(0x79F38554, {kIn, kOut, 8, kKey, 0, 1, 0}) == 0 &&
          d.get(kOut, 32) == hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    for (const auto& [key, mac] : {std::pair{k128, "51f0bebf7e3b9d92fc49741779363cfe"},
                                   {k192, "a1d5df0eed790f794d77589659f39a11"},
                                   {k256, "e1992190549f6ed5696a2c056c315410"}}) {
        const auto bits = static_cast<std::uint32_t>(key.size() * 8);
        d.put(kKey, key);
        d.put(kIn, kPlain);
        for (std::uint32_t at = 0; at < key.size(); at += 4)
            d.keys->write(0x1C * 0x20 + at, 4, rd32(key, at));
        // With its own key, a slot by number, and a slot that the driver has filled; the target of
        // one is not on a line of 32 bytes, which the driver has to mend.
        CHECK(d.call(0x1B14658D, {kIn, kOut, 64, kKey, bits, 0, 1, 0}) == 0 && d.get(kOut, 16) == hex(mac));
        CHECK(d.call(0xEA6ACB6D, {kIn, kOut + 0x104, 64, 0x1C, bits, 0, 1, 0}) == 0 &&
              d.get(kOut + 0x104, 16) == hex(mac));
        CHECK(d.call(0x83B058F5, {kIn, kOut + 0x200, 64, kKey, bits, 0, 0, 1, 0}) == 0 &&
              d.get(kOut + 0x200, 16) == hex(mac));
        // In pieces, with the state in the caller's hands
        d.put(kIv, Bytes(16));
        CHECK(d.call(0x1B14658D, {kIn, kOut + 0x300, 16, kKey, bits, kIv, 1, 0x400}) == 0);
        CHECK(d.call(0x1B14658D, {kIn + 16, kOut + 0x300, 32, kKey, bits, kIv, 1, 0xC00}) == 0 &&
              d.get(kOut + 0x300, 16) == Bytes(16));
        CHECK(d.call(0x1B14658D, {kIn + 48, kOut + 0x300, 16, kKey, bits, kIv, 1, 0x800}) == 0 &&
              d.get(kOut + 0x300, 16) == hex(mac));
        d.put(kOut + 0x300, Bytes(16));
    }
    CHECK(d.call(0x4DD1B2E5, {kOut, 64, 1}) == 0 && d.get(kOut, 64) != Bytes(64));
    CHECK(d.commands.contains(0x04) && d.commands.contains(0x1BB) && d.commands.contains(0x13B) &&
          d.commands.contains(0xDBB) && d.commands.contains(0x3A3) && d.commands.contains(0x3B3));
}

}  // namespace

}  // namespace vitaemu
