# The Cmep's processor: Toshiba MeP

What `src/cpu/mep` implements, where each fact came from, and what is still a guess.
The Cmep ("security coprocessor") runs first_loader, second_loader and secure_kernel.

## Sources

- **mepulator** (`src/insn.in`, MIT): the instruction bit patterns and most bodies are
  ported from it. See `THIRD_PARTY_NOTICES.md`.
- **The GNU MeP description** (`cpu/mep-core.cpu` in binutils) and **the SID
  simulator's MeP component** (`sid/component/cgen-cpu/mep/mep.cxx`, `mep.h`): read as
  the specification for register write masks, exceptions, repeat blocks and the
  instructions where mepulator differs. No code is copied from either (GPL). The
  upstream sites were not reachable, so identical copies were read from mirrors:
  `STMicroelectronics/gnu-tools-for-stm32` (`src/binutils-gdb/cpu/mep-core.cpu`) and
  `skristiansson/or1k-src` (`sid/component/cgen-cpu/mep/`).
- **The firmware reconstruction** the project has permission to use, as a cross-check
  on how the Sony programs actually drive the core: their start-up code, interrupt
  entry and timer routine.

Where mepulator and the description disagree, the description is followed.

## Registers

Sixteen general registers (`$12` is not special here, `$13` = `$tp`, `$14` = `$gp`,
`$15` = `$sp`) and these control registers:

| No. | Name | Writable bits (`stc`) | Notes |
|---|---|---|---|
| 0 | `$pc` | none | `ldc` gives the address after the `ldc` |
| 1 | `$lp` | all but bit 0 | |
| 2 | `$sar` | `0x3F` | |
| 4, 5, 6 | `$rpb`, `$rpe`, `$rpc` | `$rpb` all but bit 0; others all | bit 0 of `$rpe` marks an endless loop |
| 7, 8 | `$hi`, `$lo` | all | |
| 12-15 | `$mb0`, `$me0`, `$mb1`, `$me1` | `0xFFFF` | rings, which only the vector unit's loads and stores use: [ivc2.md](ivc2.md) |
| 16 | `$psw` | `0x3FF` | below |
| 17 | `$id` | none | reads 0 (stand-in 19) |
| 18 | `$tmp` | all | |
| 19 | `$epc` | all but bit 0 | |
| 20 | `$exc` | `0x30F0` | bits 3:0 cause, bits 7:4 pending `swi` 0-3 |
| 21 | `$cfg` | `0x00C00018` | bit 3: one vector per interrupt channel; bit 4: vector base |
| 23 | `$npc` | all but bit 0 | |
| 24 | `$dbg` | `0x580`, or `0x180` when bit 10 is being set | stored only |
| 25 | `$depc` | all | stored only |
| 26, 27, 28 | `$opt`, `$rcfg`, `$ccfg` | none | read 0 (stand-ins 18, 19) |

`$psw`: bit 0 IEC (interrupts enabled), 1 IEP (its saved copy), 2 UMC, 3 UMP, 4-7 enable
`swi` 0-3, 8 HIE (hardware interrupts enabled), 9 NMI, 11 HALT. User mode has no effect
on what a program may do here; nothing the Cmep runs uses it.

A load or store of a word ignores the two lowest bits of its address, one of a halfword the lowest: a
value that lies across two words is put together with `ssarb` and `fsft`.

## Exceptions and interrupts

| Cause | `$exc` 3:0 | Vector | `$epc` |
|---|---|---|---|
| Reserved instruction | 2 | base + `0x08` | the instruction itself |
| Division by zero | 3 | base + `0x0C` | the instruction itself (`$hi`, `$lo` unchanged) |
| `break` | 4 | base + `0x10` | the instruction itself |
| `swi n` | 5 | base + `0x14` | the next instruction to run |
| Hardware interrupt | 0 | base + `0x30`, plus `4 * channel` if `$cfg` bit 3 | the next instruction to run |

On entry IEC and UMC are copied to IEP and UMP and cleared. `reti` restores them and
jumps to `$epc` (or to `$npc`, clearing NMI, if the NMI bit is set).

`swi n` only raises bit `4 + n` of `$exc`. It is taken before the next instruction if
IEC is set, NMI is clear and `$psw` enables that bit; otherwise it stays pending. The
handler clears the bit itself.

A hardware interrupt needs IEC, HIE, NMI clear, and a request from the controller.

The base is `0x800000` when `$cfg` bit 4 is clear and `0x40000` (the same memory at its
other address) when set. That is read off what the Sony programs do, not off a
datasheet (stand-in 20).

By default a reserved instruction also stops the run with an "unknown instruction"
report, because none of the three programs is expected to execute one; the exception
is still entered first. `MepCpu::stop_on_reserved_instruction` turns the stop off.

## Repeat blocks

`repeat rn, label` sets `$rpb` to the instruction after it, `$rpe` to `label`, `$rpc` to
`rn`. The block runs from `$rpb` through **the instruction after the one at `$rpe`**,
`$rpc + 1` times. `erepeat` sets bit 0 of `$rpe` and loops until a branch leaves.

When the instruction at `$rpe` has run without branching and the loop is to continue
(endless, or `$rpc` > 0, which is then decremented), the next instruction is the last
of the pass: after it, control goes to `$rpb` unless it was itself a taken branch,
which leaves the loop. secure_kernel's mailbox wait is an `erepeat` whose last
instruction is such a branch. A taken branch at `$rpe` itself also leaves, without
counting.

No interrupt is taken between the instruction at `$rpe` and that last one, so a
handler that saves and restores the three registers (secure_kernel's context switch
does) never needs to know the core was half-way through the step. The test
`mep_repeat_context_switch` sweeps the arrival time across the whole loop.

**Open question.** The reconstruction's cache-initialisation loop ends its repeat
block with `ret`. By the rule above that would leave after one pass. It is not reached
while `$ccfg` reports no cache, so it has not been resolved; it may be a reconstruction
detail or a sign the rule is incomplete.

## Where this differs from mepulator

| Instruction | Here (the description) | mepulator |
|---|---|---|
| `fsft` | high word of `(rn:rm) << ($sar & 0x3F)` | a right shift |
| `ssarb` | `$sar = 32 - 8 * ((disp + rm) & 3)` (little-endian); `8 * ((disp + rm) & 3)` on the big-endian cores of the VIP | the big-endian form |
| `advck3`, `sbvck3` | signed overflow | carry, borrow |
| `abs`, `ave` | wrap at 32 bits | computed in 64 |
| `casb3`, `cash3`, `casw3` | compare old `rl` with memory (zero-extended); `rl` = memory; store `rn` if equal | compares with `rn`, stores `rl`, sign-extends |
| `div`, `divu` by zero | division-by-zero exception | clears `$hi`, `$lo` |
| `div` of `0x80000000` by -1 | `$lo = 0x80000000`, `$hi = 0` | host behaviour |
| `swi` | sets a request bit, taken at the next boundary if enabled | taken at once |
| `clip`, `clipu` with 0 bits | 0 | undefined shift |
| `jsrv`, `bsrv`, `synccp`, `cache`, `dret`, `dbreak` | reserved instruction (Venezia's cores have the first four) | various |
| repeat tail | a taken branch in the last slot leaves the loop | jumps back regardless |

## Control bus

`stcb` and `ldcb` reach a register space beside memory. Modelled:

**Interrupt controller.** Register 0: bits 11:8 the mask level, and while an interrupt
is being served bits 15:12 its level and bits 7:3 its channel. Register 2: enable, one
bit a channel. Register 3: edge/level select, only 0 (level) accepted. Registers 4-7:
levels, four bits a channel, eight channels a register. A channel requests while its
line is high, it is enabled and its level is above the mask; the highest level wins,
then the lowest channel. Writing register 0 sets the mask from bits 11:8 and forgets
the channel being served. A request ends `sleep` or `halt` even when `$psw` does not
let it be taken.

**Timer.** `0x400` count, `0x401` compare, `0x402` enable, `0x403` control (only 0
accepted), `0x404` status (bit 0 set on a match, cleared by writing 0), `0x405` clock
divider. While enabled the count goes up one per `2^divider` instructions; when the
count is at or past the compare value the status bit is set and the timer stops. So second_loader's delay,
which starts the count at 1, ends `compare - 1` instructions after the enable.

Any other register stops the run with the register number (stand-in 22). Every
accepted access goes to the diagnostics, so a wait on the control bus that never ends
is reported like one on a device. Reads of the timer's registers while it is counting
are marked as pending and never count as stuck, however long the delay. The one
exception is a delay between polls of a device register that keeps reading the same:
the whole loop is then a wait on that device, reported once it has gone on for the
stuck-wait window. A single look at a device followed by a long delay is not: when the
device has not been read for a quarter of the window, the wait is forgotten.

## Not modelled, or guessed

Venezia's cores are the same interpreter with more to it: a vector unit and bundles of 64 bits
([ivc2.md](ivc2.md)), `cache`, register 1 of the interrupt controller, and vectors at `0x800000`
whatever bit 4 of `$cfg` says when bit 22 is set. What follows is about the Cmep.

Stand-ins 18-22 in `docs/STANDINS.md`: no cache, coprocessor or debug unit; `$id`,
`$opt`, `$rcfg` read 0; the vector base and reset value of `$cfg`; one cycle an
instruction; a minimal timer and controller; no NMI source. The clock rate
(`set_clock_hz`, default 56 MHz) is carried for the machine to convert time; the core
itself counts instructions. A core that is given a `MepClock` counts clocks instead, with its waits for results and for memory;
those of Venezia and the VIP are with `--media-times` ([venezia.md](venezia.md#with---media-times)). The Cmep has one with
`--device-times`. Its waits for results are those of the MeP. Its own memory costs nothing, and everything else 0.36 us an access: nobody has
timed that, so it is a value between those measured for the VIP (0.32) and Venezia (0.40).

The programs are translated into the PC's machine code; the interpreter that this page describes is the
reference and the choice of `--interpreter mep` ([translators.md](../translators.md)).
