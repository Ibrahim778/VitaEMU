# second_loader

Source: the henkaku wiki page "Second Loader", supplied by the user on 2026-12-21. The
page describes firmware 3.60 from a decompilation; this is a summary of the sequence,
not the listing. 3.65 may differ in detail, so psp2's second_loader source is the
check. Steps the wiki marks as not understood keep a `?`.

second_loader is the loader image first_loader starts on the Cmep. It refuses to boot
when the Ernie version is below `0x80300`. Function addresses on the page are in the
`0x800000` range, which gives its load address.

## Sequence

Status codes are the GPO checkpoint values (decimal in the listing, hex here).

1. Set up the GPIO LEDs, fill a 16-byte buffer with `0xFF`, clear slot 0x516.
2. **eMMC and syscon.** Install a hook, then initialise the eMMC on SDIF0. Commands:
   GO_IDLE_STATE, SEND_OP_COND, SEND_CID, SET_RELATIVE_ADDR, SEND_CSD, SELECT_CARD,
   SEND_EXT_CSD, SET_BLOCKLEN, SWITCH, SWITCH. During SEND_OP_COND the hook brings up
   the syscon: enable it through GPIO, then commands 1 (version), 5 (model info),
   2 (date string) and optionally 0x80. eMMC crypto is set to the slot pair
   0x20E/0x20F: clear-flags `0x1FEF020F` and `0x1FEF020E`, then `0xE0070008 =
   0x020E020F`, `0xE0070000 = 0`, `0xE0070000 = 1`.
3. **Model.** Model info comes from syscon command 5. Its bits 16 to 23 select devkit
   handling (values `0x10`, `0x31`, `0x41`, `0x60`, `0x70`, `0x80`, `0x82`, `0x90`),
   which enables the debug LEDs. Status 0x41. It loops while the syscon version is
   `0x802FF` or lower. Syscon version goes to slot 0x508, model info to slot 0x51B.
   `0xE3100180` is written `0x1030` when the model byte is `0x80` or above, else
   `0x10`. Status 0x43.
4. **Boot type.** Syscon command 0x10: `0xFF14` cold boot, `0xFF80` resume; bit 7 is
   the resume flag. Status 0x44.
5. Reads `0xE0020004`, `0xE0010004` and slot 0x501 (`0xE0062020`), and checks slot
   0x501's protection against them `?`. Status 0x45.
6. **Resume.** DRAM setup `?`. A resume without the TrustZone magic word `0x9E3199B7`
   becomes a cold boot. Cold boot clears the KBL Param at `0x1F000100`; resume restores
   it from `0x4001FD00`. Bit 0 of `0xE0070004` set is fatal (`0x800F0029`, status
   0x52). Status 0x54.
7. **Factory firmware.** Read from idstorage, written to slot 0x50F. A value above
   this loader's own version (`0x03600000` on 3.60) aborts with `0x800F0030`.
   Status 0x55.
8. **Identity.** ConsoleId and OpenPSID from idstorage to slots 0x509 and 0x50D.
   Status 0x5F.
9. Syscon command 0x88E, clock setup. On a cold boot, clear 2 MiB at `0x40000000`
   through the DMAC, in the background. Status 0x56.
10. Syscon command 0x1082 reads NVS at 0x480, and at 0x4A0 into the KBL Param.
    Status 0x4D.
11. **Key derivation.** Derives the SNVS and SKSO slots and sets slot 0x50B (management
    data). Status 0x51. Then pervasive setup and optionally syscon command 0x888.
12. **DIP switches.** Where applicable, syscon command 0x90 at offset 0xE0 (status
    0x57); written to slot 0x510. Slots 0x506 and 0x507 are set from built-in values.
13. **QA flags.** Unless DIP switch bit 0xF0 is set: a syscon-based derivation (status
    0x58), written to slot 0x50A. Status 0x46, then 0x47 and 0x49 around two steps
    that do nothing on 3.60.
14. **Kernel boot loader.** On a cold boot (or a resume with boot type `0x17`),
    `kernel_boot_loader.self` is read from the eMMC and decrypted. Otherwise the ARM
    exception vectors are copied from TrustZone memory at `0x40000000` to `0x1F000000`.
    Status 0x59, then 0x4E.
15. **Version checks.** The loader's version against the SELF's, written to slots 0x50E
    and 0x518 `?` (status 0x4A on failure of the following step, then 0x5E). On a cold
    boot the SELF's version must not be below the factory version, else `0x800F0030`.
    Status 0x5A.
16. **KBL Param** is written from the DIP switches, QA flags, boot type and factory
    version. Status 0x60.
17. Reads the pervasive version, syscon command 0x88E. Status 0x4C. Prepares the ARM
    clocks and reset. Status 0x50.
18. Slot 0x602 is copied to `0xE0020100` and slot 0x601 to `0xE0020120`.
19. Slots are locked and `0xE0020000` is set. On success a status is sent to the ARM
    side and the final status is 0x40. On failure it prints a message, waits a random
    time read from `0xE005003C`, and may send syscon command 0xC0.

After the ARM is started, firmware 0.995 to 3.60 clears flags `0x1C1F` on slots
0x0-0x7F, 0x140-0x17F, 0x200-0x203, 0x206-0x20D, 0x344-0x353, 0x400-0x47F, 0x502-0x57F
and 0x700-0x77F.

## Other facts

- **Coredump key:** 0x20 random bytes go to slot 0x51A; encrypted with AES-128-CBC
  under a built-in key and IV, they are copied to the KBL Param at offset 0x100
  (`0x1F000200`).
- **Version check bypass:** bit 1 of slot 0x50B at offset 4 ignores version
  mismatches. That slot comes from SNVS block 0 (syscon command 0xD2). A version of
  `0xDEADBEEF` also skips the checks.
- **Slot 0x50C, boot type indicator for loader images:** `0x4` corresponds to KBL Param
  boot type indicator `0x1`, `0x20` to `0x10000`, `0x100` to `0x20000`; `0x8` has no
  counterpart and enables extra debug output on some firmwares.

## What runs today

`vitaemu run` executes the 3.65 `second_loader` (with the one replacement stage 0
makes) from stage 0 (`docs/boot/stage0.md`)
for 996 instructions, until its first write to the eMMC's host controller. In order,
the loader:

1. reads a random word from Bigmac, moves the exception vectors (`$cfg`), and has
   Bigmac clear its `.bss`;
2. clocks GPIO and releases it from reset, reads each port's state, and drives port 0
   pin 7 high;
3. commits zeros to keyring slot 0x516;
4. sets the SDIF voltage bit, pulses the Bigmac reset, clocks SDIF 0 and releases it;
5. removes more permissions from the eMMC key slots 0x20E and 0x20F (mask `0x1FEF`),
   tells the eMMC engine which slots to use and restarts it;
6. reads the pervasive revision and writes 6 to the engine's `+0x14`;
7. writes the host controller's software reset register at `0xE0B0002F`.

Step 7 is where the emulator stops: the controller is not built yet.

## What the emulator has to supply for this stage

From the sequence above, second_loader needs, before it finishes:

- the eMMC on SDIF0, with the eMMC crypto block at `0xE0070000`;
- a syscon answering commands 1, 2, 5, 0x10, 0x80, 0x88E, 0x888, 0x90, 0x1082, 0xD0,
  0xD2 and 0xC0, with a version of at least `0x80300` and above `0x802FF`;
- idstorage on the eMMC with the factory firmware (SMI) leaf, ConsoleId and OpenPSID;
- Ernie NVS and SNVS contents, readable through the secure Ernie protocol;
- the keyring slots 0x213, 0x214 and 0x216 that the SNVS, SMI and SKSO keys derive
  from, consistent with that idstorage and SNVS;
- DRAM at `0x40000000`, the scratch buffer at `0x1F000000`, the DMAC, the pervasive
  registers, GPIO, and the registers at `0xE0010004` and `0xE0020000` to `0xE0020120`.

The checkpoint order above is the acceptance trace for milestone 3. Note that it does
not rise monotonically, so "reaches 0x60" means the code 0x60 is seen, followed by the
final 0x40.
