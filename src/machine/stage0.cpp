#include "machine/stage0.h"

#include <algorithm>
#include <stdexcept>

namespace vitaemu {

namespace {

constexpr Addr kLoadAddress = 0x40000;
constexpr std::size_t kLoaderSpace = 0x1C000;  // first_loader clears up to 0x5C000

std::size_t count_matches(ByteSpan image, ByteSpan needle, std::size_t& where) {
    std::size_t count = 0;
    auto it = image.begin();
    while ((it = std::search(it, image.end(), needle.begin(), needle.end())) != image.end()) {
        where = static_cast<std::size_t>(it - image.begin());
        count++;
        ++it;
    }
    return count;
}

}  // namespace

MachineKeys machine_keys_from(const KeysPage& page) {
    MachineKeys keys;
    keys.loader = loader_keys_from(page);
    for (std::size_t i = 0; i < page.rom_slot_count(); i++)
        keys.rom_slots.push_back(page.rom_slot(static_cast<std::uint32_t>(0x300 + i)));
    keys.slot_605 = page.slot_605();
    keys.smi_modulus = modulus_big_endian(page.smi_modulus());
    keys.syscon_b = page.keyset(0xB);
    keys.syscon_f = page.keyset(0xF);
    return keys;
}

Bytes modulus_big_endian(ByteSpan m) {
    if (m.size() != 256)
        throw FormatError("an RSA-2048 modulus is 256 bytes");
    const bool forward = (m.front() & 0x80) && (m.back() & 1), backward = (m.back() & 0x80) && (m.front() & 1);
    if (forward == backward)
        throw FormatError("cannot tell which way round an RSA modulus is stored");
    return forward ? Bytes(m.begin(), m.end()) : Bytes(m.rbegin(), m.rend());
}

bool swap_smi_modulus(Bytes& image, ByteSpan from, ByteSpan to) {
    if (from.size() != 256 || to.size() != 256)
        throw std::invalid_argument("an SMI modulus is 256 bytes");
    const Bytes from_reversed(from.rbegin(), from.rend());
    std::size_t at = 0, at_reversed = 0;
    const std::size_t plain = count_matches(image, from, at);
    const std::size_t turned = from_reversed == Bytes(from.begin(), from.end()) ? 0 : count_matches(image, from_reversed, at_reversed);
    if (plain + turned == 0)
        throw FormatError("SCE's SMI modulus was not found in the loader image, so the console's cannot take its place");
    if (plain + turned != 1)
        throw FormatError("SCE's SMI modulus was found " + std::to_string(plain + turned) +
                          " times in the loader image; it must be there exactly once");
    if (plain)
        std::copy(to.begin(), to.end(), image.begin() + at);
    else
        std::copy(to.rbegin(), to.rend(), image.begin() + at_reversed);
    return plain == 0;
}

void machine_stage0(CmepMachine& machine, const Stage0Inputs& in) {
    const LoadedLoader& loader = in.loader;
    const MachineKeys& keys = in.keys;

    // Everything that can be refused is checked before the machine is touched.
    if (loader.body.empty() || loader.body.size() > kLoaderSpace)
        throw FormatError("the loader is " + std::to_string(loader.body.size()) + " bytes; its place holds " +
                          std::to_string(kLoaderSpace));
    if (loader.slot208_set < 0 || loader.slot208_set > 1)
        throw FormatError("the loader does not say which common keys it was made for");
    if (keys.rom_slots.size() > 0x100 || keys.loader.rsa_moduli.size() > 16)
        throw FormatError("more ROM slots or signing keys than the keyring holds");
    for (const Bytes& slot : keys.rom_slots)
        if (slot.size() != Keyring::kSlotSize)
            throw FormatError("a ROM keyring slot is not 32 bytes");
    for (const Bytes& slot : keys.loader.slot_208[loader.slot208_set])
        if (slot.size() != Keyring::kSlotSize)
            throw FormatError("a common keyring slot is not 32 bytes");
    for (const Bytes& modulus : keys.loader.rsa_moduli)
        if (modulus.size() != 256)
            throw FormatError("a signing key modulus is not 256 bytes");
    if (keys.slot_605.size() != Keyring::kSlotSize)
        throw FormatError("keyring slot 0x605 is not 32 bytes");
    for (const auto& [slot, entry] : loader.keyring)
        if (slot >= Keyring::kSlots || !Keyring::initial_flags(slot) || entry.value.size() > Keyring::kSlotSize)
            throw FormatError("the loader's keyring does not fit the keyring");
    // The loader must be the one first_loader's checks passed for this console: its
    // slot 8 is derived from the console's slot 0x206.
    const auto slot8 = loader.keyring.find(8);
    const Bytes own_slot8 = derive_slot8(in.console.slot(0x206), keys.loader);
    if (slot8 == loader.keyring.end() || slot8->second.value.size() != 32 ||
        !std::equal(slot8->second.value.begin(), slot8->second.value.end(), own_slot8.begin()))
        throw FormatError("this loader was not checked for this console");
    const std::vector<std::uint32_t> policy = key_policy_commands(loader.key_policy);
    Bytes image = loader.body;
    if (in.swap_smi_modulus)
        swap_smi_modulus(image, keys.smi_modulus, in.console.smi_key().pub.modulus);

    machine.power_on();
    Keyring& ring = machine.keyring;

    // Fuses and ROM: what the keyring holds before any code runs.
    for (std::uint32_t slot : Console::owned_slots())
        ring.load(slot, in.console.slot(slot));
    for (std::uint32_t i = 0; i < 6; i++)
        ring.load(0x208 + i, keys.loader.slot_208[loader.slot208_set][i]);
    for (std::uint32_t i = 0; i < keys.rom_slots.size(); i++)
        ring.load(0x300 + i, keys.rom_slots[i]);
    // Slot 0x603, which signing keys are allowed, is not published: all of them
    // (STANDINS). Slot 0x604 is not known either and reads as zero.
    Bytes allowed(Keyring::kSlotSize, 0);
    allowed[0] = allowed[1] = 0xFF;
    ring.load(0x603, allowed);
    ring.load(0x604, Bytes(Keyring::kSlotSize, 0));
    ring.load(0x605, keys.slot_605);
    for (std::uint32_t key = 0; key < keys.loader.rsa_moduli.size(); key++)
        for (std::uint32_t part = 0; part < 8; part++)
            ring.load(0x700 + 8 * key + part, ByteSpan(keys.loader.rsa_moduli[key]).subspan(32 * part, 32));

    // What first_loader does, in its order (psp2 security/first_loader/boot.c):
    // the eMMC keys are locked and handed to the engine,
    ring.command(0x1C0F020E);
    ring.command(0x1C0F020F);
    machine.emmc_engine().write(0x08, 4, 0x020E020F);
    machine.emmc_engine().write(0x00, 4, 1);
    // the clocks and the eMMC's controller are brought up,
    Pervasive& pervasive = machine.pervasive();
    pervasive.poke(0x3040, 0x10004);  // Cmep clock: 56 MHz
    pervasive.poke(0x3050, 1);
    pervasive.poke(0x20A0, 1);
    pervasive.poke(0x10A0, 0);
    pervasive.poke(0x0124, 1);
    pervasive.poke(0x1000, 0x0001000F);  // the ARM cores are held in reset
    // the loader's keys are derived, used and locked,
    for (const auto& [slot, entry] : loader.keyring)
        ring.load(slot, entry.value);
    for (std::uint32_t word : loader.protect_commands)
        ring.command(word);
    for (std::uint32_t word : policy)
        ring.command(word);
    for (std::uint32_t word : loader.protect_after_policy)
        ring.command(word);
    // the boot parameters are left in slot 0x501: word 0 is 0 for an ordinary start from
    // the eMMC (1 would mean the external-boot probe failed, and second_loader refuses
    // that), word 7 carries the key revision,
    Bytes params(Keyring::kSlotSize, 0);
    wr32(params, 28, static_cast<std::uint32_t>(loader.key_revision) << 28);
    ring.store(0x501, params, keyflag::cmep_write);
    ring.command(0x08000501);
    // and the loader is in place with the rest of its space cleared.
    image.resize(kLoaderSpace, 0);
    if (!machine.bus.write_block(kLoadAddress, image))
        throw std::logic_error("the Cmep machine has no memory where a loader goes");
    machine.mailbox().set_to_arm(1);
    machine.boot_status().set(5);
    machine.cpu.set_pc(kLoadAddress);
}

}  // namespace vitaemu
