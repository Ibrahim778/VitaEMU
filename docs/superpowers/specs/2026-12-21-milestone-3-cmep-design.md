# Milestone 3: the security processor runs Sony's loaders

Date: 2026-12-21. Status: approved 2026-12-21.
Parent: [VitaEMU design](2026-12-21-vitaemu-design.md). Research this rests on (not in
the repository): `.superpowers/research/m3-second-loader-hardware.md` and
`.superpowers/research/m3-secure-kernel-mepulator.md`. They hold the register tables,
command lists and file:line evidence; this document does not repeat them.

## Intent

Run Sony's 3.65 `second_loader`, then `secure_kernel`, unmodified, on an emulated MeP
core with emulated devices. This is the first guest code VitaEMU executes. It proves the
core, the security processor's devices, the eMMC model and the console data are right
before the ARM side exists, and it is the first real test of the SMI stand-in.

## Goals

1. A machine framework: address spaces, devices, a virtual clock, a `Cpu` interface.
2. A MeP-c5 core that the real loaders run on.
3. The devices `second_loader` and `secure_kernel` touch, behaving as the code expects.
4. A host model of the syscon that passes the loaders' encrypted handshakes.
5. A generated console whose idstorage and syscon storage pass the loader's checks.
6. `second_loader` reaches success; `secure_kernel` boots to idle and answers a request.
7. Tooling that makes a stalled boot explain itself.

## Non-goals

- ARM cores, the kernel boot loader executing, anything after `secure_kernel` idles.
- The RL78 core and real syscon firmware (milestone 5).
- Warm boot and resume, the SD boot path, the debug-mode loader paths.
- Speed. The interpreter must be correct and inspectable; it is far faster than the
  real chip regardless.
- Bigmac functions and syscon commands these two programs never use.

## Anti-goals

- **No guest patching**, except the one recorded SMI modulus swap (STANDINS 6).
- **No device that answers "whatever makes the loader continue"** without a model
  behind it. A register whose meaning is unknown is implemented as the narrowest
  behaviour the code needs and listed in `docs/STANDINS.md` as unknown.
- **No key bytes in traces, logs, test output or the repository.**
- **No silent tolerance:** an unmapped access or unknown instruction stops the run and
  says where. A boot that "gets further" by ignoring something is a failure.

## Decisions already made

- Own framework and interpreter for the MeP (2026-12-21, "B"); QEMU's translator is for
  ARM in milestone 4.
- Milestone 3 ends with `secure_kernel` idle, started by a test script standing in for
  the ARM side (2026-12-21, "A"). `second_loader` does not start `secure_kernel`: it
  copies the image to shared memory, releases the ARM reset and sleeps. The parent
  design's acceptance line ("GPO reaches 0x60, the Cmep resets into secure_kernel") was
  written before that was known and is replaced by the stages below.

## Approaches

**MeP core.** (1) A fresh core with mepulator's instruction table ported in: chosen.
The table (`insn.in`, 140 encodings, MIT) is the reusable part; its bodies depend on a
handful of helpers. (2) Adapting mepulator whole: rejected, since about two thirds of
its core file is debugger, formatting and host-side shortcuts, it has three defects in
interrupt and repeat handling, and its devices do not match 3.65. (3) Writing from the
MeP documentation alone: rejected as slower with no gain; the documentation is still the
judge where the table is in doubt.

**Console data.** `second_loader` verifies idstorage leaves and syscon storage sectors
under keys derived from per-console slots and constants inside its own image. (1) Build
valid data at install time from the console's slots and those constants: chosen.
(2) Patch the checks out: against the rules. (3) Require a real console dump: would
abandon the generated console the user chose in milestone 2.

**Syscon.** A host model at the SPI boundary, as the parent design says, replaced by the
RL78 core in milestone 5.

## Architecture

New code, in the parent design's layout:

```
src/core/      bus, device, scheduler, cpu interface, diagnostics
src/cpu/mep/   decoder table, interpreter, control bus, interrupt controller, timer
src/hw/cmep/   mailbox, reset/status block, keyring, bigmac, bignum
src/hw/soc/    pervasive, gpio, spi, uart, sdif, ddrc, emmc crypto engine
src/hw/emmc/   card model over a BlockDevice
src/hw/syscon/ host syscon model
src/machine/   Cmep machine assembly, stage 0 (machine form), ARM stand-in script
tools/vitaemu/ run command
```

### Core

- **Bus.** One per address space. RAM regions (which may appear at several addresses,
  and later in several spaces) and `Device` objects with 8, 16 and 32-bit read and
  write at an offset. Devices do DMA through the bus. An access to an unmapped address
  is reported to diagnostics and stops the run; it does not return a default.
- **Scheduler.** One virtual clock in picoseconds and an ordered queue of timed events.
  With one CPU in this milestone it runs the CPU until the next event or the end of its
  slice. Devices complete instantly unless the guest can observe otherwise (see
  Timing). No host time enters the machine.
- **Cpu interface.** `run(budget)` returns the cycles used and why it stopped (budget,
  sleep, diagnostic stop); interrupt lines; reset; register access for tools.
- **Diagnostics.** One sink for: unmapped access, unknown instruction, guest-reported
  failure, and the stuck-wait detector. Each stop names the program counter, the
  address and the last few MMIO accesses. Tracing (MMIO, UART text, mailbox, eMMC
  commands, syscon packets) is opt-in per channel.
  - **Masking.** Values at the keyring data port and slot read-out, Bigmac key and IV
    registers, bignum operands, and syscon and eMMC payload bytes are shown as their
    length only. There is no option to unmask in this milestone. Memory and register
    dumps are available to tests through the API but are never printed by the tool.
  - **Stuck wait.** Most guest waits have no timeout. If the core executes a set number
    of instructions (default 50 million) with every MMIO access in that window being a
    read of the same one or two addresses, the run stops and names them.

### MeP core

- Little-endian, MeP-c5 core options as the loaders use them: base set, `repeat` and
  `erepeat`, `ei`/`di`, `reti`, `swi`, `sleep`, `syncm`, `ldc`/`stc`, `ldcb`/`stcb`.
  The optional groups in the ported table (bit operations, multiply, divide, saturation,
  clip, min/max, leading zero) are kept, since the applets `secure_kernel` loads later
  may use them; coprocessor instructions are absent and raise the reserved-instruction
  exception.
- Decoding: a lookup built once from the table, not a linear scan per instruction.
- Exceptions and interrupts as hardware: reserved instruction and zero divide raise
  their exceptions at their vectors; hardware interrupts use the priority and mask
  rules of the control-bus interrupt controller; `$epc`, `$npc`, `$exc`, `$psw`
  handling per the MeP documentation.
- The three mepulator defects are fixed: the active interrupt number stays readable in
  control-bus register 0 until the handler clears it; `repeat` state lives only in
  `$rpb`, `$rpe`, `$rpc`, so a saved and restored context resumes its loop; the
  behaviour of a taken branch in the repeat tail follows the documentation.
- Two points are settled against the MeP documentation or the binutils CPU description
  before the table is trusted: `fsft`, and the repeat-tail branch.
- `$cfg` bit 4 selects where vectors live; reset state is whatever stage 0 sets.
  `$ccfg` reports no cache, so the loaders skip their cache setup. That is a stand-in
  (the real value is not known) and is recorded.
- Control bus: interrupt controller registers 0 and 2 to 7; timer 0x400 to 0x405.
- Cycles: one per instruction, a recorded simplification. The core's clock rate follows
  the pervasive `cmepClock` setting (56 or 111 MHz), which is what the loaders' own
  delay calibration assumes.
- `sleep` stops the core until an enabled interrupt is pending. With none possible the
  machine reports "idle" rather than spinning.

### Memory map (Cmep space)

| Range | What |
|---|---|
| 0x00040000-0x0005FFFF and 0x00800000-0x0081FFFF | SRAM, one storage, two addresses |
| 0x00310000 region | cache tag RAM; mapped as RAM, unused while `$ccfg` reports no cache |
| 0x1F000000-0x1F007FFF, 0x1F840000-0x1F85FFFF | secure SRAM |
| 0x40000000 + DRAM size | DRAM (size from the machine profile; `dev` and retail both 512 MiB) |
| 0xE0000000 and up | devices, per the research tables |

The boot ROM region is not mapped. Nothing in the two loaders reads it; an access stops
the run.

### Devices

Each is built to the research tables, with the behaviour named here. "Storage" means
reads return the last write.

| Device | Behaviour |
|---|---|
| Mailbox | Cmep-to-ARM and ARM-to-Cmep words. Writing ones to an ARM-to-Cmep word clears those bits; a non-zero ARM-to-Cmep word 0 raises interrupt 8. The ARM stand-in is its other side. |
| Reset/status block (0xE0010000, 0xE0020000) | Boot-state values the loaders test; bignum done flag; the access-control words they write are stored and reported, not enforced. |
| Keyring | 0x800 slots of 32 bytes, with the flag bits of `docs/hardware/cmep-keyring.md`. Data port latches eight words; writing the slot number commits. A protection command clears flag bits and can never set them; the status port returns the slot's flags. **Enforced:** a slot without "read by Cmep" reads as zero through the read-out window, one without "write by Cmep" ignores commits, and Bigmac refuses a slot that lacks the flag for the operation. See "Keyring across resets" below. |
| Bigmac | Two channels: source, destination, length, function, key slot, IV pointer, trigger, status, fill value, RNG. Functions the loaders use: memset, memcpy, AES-128/256 ECB and CBC both directions, AES-CMAC, SHA-256, HMAC-SHA256 with chunking, key derivation into a slot, with key from a slot or the external key registers. Results are real (mbedTLS). An unknown function code stops the run. RNG draws from the machine's seeded generator, so runs are reproducible. |
| Bignum | Modular exponentiation with the exact handshake the loaders use: operands, control write, exponent words fed one at a time on request, result and word count. |
| Pervasive | Reset, gate, clock and misc registers as storage with the specific live behaviours the tables list (revision word, bus idle handshake, VID read-backs). Writing the ARM reset register is reported as an event. Unlisted offsets in the block stop the run. |
| GPIO 0 and 1 | Direction, set, clear, read-back, interrupt mode and latched status. Pin 3 and pin 4 of GPIO 0 are the syscon handshake lines. Writes to the port the loaders use for progress codes are reported as events. |
| SPI 0 | FIFOs and counts; a transfer is handed to the syscon model when the guest raises its request line. |
| UART | Enough of the register set for the loaders' init and transmit; output is collected as text and reported. |
| SDIF 0 | SD host controller register set: command, argument, response, block size and count, PIO buffer, clock and power, normal and error status with write-one-to-clear, ADMA2 descriptor walk through the bus. |
| eMMC card | State machine for CMD0, 1, 2, 3, 6, 7, 8, 9, 12, 13, 16, 17, 18, 23; CID, CSD and EXT_CSD generated for the device's size; sector-addressed reads from a `BlockDevice`. Writes are not needed by the loaders and are refused loudly. |
| eMMC crypto engine (0xE0070000) | Registers stored; data passes through unchanged. Stand-in: whether the real engine transforms data is unknown (STANDINS 9 is updated to say so). |
| DDR controller | Register read-back, the channel state commands and status nibbles, and mode-register reads returning a part that matches the profile's DRAM. |

### Keyring across resets

The sources fix this much: flags only ever clear until a reset; `second_loader` clears
read and write on slots 0x502 to 0x57F before it exits; after the Cmep reset
`secure_kernel` requires those same slots to report read and write allowed
(`0x18000003`) and still reads the values `second_loader` stored in them; and slot 0x501
must report `0x10000003` to `second_loader` but `0x10000007` to `secure_kernel`. The
model that satisfies all of it:

- **Power-on:** every slot gets its initial contents (fuse and ROM slots from the key
  files and the console, the rest zero) and its initial flags, a fixed table by slot
  range built from `cmep-keyring.md`.
- **Cmep reset:** every slot's flags return to the initial table. Contents are kept.
- **Stage 0 runs after either**, and applies first_loader's commands again each time,
  which is what removes "write by Cmep" from slot 0x501.
- **Flag bit 2** is modelled for slot 0x501 only: clear after power-on, set once the
  Cmep has been reset since power-on. Its real meaning is unknown; this is the
  narrowest behaviour both loaders accept, and it is listed in `docs/STANDINS.md` as
  unknown. If the 3.65 binaries show a use that contradicts it, the model changes.

Whether a real Cmep reset also clears the working slots below 0x200 is not known.
Stage 0 rewrites the ones the next stage uses, so the model keeps them.

### Syscon host model

Speaks the packet format on SPI 0 with the two handshake lines, including the two-phase
"send, poll, resend" pattern and the busy and retry bits.

- Commands: every command code in the research table (19 codes, and the 0x0000 status poll). Version, hardware info and build string come
  from the machine profile. Any other command is answered with the syscon's "unknown
  command" result and reported.
- Handshakes 0x0B and 0x0F: implemented with the handshake keysets from the user's Keys
  page (`KeysPage::keyset`), real random challenges from the seeded generator, and the
  session key the protocol defines.
- SNVS reads (0xD2): the encrypted request and reply envelope under the session key.
  The sector bytes inside are served from the console's `nvs.bin` as stored.
- NVS reads: from `nvs.bin`. Scratchpad reads: from `scratchpad.bin` (new, below).
- Power-off is reported as an event and ends the run.

### Console data (changes to milestone 2 code)

`second_loader` stops the boot unless these verify. They are built in
`adopt_firmware`, which has the firmware in hand:

- **Idstorage leaves 0x46 and 0x47** (and 0x44, which uses the same scheme): each read
  takes a 256-byte section; its first 0xD8 bytes are covered by an AES-CMAC under the
  console's slot 0x212, and the 16-byte MAC is stored at 0xD8 encrypted under slot 0,
  which the loader derives from slot 0x204 and a constant in its image. Only the MAC is
  encrypted. Contents: a generated PsCode for the profile and a random OpenPSID; fields
  the loader does not read are zero.
- **SNVS sectors 0 and 1** in `nvs.bin`, in their stored (encrypted) form: sector 0
  with its management fields and CMAC, sector 1 with the installed version in the
  active bank's slot. Keys as the loader derives them from slot 0x216.
- **NVS bytes 0x480, 0x481, 0x4A0**: set to the values that select the plain retail-like
  path (QA token check disabled, UART power not requested), each justified from
  `qaf.c` and `uart_debug.c` in a comment and in `docs/boot/idstorage.md`'s sibling
  note for the syscon storage.

The derivation constants are inside `second_loader`'s image. They are read from the
decrypted image at run time, at offsets held in a table keyed by the SHA-256 of the
decrypted body. The table holds offsets and lengths only. An image whose hash is not in
the table is refused with a message naming the hash. The offsets for 3.65 TOOL are found
once by a development script that compares psp2's source arrays with the binary and
prints offsets only; the script lives outside the repository. Where the Keys page has
the same value under a stable heading, the builder may read it from there instead and
say so in `key-material.md`.

- **`scratchpad.bin`**, new: the syscon's 0x100-byte scratchpad, a separate store from
  NVS on the real chip. All zero, which on the `dev` profile reads as every DIP switch
  off and leaves the standard 512 MiB memory mode.

The constants the offsets table must cover: the seed for the slot 0x204 derivation, and
the SNVS key seeds with their IV (the primary set; the fallback set applies only to
firmware older than this project targets). The handshake keysets come from the Keys
page.

Bigmac's slot-derivation function (code `0x10000001`: a master slot's key applied to a
seed, result written to a slave slot) is not fully documented. It is implemented from
the master and slave rules in `docs/hardware/cmep-keyring.md` and the loader's use of
it, and the builder adds what was chosen to `docs/hardware/bigmac.md`. The install-time builder and the device share that
implementation, so a generated console is self-consistent even if a detail is wrong; an
imported console would expose it. Recorded in `docs/STANDINS.md`.

**Layouts still to be written down.** The research gives the checks but not every
field offset. Before the stage 1 plan is written, its author reads the following in
psp2 and records the layouts (no constants) in `docs/boot/idstorage.md` and a new
`docs/boot/snvs.md`: the leaf-section readers and PsCode formatter in
`second_loader/slb2.c` and `boot.c`; the SNVS sector 0 and sector 1 checks in
`snvs.c`; the key policy record format in `first_loader/boot.c`. Handling rule for that
reading: locate constant tables by grep first, read function bodies by line range,
never print or copy table bytes. Writing the offsets script is a stage 1 plan task.

Console format becomes 2. A format 1 console is refused with a message saying to create
a new one. `docs/STANDINS.md` entries 4 and 7 are rewritten to match.

### Stage 0, machine form

`run_stage0` stays as the check-and-decrypt step. A new machine-level stage 0 uses it
and then leaves the machine as first_loader does:

- Loader body at 0x40000; registers and `$cfg` as first_loader's exit trampoline leaves
  them; execution starts at 0x40000.
- Keyring: common slots from the Keys page, per-console slots from the console, working
  slots from `LoadedLoader`; then the fixed protect commands, the image's key policy
  block (now interpreted), and the after-policy lock.
- Slot 0x501 boot-state word, mailbox word, pervasive clock and reset values, SDIF and
  eMMC engine state: as the research lists under "assumed from first_loader".
- **SMI modulus swap** (STANDINS 6), for `second_loader` only: SCE's modulus is searched
  for in the loaded image in both byte orders; exactly one hit in total is required, and it is replaced by the
  console's modulus in the same byte order. Zero or several hits stop the boot.
- **Second load path.** On a Cmep reset with slot 0x501 marking the mailbox path,
  stage 0 waits for the ARM-to-Cmep word, takes the image from guest memory at the
  posted address (the copy `second_loader` left, not the SLB2 on disk), runs the same
  signature, HMAC and decryption checks (no modulus swap: `secure_kernel` has no SMI
  check), sets the boot-state bit, and starts it.

### ARM stand-in

A host-side script object, used by tests and by `vitaemu run --arm-script`, that does
only what ARM-side code would do through hardware: observe the ARM reset release, reset
the Cmep, post the `secure_kernel` address, acknowledge `secure_kernel`'s status
messages, and send requests. It is test scaffolding, listed in `docs/STANDINS.md`, and
is deleted when milestone 4's ARM cores run the real boot loader.

### Tool

`vitaemu run --console <dir> --keys <dir> (--image <file> | --pup <PUP> --overlay <file>)
[--trace <channels>] [--max-instructions <n>] [--arm-script]`

Prints UART text, progress codes, mailbox events, the ARM reset release, and the reason
the run ended. Exit 0 when the expected end state is reached, 1 otherwise.

## Timing

- Device operations complete at once. The loaders poll for completion and none measures
  how long anything took; the research found nothing that breaks when a wait ends
  immediately.
- The MeP timer advances with the core's cycles.
- The syscon model answers after the guest's own delay, on the next handshake poll.

## Stages and acceptance

Each stage gets its own implementation plan. Real-firmware tests need `VITAEMU_KEYS` and
`VITAEMU_FW_365` and skip without them.

| Stage | Contents | Acceptance |
|---|---|---|
| 1 | Console format 2; core framework; diagnostics; MeP core | Ported and new instruction tests pass, including interrupt entry and return, nested interrupt number read-back, repeat across a context switch, both exceptions. A format 2 console's leaves and SNVS sectors verify with a host reimplementation of the loader's checks, and a format 1 console is refused. |
| 2 | Machine stage 0; keyring, Bigmac, reset/status, pervasive, GPIO, timer, UART | Real `second_loader` runs from stage 0 until it first touches SDIF 0, which is not built yet: the run's one and only diagnostic stop is an unmapped access inside the SDIF 0 range. (The first syscon packet is sent during eMMC init, so it belongs to stage 3.) Bigmac functions match published vectors. |
| 3 | SDIF and card, SPI 0 and the syscon model, bignum, DDR controller, eMMC engine | Real `second_loader` reaches success: the Cmep-to-ARM mailbox word gains the bits 0x604 and is finally written 0x700 (whether the word then reads 0x604 or 0x605 depends on the mailbox's write rule, which stage 3 settles from the binary's behaviour and records), the ARM reset register is written 0, the core sleeps. The kernel boot loader's segments are in memory with hashes matching sceutils' extraction, and `secure_kernel.enp` is at its shared address. On a second console the same image fails at stage 0, as in milestone 2. |
| 4 | Second load path, mailbox interrupt, ARM stand-in | After the scripted Cmep reset, real `secure_kernel` sends 0x101 and 0x102 and sleeps with interrupt 8 enabled; one scripted request is delivered by interrupt and answered with a success code. |

If stage 3 shows `second_loader` rejecting the SMI leaf despite the modulus swap, that
is a finding to bring back, not something to work around.

## Risks

- **The reference is a reconstruction** whose build defaults to 4.00 DEBUG. The 3.65
  binary decides; the diagnostics exist to show where they differ. Stage 2 and 3
  estimates carry this uncertainty.
- **Unknown registers** (several pervasive offsets, the 0xE0070000 block, cache
  configuration) are implemented narrowly and may need widening.
- **A wipe in first_loader's exit path** appears, as reconstructed, to clear the image
  it then jumps to. Stage 0 does not perform that wipe at 0x40000; if the binary shows
  the real range, stage 0 follows it.
- **The console data formats** (PsCode fields, SNVS management sector) are taken from
  the loader's checks; fields it does not check are best guesses and are listed.

## Left to the builder

- Class and function names, file split within the directories above.
- The decoder's table form; the stuck-wait window's exact rule.
- Profile values for the syscon's version and hardware info, from `docs/hardware/ernie.md`
  and the loader's version comparisons, recorded where chosen.
- Whether the keyring's enforcement of use-locks is checked per Bigmac function or per
  slot access.
- Correcting `docs/boot/secure-kernel.md` (eight errors listed in the research) and
  extending `docs/boot/second-loader.md` and `docs/hardware/*.md` from the research.

## Third parties

mepulator's instruction table is ported under its MIT licence and added to
`THIRD_PARTY_NOTICES.md`. Nothing from QEMU enters in this milestone. psp2 is used as
specification, by the user's permission; no psp2 code or constant is copied.
