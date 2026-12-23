# VitaEMU design

Date: 2026-12-21. Status: approved 2026-12-21; milestones 1 to 4 are built.

## Intent

VitaEMU is a hardware-level PS Vita emulator. It runs Sony's own firmware on emulated
chips; it does not reimplement the operating system. The firmware comes from an update
package (PUP), either installed into an eMMC image or booted directly from the PUP.

The target firmware is 3.65. The first host is Windows; the code must not depend on it.

## Goals

- Emulate every processor in the console at instruction level:
  four Cortex-A9 cores, the Toshiba MeP security processor (Cmep, "F00D"), the RL78
  system controller (Ernie), Venezia (eight MeP-c5 cores with IVC2), the SGX543MP4+ GPU,
  and the Allegrex MIPS core used for PSP compatibility.
- Emulate the SoC peripherals the firmware touches, including the PL310 L2 cache
  controller (r3p1-50rel0), GIC, SCU, global timer, SoC timers, pervasive, SDIF/eMMC,
  DMAC, Bigmac, keyring, mailboxes, IFTU and DSI.
- Take a `PSP2UPDAT.PUP` and produce a bootable eMMC image, or boot from the PUP with the
  image built in memory.
- Be deterministic: the same inputs give the same execution, so a run can be bisected.

## Non-goals

- High-level emulation of system calls or modules (that is Vita3K's approach).
- Game compatibility or speed, until the firmware reaches the shell.
- Shipping any Sony code, keys or firmware in this repository.

## Anti-goals

- Patching the guest firmware to get past a check. A missing hardware model is fixed in
  the model. Any stand-in for hardware we cannot run is listed in `docs/STANDINS.md`
  with the reason and what would remove it.
- Guessing register behaviour silently. An unknown register access is logged once with
  the guest PC, and the model says "unimplemented" instead of returning a made-up value.

## Inputs

Present on this machine:

| Input | Location |
|---|---|
| 3.65 TOOL (devkit) PUP, 56 entries | `F:\Vita\sceutils-master\3.65-TOOL\PSP2UPDAT.PUP` |
| Its extraction: `PUP\`, `PUP_dec\`, `SLB2\`, `SLB2_dec\`, `fs\`, `fs_dec\` | same folder |
| 4.00 raw `os0` (16 MiB) and `slb2` (4 MiB) images, with extraction | `F:\Vita\sceutils-master\4.00` |
| sceutils (MIT) and its key files `keys_external.py`, `keys_internal.py`, `keys_proto.py` | `F:\Vita\sceutils-master` |

Both firmwares' SLB2 hold `second_loader` and `secure_kernel` twice: `.enp` and `.enc`.
The `.enc` copies are already decrypted in both extractions (`second_loader.bin`,
`secure_kernel.bin`).

Not found, and treated as absent until told otherwise:

- the 16 KiB first_loader ROM of the Cmep
- the ARM boot ROM
- a keyring / key-slot dump
- idstorage
- a syscon flash image and its non-volatile state

A PUP cannot supply any of these. It also carries only syscon application patches, not
the syscon's resident updater.

## Reference material and how each is used

| Source | Licence | Use |
|---|---|---|
| `shoui520/psp2` | none stated; the author has given permission | Specification of register maps and driver behaviour, and source for first_loader. Its README says it is AI-assisted reconstruction, so each register claim is checked against the running firmware. |
| sceutils (Team Molecule) | MIT | Ported: PUP, SPKG, SELF, SLB2 and eMMC master-block handling |
| `ProximaV/mepulator` | MIT | Vendored and adapted: MeP-c5 core, Bigmac, keyring, bignum |
| mbedTLS | Apache-2.0 | AES, SHA, HMAC, bignum |
| `ProximaV/rl78prox` (rl78emu) | none stated | Read only: behaviour reference for the RL78 core |
| `afaerber/qemu-rl78` | LGPL-2.1+/GPL-2.0 | Read only. It implements seven opcodes; its memory map agrees with rl78emu's |
| `emu-russia/zeliboba` | none stated | Read only: architecture and boot notes for firmware 1.04 |
| Vita3K | GPL-2.0 | Read only |
| henkaku wiki, psdevwiki, ARM and Renesas manuals | | Hardware facts |

"Read only" means no code is copied. Permission from an author would change that.

## Approaches

1. **Fresh core, vendoring mepulator** (chosen). A new C++20 project with one bus and
   scheduler design for all processors. Costs the most code up front, and gives a clean
   licence position and a machine model built for 3.65.
2. **Fork zeliboba.** It already boots 1.04 to the logo. It has no licence, its boot path
   relies on a re-signed loader and patched checks, its MeP tables derive from GPLv3
   binutils, and it has no Venezia, a placeholder GPU and a five-register PL310.
3. **Add a Vita machine to QEMU.** QEMU supplies ARM and MIPS cores. It forces GPL-2.0,
   has no MeP or usable RL78, and its execution model does not suit six processor types
   interleaved a few instructions at a time.

The choice of approach 1 is the author's call; the user has not objected to it.

## Architecture

```
F:\VitaEMU
  CMakeLists.txt
  src/
    common/      types, logging, file and byte helpers
    crypto/      AES, SHA, HMAC wrappers over mbedTLS
    firmware/    keys, PUP, SCE/SPKG/SELF, SLB2, SLSK, eMMC image
    core/        Bus, Device, Scheduler, Cpu interface, IRQ lines, save state
    cpu/mep/     MeP-c5 (+ IVC2 later)      cpu/arm/   Cortex-A9
    cpu/rl78/    RL78                       cpu/mips/  Allegrex (later)
    hw/cmep/     mailbox, keyring, Bigmac, bignum
    hw/soc/      pervasive, GIC, SCU, timers, PL310, SDIF, DMAC, UART, I2C, SPI, GPIO, IFTU, DSI
    hw/emmc/     eMMC card model over the image
    hw/syscon/   Ernie board model around the RL78 core
    hw/venezia/  hw/sgx/  hw/compat/   (later)
    machine/     Vita machine, profiles, boot stage 0
  tools/         vitaemu-fw (firmware tool), vitaemu (emulator)
  tests/
  third_party/   mepulator, fetched mbedTLS and zlib
  docs/
```

**Bus.** Each processor domain (ARM, Cmep, RL78, Venezia, Allegrex) has its own address
space. RAM regions can be mapped into more than one space, so shared memory is shared
storage. MMIO goes to `Device` objects with 8/16/32-bit read and write.

**Scheduler.** One virtual clock in picoseconds. Each CPU runs a short slice of
instructions and advances its own time by its cycle count; the scheduler always runs the
CPU furthest behind, and fires timed device events in order. Slice length is a per-CPU
setting, with one instruction as the lower bound for the ARM cores, since zeliboba found
that coarser interleaving broke the boot loader's core barrier. No wall-clock time
enters the machine.

**CPU cores.** Interpreters first, behind one `Cpu` interface (`run(slice)`, IRQ lines,
register access for the debugger). A recompiler is a later option for the ARM cores.

- MeP: mepulator's core, changed to use the shared bus, report cycles, and drop its
  globals and high-level SWI fallback.
- ARM: ARMv7-A, Thumb-2, VFPv3, NEON, MMU, TrustZone, written against the ARM ARM.
- RL78: written against the Renesas manual and psp2 `NGP/ernie`; tested for agreement
  with rl78emu's behaviour and qemu-rl78's memory map.

**Keys.** Read at run time from a key directory the user names (`--keys`, default from
`VITAEMU_KEYS`). The loader parses the sceutils `keys_*.py` format directly. No key
bytes appear in the source tree, the documentation or logs.

**Firmware pipeline.**

```
PUP ("SCEUF", 0x80 header, 0x20-byte entry table)
 -> entries: plain files, and SPKG packages (SCE header v3, type 3)
 -> SPKG: metadata AES-CBC with the SPKG key, then per-segment AES-128-CTR, optional deflate
 -> payloads joined by part index: os0, vs0, sa0, boot_slb2, syscon/touch/motion/cp patches
 -> SLB2: second_loader.enp/.enc, secure_kernel.enp/.enc, kernel_boot_loader.self,
          kprx_auth_sm.self, prog_rvk.srvk
 -> eMMC image: SCE master block + partitions
```

The emulator's storage backend takes either an image file or a PUP. From a PUP it builds
the image in memory and keeps guest writes in an overlay file.

**eMMC layout.** The master block follows psp2 `mbr.h`: magic, version 3, loader start
and count at 0x30, boot-bank LBAs, sixteen 17-byte partition entries at 0x50, signature
0xAA55. first_loader reads block 0, takes the loader's first block and count from it,
and loads the loader from there. Partition offsets and sizes for 3.65 are still to be
taken from psp2 `update_mgr` and checked against a real layout.

## Boot chain and stand-ins

Sequence, from the henkaku wiki's Boot Sequence page (as edited 2026-12-19):

1. **Syscon** powers up, sets up the boot context buffer, and turns on the SoC, which
   starts the Cmep.
2. **first_loader** (Cmep ROM) reads `second_loader.enp` from the eMMC SLB2 partition, or
   from an SD card if the SD-boot challenge passes. It removes two layers of
   encryption: the per-console personalisation layer added when the system software
   was installed, then the factory layer.
3. **second_loader** initialises DRAM, decrypts `kernel_boot_loader.self` from SLB2 into
   DRAM, writes the ARM exception vector and boot context into the 32 KiB scratch
   buffer (mapped at ARM address 0), loads `kprx_auth_sm.self` and `prog_rvk.srvk`, and
   resets the Cmep with a pointer to `secure_kernel.enp`.
4. **secure_kernel** is decrypted the same two-layer way. It then tells Syscon to reset
   the ARM CPU at address 0.
5. **Secure kernel boot loader** (ARM) unpacks the TrustZone kernel, sets VBAR and MVBAR,
   unpacks the non-secure boot loader and enters it.
6. **Non-secure kernel boot loader** sets up the eMMC again and starts
   `os0:psp2bootconfig.skprx`, which loads the core kernel modules.
7. **SceSysStateMgr** reads the system configuration script and starts the shell, safe
   mode, the updater or diagnostics.

So `.enp` is the personalised image a console boots from, and `.enc` is the same image
with only the factory layer, as shipped before personalisation. second_loader opening
`secure_kernel.enp` is therefore the normal path. The ARM side has no boot ROM to stand
in for: the ARM cores start at address 0 in the scratch buffer, on a vector
second_loader wrote.

psp2 `security/first_loader/boot.c` gives the mechanics: boot-mode bit 0x20 reads the
loader from the eMMC through block 0 of the master block and uses key slot 8 (derived
through slot 0x206); bit 0x40 reads from SD; bit 0x01 takes an image from an address
posted at `0xE0000010`; the non-eMMC modes use slot 9 (through slot 0x207).

**Boot progress codes.** Each loader writes a checkpoint code to the GPO register
(`0xE20A0008` sets bits, `0xE20A000C` clears them). second_loader's codes start at 0x40
(0x60: SceKblParam written, device clocks starting), the secure boot loader's at 0x81
(0x83: serial console ready, boot message printed), the non-secure one's at 0xA1 (0xA9:
kernel pre-init done, first external load next). The machine logs every code, and the
milestones below use them as acceptance checkpoints. The code table on the wiki is
partly from firmware 0.931 and marked uncertain in places, so a code that differs on
3.65 is checked against psp2's second_loader before it is treated as a failure.

**The emulated console is a console.** It has its own identity: its own keyring
contents, idstorage and syscon state, generated once and kept beside the eMMC image.
Installing firmware personalises `.enc` into `.enp` with that console's key, as a real
installation does, so the guest boots the `.enp` path unmodified. The wiki's SLSK page
confirms this: first_loader leaves key slot 8 usable for encryption so that the Update
Manager secure module can add the layer during an update.

**Loader image (SLSK) layout, firmware 0.940 to 3.74** (wiki, SLSK page; the offsets
match what was measured on the 3.65 and 4.00 images):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | magic `0x64B2C8E5` |
| 0x04 | 4 | header size, the offset of the body (0x2C0) |
| 0x08 | 4 | version string size (0x10) |
| 0x0C | 4 | dynamic key revoke block size (0) |
| 0x10 | 4 | body size; first_loader accepts at most 0x1C000 |
| 0x14 | 2 | encryption key revision, 0 to 5 |
| 0x16 | 2 | signature public key revision, 0 to 15 |
| 0x20 | 0x20 | SHA-256 of the decrypted body |
| 0x40 | 0x10 | version string, ASCII |
| 0x50 | 0x90 | static key revoke block |
| 0xE0 | 0xC0 | metadata: six 0x20-byte seeds |
| 0x1A0 | 0x20 | HMAC-SHA256 of the encrypted body |
| 0x1C0 | 0x100 | RSA signature of header, metadata and HMAC |
| 0x2C0 | body size | body |
| after body | to a 0x200 multiple | not personalised, not used |

The personalisation layer is AES-128-CBC over `body size + 0x1E0` bytes from 0xE0:
metadata, HMAC, signature and body.

**What first_loader does with an image** (wiki; stage 0 has to leave the same state):

1. Remove the personalisation layer. The key is derived through slot 0x206 normally, or
   through 0x207 with another seed in the debug mode. Then lock slots 9, 0x206 and
   0x207, and leave slot 8 able to encrypt only.
2. Derive a key from slot 0x344 into slot 0x20 and compute HMAC-SHA256 over the header
   up to the signature (0x00 to 0x1C0).
3. Read the two-byte mask of allowed RSA keys from slot 0x603. Zero selects a built-in
   modulus; otherwise the image's signature key revision must be allowed and the
   modulus comes from the slots at 0x700. Check the signature's padding and compare its
   content with the HMAC of step 2. Then protect slots 0x700 to 0x77F.
4. From slot `0x208 + encryption key revision` and the first metadata seed, derive the
   body key into slot 0xA; derive five more from the other seeds into slots 0xB to 0xF.
   Protect slots 0x208 to 0x20D.
5. Decrypt the stored HMAC with slot 0xA, compute HMAC-SHA256 of the encrypted body
   with slot 0x20, compare, and protect slot 0x20.
6. Protect the slots the static key revoke block names.
7. Decrypt the body with slot 0xA and a fixed IV, then protect slot 0xA.
8. Clear the `0x1C000 - body size` bytes after the body through the DMAC, and clear the
   DMAC registers.

psp2 `security/first_loader/boot.c` (`processSecondLoader` and the functions it calls)
agrees with the wiki and adds the mechanics. Seed and IV values are constants in that
file; they are not copied here.

- Header check: `version string size + revoke block size + 0x2B0` must equal the header
  size; body size plus header size must be below 0x1BC00; key revision below 6;
  signature key revision below 16.
- Slot 8 is always derived: Bigmac mode 0x301 with key slot 0x206 over a built-in seed.
  With boot-mode bit 0x20 (eMMC) the layer is removed with slot 8 and a built-in IV
  (Bigmac mode 0x10A, AES-CBC decrypt to memory). Otherwise slot 9 is derived the same
  way from slot 0x207 with its own seed, and used with its own IV.
- Locks after that: slot 8 with mask `0x1C1E` (encrypt stays allowed), slots 9, 0x206
  and 0x207 with `0x1C1F`. This settles the disagreement noted in
  `docs/hardware/cmep-keyring.md` in favour of the SLSK page.
- Slot 0x20 comes from mode 0x301 with slot 0x344 over a built-in seed; slot 0x344 is
  then locked (`0x1C1F`). The HMAC (mode 0x33) covers `header size - 0x100` bytes.
- The key mask is read at `0xE0064060` (slot 0x603). Each RSA key occupies eight slots:
  key `n` is at `0xE0066000 + n * 0x100`. The signature is at 0xE0 into the
  personalised region and is PKCS#1 v1.5: `00 01`, `FF` up to offset 0xCD, `00`, a
  digest prefix, then the 32-byte HMAC at 0xE0. Then all of 0x700 to 0x77F lose read
  permission (`0x1000`).
- Slot 0xA comes from Bigmac mode 0x30A (decrypt into a slot) on the first seed with
  slot `0x208 + revision` and an IV chosen by the revision; slots 0xB to 0xF the same
  way from the other five seeds, each with its own IV. Slots 0x208 to 0x20D are then
  locked. The stored HMAC is decrypted with slot 0xA and another IV.
- The revoke block is a set of bit masks, one per slot bank (0x000, 0x100, ... 0x700),
  each named slot being cleared with `0x1C1F` (slot 0xA is skipped). The dynamic block
  is a list of three-byte records, slot and permission byte, ending at slot `0xFFFF`.
- The body is decrypted with slot 0xA and a built-in IV to the load address, slot 0xA
  is locked, the rest of the 0x1C000 area is cleared (mode 0x0C), and the key revision
  is passed on as the boot argument.

The wiki does not confirm that first_loader compares the body with the digest at 0x20,
and psp2's first_loader does not do it.
`vitaemu-fw` does compare it, to pick the right key; that is the tool's own check.
The key sceutils uses for `.enc` bodies must be the slot 0xA value for these images'
first seed; that is an inference from it working, not something either source states.

Stand-ins planned, each recorded in `docs/STANDINS.md`:

1. **first_loader.** With no ROM dump, boot stage 0 does first_loader's job in host
   code: read the loader named by block 0 of the eMMC, remove both layers, place it,
   and leave the keyring and control-block state first_loader leaves. It handles the
   first load and the reset into secure_kernel. Removed by a ROM dump, or by building
   psp2's first_loader, which needs the MeP GCC 4.5 toolchain (not installed here;
   psp2 builds it under WSL).
2. **Keyring contents.** Slots a real console holds in fuses are filled from the key
   file where the values are public, and from the generated console identity
   otherwise. A slot with no known value is left empty and reported on access.
3. **idstorage and syscon state.** Generated for the emulated console, reported as such.
4. **Syscon, until milestone 5.** A host model answers the commands the loaders send,
   and performs the power-on and ARM-reset steps. Replaced by the RL78 core running
   Ernie firmware.

## Machine profile

The PUP on hand is the devkit (TOOL) build. Profiles select the board: `dev` (devkit,
with the communication processor), `retail-oled`, `retail-lcd`, `dolce`. Where the
firmware reads product and hardware type has to be traced before `dev` is fixed. The
4.00 images boot under the same `dev` profile and are the fallback when 3.65 stalls on
something its debug build prints more about.

## Milestones

| # | Result | Acceptance |
|---|---|---|
| 1 | `vitaemu-fw`: unpack and decrypt a PUP, unpack SLB2, decrypt the `.enc` loaders | Output byte-identical to `3.65-TOOL\PUP_dec\*.bin`, `SLB2\*` and `SLB2_dec\{second_loader,secure_kernel}.bin`; the 4.00 `slb2` image unpacks to the same files as its extraction |
| 2 | Console identity, eMMC image from a PUP with `.enc` personalised to `.enp`, and direct-from-PUP storage | sceutils `emmc_extract.py` parses the image and returns the partitions that went in; stage 0 turns the stored `.enp` back into the bytes of `second_loader.bin` |
| 3 | Core, MeP, Cmep devices, eMMC, host syscon model: second_loader then secure_kernel run from stage 0 | GPO reaches 0x60, the Cmep resets into secure_kernel, and secure_kernel requests the ARM reset, with no patched guest code |
| 4 | ARM cores, GIC, SCU, timers, PL310, pervasive, UART | GPO reaches 0x83 with the boot message on the emulated UART, then 0xA9. Done 2026-12-22 |
| 5 | 78K0R core (the RL78's predecessor, which our board has) and Ernie board | Syscon firmware answers the SoC's command channel itself |
| 6 | SDIF, DMAC, IFTU, DSI, display window | Boot logo on screen. SDIF for the eMMC is done (2026-12-22): the ARM reads os0 and the kernel's 13 core modules start |
| 7 | Kernel to shell | LiveArea, software-rendered until the GPU exists |
| 8+ | Venezia, SGX543, Allegrex, devkit CP | One design each |

Milestones 4 and later each get their own design before work starts.

## Build

C++20, CMake, MSVC from Visual Studio 2022, x64. The CMake on PATH belongs to Strawberry
Perl, so builds use the Visual Studio generator or its developer shell. Tests run under
CTest. Tests that need firmware read `VITAEMU_FW_365` and `VITAEMU_FW_400` and skip
when unset, so the suite passes on a machine with no Sony files.

## Left to the builder

- The exact `Device` and `Cpu` interfaces, within the rules above.
- Test framework choice.
- Whether zlib or miniz inflates SPKG segments.

## Open questions

0. Settled by the SLSK page: installation adds the personalisation layer to `.enc`
   through slot 8, and the layer covers exactly the region measured (0xE0 for
   `body size + 0x1E0`). Still open:
   - The slot 8 derivation is now known (above), and the Bigmac page decodes the modes:
     slot 8 is the AES-256-ECB encryption of a 32-byte seed under slot 0x206, and the
     layer is AES-128-CBC with the first 16 bytes. See `docs/hardware/bigmac.md`.
   - What the `.enp` files inside the 3.65 PUP are keyed with, since no console was
     involved. The wiki says SPKGs carry the non-personalised form, so these may be
     keyed for the slot 0x207 path; that is a guess.
   - The 4.00 `.enp`, from a device, also differs from `.enc` in the 0x210 bytes after
     the body. The wiki calls that area unused random padding, so it is not expected to
     matter.
   - The values of the common slots. The psdevwiki "Keys" page (supplied 2026-12-21)
     publishes 0x208 to 0x20D (two sets, "type 2" and "type 3"), the whole 0x300 ROM
     block including 0x344, 0x605, and the 0x700 RSA keys; 0x603 is not on it. The
     values stay out of this repository: see `docs/boot/key-material.md`.
   - **second_loader verifies the SMI leaf's RSA signature** (psp2
     `second_loader/slb2.c`, `idStorageVerifyAndDecryptSmiLeaf`) and stops the boot
     when it fails. A generated idstorage cannot carry a valid signature, so a
     self-made console identity cannot pass second_loader unmodified. This decides
     the shape of milestone 2: see the approaches put to the user.
   - second_loader does not use Bigmac slots 0xB to 0xF; the `0x0b` and `0x0f` in its
     handshake code are syscon keyset numbers.
1. Are any of the absent inputs available: first_loader ROM, keyring dump, idstorage,
   syscon flash?
2. The wiki pages First Loader, Second Loader, KBL Param, Kernel Boot Loader, SLB2 and
   Cmep Key Ring Base cannot be fetched from here (the wiki blocks automated readers).
   Supplied so far: Boot Sequence, SLSK, Cmep Key Ring Base, First Loader (a stub),
   Bigmac, Second Loader, DMAC, Ernie, Ernie Secure, IdStorage, Secure Kernel and KBL
   Param. They are condensed under `docs/hardware/` (`cmep-keyring.md`, `bigmac.md`,
   `dmac.md`, `ernie.md`) and `docs/boot/` (`second-loader.md`, `secure-kernel.md`,
   `kbl-param.md`, `idstorage.md`). Still wanted, for milestone 4: SLB2, Kernel Boot
   Loader, and the eMMC/SDIF and pervasive pages.
3. Devkit profile first, or retail? A retail 3.65 PUP is not among the files.
4. Which licence should VitaEMU carry?
5. PUP package type 8 is named "syscon" in one sceutils table and "pervasive" in
   another. Which is right?
6. Speed: settled 2026-12-21. VitaEMU keeps its own framework. MeP, RL78 and Venezia
   are own interpreters (those chips are slow or mostly idle). The ARM cores, and later
   the MIPS core, use QEMU's translator behind the `Cpu` interface, with one host thread
   per ARM core as our own work; this brings GPL-2.0. Making the whole emulator a QEMU
   machine was rejected because QEMU cannot mix CPU architectures in one machine (late
   2026: one program can hold several architectures, but a run uses one).
