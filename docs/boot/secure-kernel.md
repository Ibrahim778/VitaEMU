# secure_kernel

Source: the henkaku wiki page "Secure Kernel", supplied by the user on 2026-12-21,
condensed. Much of the page describes firmware 1.69 from a partly corrupt dump;
addresses and details can differ on 3.65, where psp2's secure_kernel source is the
check. Eight statements of the page that the 3.65 source contradicts were corrected
from it on 2026-12-22; each is marked "(3.65 source)".

secure_kernel is the second loader image the Cmep runs. It stays resident, loads
secure modules for the ARM side and serves them system calls.

## Memory

Cmep RAM is `0x00800000`-`0x0081FFFF`: kernel `0x00800000`-`0x00809FFF`, module region
`0x0080A000` for 0x16000 bytes. Secure modules start at `0x0080B000`. The ARM
TrustZone range it accepts is `0x40000000`-`0x401FFFFF` (3.65 source; the page says
`0x402FFFFF`); the non-secure limit is read
from slot 0x513 (`0xE0062260`).

## Start

Entry is at offset 0x100. It disables interrupts, clears .bss, sets the stack
(`0x808FF0`) and seeds its stack-protector guard with a random word from `0xE005003C`
(3.65 source; the page calls this a trace-enable flag). It clears CFG
bit 4 (exception vectors move to `0x00800000`) and sets bit 3 (interrupt table at
`0x00800030`), writes a jump at the reset vector, sets up the instruction cache from
uncached code at `0x400B0`, and ORs `0x400` into CFG. Then `main`.

When `main` returns it writes a jump-to-self at the reset vector and clears Cmep
memory from `0x00800100` up.

## main

1. Write `0x2000F` to `0xE0020000`.
2. In state 1: write `0xFFFFFFFF` to `0xE0000010`, initialise the keyring, send
   message 0x101, go to state 2, wait for the ARM side to post the shared buffer
   address, write `0xFFFFFFFF` to the mailbox. On failure send 0x802F and stop.
3. Check: `0xE0020004` with bit 4 masked must be 0; `0xE0010004` must be
   `0x80000005`; slot 0x501's first word (`0xE0062020`), with bits `0xB` masked off,
   must equal 4 (3.65 source; the page says no bits outside `0xB`); and the firmware version must equal the kernel's own (a downgrade check).
4. Set up the MeP interrupt controller, go to state 3, send message 0x102, save the
   kernel context, enable interrupts and sleep.
5. When the state becomes 9, send message 0x106 and stop.

States: 1 booting, 2 initialised, 3 ready to load, 4 module loading, 5 module loaded,
6 suspending, 7 suspended, 8 soft reboot, 9 shutdown requested, 10 shutting down.

Teardown protects slots 0-0x7F, 0x100-0x17F, 0x200-0x217 and 0x300-0x3FF fully, and
zeroes then protects 0x400-0x47F, 0x500-0x57F, 0x600-0x607 and 0x700-0x7FF.

## Interrupts and system calls

- Interrupt numbers below 12, read from the MeP control bus. IRQ 8: the ARM side wrote
  a request to `0xE0000010`; handled by the kernel. IRQ 9: the ARM side wrote a secure
  module command register (`0xE0000014`); handled by the module. Other handlers are
  registered by modules.
- A panic writes a trace line, writes `0x20000` to `0xE0000000` and loops.
- System calls come by SWI with the number in r4, 1 to 8; others return `0x800F032C`.

| Call | Name | Behaviour |
|---|---|---|
| 1 | unload | state 8, pass r1 back, send message 1, clear the module region, restart the kernel |
| 2 | enter critical section | nests (3.65 source; the page calls 2 and 3 suspend flags) |
| 3 | leave critical section | on the outermost leave, a stop or suspend that was requested meanwhile runs |
| 4 | register IRQ handler | r1 number (allowed mask `0xE7E` on number × 2), r2 handler or 0, r3 where to store the old one |
| 5 | trace printf | |
| 6 | is loadable | checks a SELF's authority ID, platform, media type, attributes, shared secret, activation and version (against slot 0x50E) with the revocation list |
| 7 | unload with panic | as 1, with `0x800F033B` |
| 8 | is development mode | from the DIP switches in slot 0x510 |

## Commands from the ARM side

A command word packs a buffer size, an ID and a validity bit: `0x100401` is size 0x10,
ID 4, valid.

Handled in any state, then `0xFFFFFFFF` is written to `0xE0000010`:

| Command | Behaviour |
|---|---|
| 0xB01 | reset through pervasive reset register +0x190 so the keyring mask can be rewritten; set mask `0x10` on slots 0x20E and 0x20F (`0xE0070008`); write 0 then 1 to `0xE0070000` |
| 0xC01 | if bit 2 of slot 0x50C is set (3.65 source; the page says the low 4 bits): the same, but writing only 0 to `0xE0070000` |
| 0xD01 | if bit 2 of slot 0x50C is set: as 0xB01 |
| 0xE01 | as 0xB01; then the low 24 bits of `0xE3100000` are read, and unless they are 0x20, 0x30 or 0x32 (3.65 source; the page says 0x31), 6 is written to `0xE0070014` |
| 0xF01 | build the SKSO and copy it to `0x4001FF00` (below) |

Allowed only in some states (else `0x8029`; unknown ID `0x802A`). The allowed-command
mask per state: 2: `0x2`; 3: `0x78E`; 4: `0x2`; 5: `0x72`; 6: `0x42`; 7: `0x2`;
8: `0x2`; otherwise none.

| Command | Name | Behaviour |
|---|---|---|
| 0x101 | panic / stop | state 9, so `main` returns |
| 0x500201 | load secure module | reads 0x50 bytes from the shared buffer, checks its pointers lie in TrustZone memory (`0x8016` if not), state 4, authenticates and decrypts the SELF, then enters it at `0x0080B000` |
| 0x100301 | restore module | reads 0x10 bytes; verifies and decrypts a suspend buffer; state 5 and message 0x103, or `0x8024`, state 3 and message 0x102 |
| 0x100401 | request module suspend | state 6; suspends now or when the module is ready |
| 0x501 | subscribe to suspend | state 6; message 0x108 and state 7 when ready |
| 0x601 | restart | stop the DMAC, clear the module region, jump to the entry point |
| 0x80901 | set trace buffer | address and size, checked to be TrustZone memory |
| 0x80A01 | set revocation list | reads 8 bytes; 1 on success |
| 0x1001 | set coredump key | copies the eight words of slot 0x51A to `0xE04E0360`, DMAC5 key slot 0x1B (3.65 source; the page says it derives a key) |

Messages to the ARM side: 1 module unloaded, 0x101 kernel up, 0x102 ready to load,
0x103 module restored, 0x104 module cleaned up, sent with state 7 (3.65 source; not on
the page), 0x106 stopping, 0x107 module suspending, 0x108 suspend ready.

## SKSO (command 0xF01)

0xA0 bytes on 3.60: a header (magic `0xACB4ACB1`, the word 1, a random word from
`0xE005003C`, zero), then 0x20 bytes each from slots 0x511, 0x512, 0x517 and 0x519,
then a 16-byte AES-256-CMAC of all that under slot 0x514. The whole block is
AES-128-CBC encrypted under slot 0x515 with a built-in IV and copied to `0x4001FF00`.
Slot 0x516 is then set to 1.

## Module suspend buffer

Size is the module region plus 0x1C0. Plain header of 0x40 bytes: magic `0x534D4300`,
version 1, a value, total size. Then, encrypted with AES-128-CBC under slot 0x22: two
saved register contexts at 0x40 and 0xA0 (0x60 bytes each: r1-r12, tp, gp, sp, lp,
sar, rpb, rpe, rpc, hi, lo, epc), nine module IRQ handlers at 0x100 (IRQs 1-6, 9, 10,
11), the mailbox registers `0xE0000004`-`0xE000001C` at 0x124, the MeP interrupt mask
at 0x13C, the module at 0x180, and an AES-CMAC under slot 0x23 at the end. The keys in
slots 0x22 and 0x23 are regenerated from slot 0x347 after each use.

## SCE container checks before decrypting

Magic `SCE\0`, version 3, platform byte with `0x40`, the expected type, metadata
offset aligned to 16, header length aligned to 16 and below 4 GiB, the word at 0x28
zero (errors `0x800F0000` and `0x800F0624`). The 0x40-byte metadata info at
`metadata offset + 0x30` is decrypted, then the metadata up to the header length; the
signature algorithm must match and the section table is validated.

## What runs today

`vitaemu run --arm-script` goes on from second_loader's success exit: a host-side
stand-in for the ARM (`src/machine/arm_standin.cpp`; `docs/STANDINS.md`, 47) does what
the kernel boot loader would do through hardware, and the unmodified 3.65
`secure_kernel` does the rest. In order:

| Who | What |
|---|---|
| stand-in | reads the kernel image's address and size from the KBL parameter block second_loader left (`0x1F000180`, `0x1F000184`): `0x1F850000`, 33792 bytes |
| stand-in | resets the Cmep and posts the address, bit 0 set, in `0xE0000010` |
| stage 0 | first_loader's second load (`docs/boot/stage0.md`): the kernel at `0x40000`, mailbox word 1 |
| stand-in | takes the 1 and clears the word |
| kernel | clears the ARM's word, sets its keyring permissions, checks slot statuses, locks slot 0x50E, sends `0x101` |
| stand-in | acknowledges, posts the shared buffer's address (`0x40100000`) |
| kernel | takes it, checks the boot status, slot 0x501 and the firmware version in slot 0x50E, sets up its interrupt controller, sends `0x102`, enables interrupts and sleeps |
| stand-in | acknowledges; once the Cmep is asleep, writes a buffer descriptor (`0x40110000`, `0x1000` bytes) to the shared buffer and posts request `0x80901` (set the debug log buffer) |
| kernel | woken by interrupt 8, clears the request word, reads the descriptor, answers 1, sleeps again |

About 22 thousand instructions from the reset to the second sleep. The run ends there
with exit status 0: the kernel asleep, interrupt channel 8 the only one enabled, both
mailbox words empty. The kernel prints nothing after the request because the QA flag
that enables its log is not set on a generated console.

The stand-in looks at the mailbox every 2000 Cmep instructions, so each of the
kernel's wait loops really waits. It ends the run with a reason, and exit status 1, if
first_loader refuses the image, the kernel reports an error code in place of `0x101`
or `0x102` (a firmware version in slot 0x50E that is not 3.65 gets `0x802F`), it
raises the panic flag, sleeps without answering, or answers anything but 1.

Not exercised: every request but `0x80901`, secure modules, system calls, the second
request word and interrupt channel 9, suspend and resume.

## What the emulator has to supply for this stage

- The Cmep mailbox at `0xE0000000`-`0xE000001C`, raising IRQ 8 and IRQ 9. (Built so far:
  `+0x00`, `+0x10` with IRQ 8, and the start-up write to `+0x40`.)
- The registers at `0xE0010004` (must read `0x80000005`) and `0xE0020000`/`0xE0020004`.
- Slot 0x501 as first_loader leaves it.
- MeP CFG bits 3 and 4, the instruction-cache control registers, and the control-bus
  interrupt controller.
- Bigmac with both channels, including CMAC and the random register.
- An ARM-side actor for milestone 3: something has to post the shared buffer address
  after message 0x101, or secure_kernel waits in state 2. Until the ARM cores exist
  that is a test stub, recorded as a stand-in.
