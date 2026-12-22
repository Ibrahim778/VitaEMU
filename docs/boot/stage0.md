# Stage 0

The Cmep's first loader is a ROM inside the SoC. It is in no update, so the emulator
does its work in host code. This is the largest stand-in in the project
(`docs/STANDINS.md`, 1 and 23).

It has two halves:

1. **The checks** (`run_stage0`, `src/boot/`): read `second_loader` from the eMMC
   where the master block says, remove the console's layer, verify the signature and
   the body's HMAC, decrypt the body. A failure names the check. This half existed
   before there was a processor to run anything.
2. **The machine form** (`machine_stage0`, `src/machine/stage0.cpp`): leave the Cmep
   machine as first_loader leaves it when it jumps to the loader.

## What the machine form does

Everything that can be refused is checked first, so a refusal leaves the machine
untouched. That includes a loader that was checked for a different console. Then, from power-on:

| Step | What | Source |
|---|---|---|
| Keyring contents | the console's own slots (0x200-0x207, 0x20E-0x217, 0x600-0x602, 0x606, 0x607) from its directory; 0x208-0x20D (the set this loader was made for), 0x300 on, 0x605 and the signing moduli at 0x700 on from the key file; 0x603 and 0x604 as stand-ins | fuses and ROM |
| eMMC keys | commands `0x1C0F020E`, `0x1C0F020F` (the lock table in `docs/hardware/cmep-keyring.md`, from the wiki, lists only 0x20F; the first loader's source locks both); the engine told which slots (`0x020E020F`) and enabled | first_loader |
| Clocks | Cmep clock 56 MHz, bus clock on, SDIF 0 clocked and out of reset, SDIF voltage bit, ARM held in reset | first_loader |
| Loader keys | slots 8, 0x20 and 0xA-0xF as the checks derived them | first_loader |
| Locks | first_loader's own protect commands, then the image's key policy, then the lock on slot 0xA | first_loader |
| Boot parameters | slot 0x501: word 0 = 0 (an ordinary start from the eMMC: first_loader writes 1 there only when its external-boot probe fails, and second_loader refuses any of bits 0-2), word 7 = key revision << 28; then "write by Cmep" removed from it | first_loader |
| Memory | the loader's code at `0x40000`, zeros up to `0x5C000` | first_loader |
| Hand-over | mailbox word 1, boot status 5, pc `0x40000` | first_loader |

The processor's general registers are zero and its control registers have their reset
values; what the ROM really leaves there is not known, and second_loader sets up what
it needs itself.

## The second load

After second_loader has released the ARM, the ARM resets the Cmep and has it load
`secure_kernel`. first_loader runs again and takes a different path
(`machine_stage0_reload`, the `bootMode & 1` branch of the first loader's source):

| Step | What |
|---|---|
| Which start | slot 0x501 holds a value and can be written again (a Cmep reset gave that back), so this is not the first start since power-on. Bit 0 of its word 0 clear means the first start was the ordinary one from the eMMC; set would select keyring slot 9 for the image's layer, a path that is not modelled and is refused |
| Where from | the ARM's mailbox word (`0xE0000010`): bit 0 must be set; the word with bits 1:0 cleared is the image's address. The real ROM waits for that bit for ever; here its absence is a refusal |
| The image | 0x40 bytes of header are read from guest memory, then as much as the header says (under `0x1BC00` in all). It is checked exactly as on the first start: header limits, the console's layer (slot 8, from the keyring's own slot 0x206), signature, HMAC, body |
| Common keys | the checks run on the host with whichever published set of slots 0x208-0x20D fits the image; the Cmep has only the set in its keyring, so an image made for another set is refused |
| Keys and locks | the eMMC key commands and engine start, the loader's keys, first_loader's protect commands, the image's key policy, the lock on slot 0xA: as on the first start |
| Boot parameters | slot 0x501 keeps its eight words; bit 2 of word 0 is set and the top four bits of word 7 become this image's key revision; then the slot is locked against writing |
| Memory | the kernel's code at `0x40000`, zeros up to `0x5C000`. The posted image is only read |
| Hand-over | mailbox word 1, boot status `0x80000005`, pc `0x40000` |

A refusal (no posted address, an address that is not memory, something there that is
not a loader image, an image for another console) leaves the machine as the reset left
it and names the reason.

### What a Cmep reset is here

`CmepMachine::cmep_reset` is the ARM pulling the Cmep's reset. The processor and its
interrupt controller start again; the keyring's flags return to their power-on values
while its contents stay (and slot 0x501 then reports the "reset since power-on" bit
secure_kernel requires); Bigmac, the big-number unit, the status block, the boot status
word and the Cmep's mailbox word are cleared. Memory, the ARM's mailbox word, the eMMC
key engine and every device outside the Cmep keep their state. Which blocks the real
reset line reaches is not documented; this split is the one both loaders' checks pass
with (`docs/STANDINS.md`, 46).

## The key policy

A loader image carries a block saying which keyring slots the loader may still use.
first_loader turns it into lock commands (`key_policy_commands`): two 32-bit bitmaps
and six byte bitmaps, one bit a slot, where a set bit removes every permission; then
3-byte records, a slot number and one byte naming the permissions that slot keeps.
Slot 0xA, which decrypts the loader's own body, is skipped and locked afterwards.

## The one change to Sony's code

`second_loader` verifies the console's SMI leaf with SCE's public key, and an emulated
console cannot have a leaf SCE signed. So when the loader is placed in memory, SCE's
modulus inside it is replaced by the console's own (stand-in 6). The modulus must be
found exactly once, in either byte order, or the boot is refused; in the 3.65 loader
it is there once, most significant byte first. Nothing else in guest code is altered.
