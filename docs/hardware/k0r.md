# The syscon's processor: Renesas 78K0R

What `src/cpu/rl78` implements, where each rule comes from, what it was checked against,
and what is still a guess. The syscon of fat consoles, devkits and PS TV has this
processor ([ernie.md](ernie.md)); the RL78 of slim consoles is its successor and is not
modelled.

## Sources

- **The instruction manual**, "78K0R Microcontrollers, Instructions", Renesas
  R01US0029EJ0600: opcodes (tables 5-7 to 5-10), clocks and flags (table 5-5), the text of
  every instruction (chapter 6). Below, "manual".
- **binutils' RL78 decoder** (`opcodes/rl78-decode.opc`), read as a second table of the
  opcodes. No code is copied (GPL).
- **GDB's RL78 simulator**, run beside this one ([below](#what-it-was-checked-against)). No
  code is copied (GPL).
- **rl78prox**, read for what happens on an interrupt. It has no licence; no code is copied.
- **A trial interpreter** in Python, written for this project and not in the repository.

## Opcodes

| Map | Opcodes | of which allow `ES:` | Not instructions |
|---|---|---|---|
| first | 250 | 79 | `11` (`ES:`), `21`, `31`, `61`, `71` (to the other maps), `FF` |
| after `61` | 227 | 36 | |
| after `71` | 243 | 72 | |
| after `31` | 191 | 24 | shifts by 0 |

`k0r_insn.inc` has them in 280 lines. binutils accepts a few more for the RL78 (a shift by
0, `61 88`, `21`); the manual does not have them, and they stop the run. `EI`, `DI`,
`MOV PSW`, `SET1 PSW.bit` and `MOVW SP` are the forms with an `sfr` or `!addr16` operand at
the address of PSW or SP, not instructions of their own.

`FF` resets the chip. `run` returns `Requested` on it, and `reset_requested()` tells why.
An `FF` that would only be skipped stops the run instead: what the chip does is not known.

## Memory

| Range | What answers |
|---|---|
| `0x00000`-`0x3FFFF` | flash. Code runs only here |
| `0xF1000`-`0xFCEFF` | a mirror of flash `0x01000`-`0x0CEFF`, or `0x11000`-`0x1CEFF` with bit 0 of PMC set. Read only |
| `0xFCF00`-`0xFFEFF` | RAM. Register bank n is at `0xFFEF8 - 8n`, in the order X A C B E D L H |
| `0xFFFF8`/`9`, `FA`, `FC`, `FD`, `FE` | SP, PSW, CS, ES, PMC, in the processor. CS and ES have 4 bits, PMC one, and bit 0 of SP is always 0 |
| everything else | the `Bus`: one access of the instruction's size |

The registers A to H are nowhere but in RAM, so that a program that reaches them through
their address sees them.

An address without `ES:` is `0xF0000` plus 16 bits. With `ES:` (`11` in front, one byte
and one clock more) the four bits of ES are added above bit 15, and a sum carries into them. The
manual forbids a sum above `0xFFFF` or `0xFFFFF`.

## Flags

As the manual says, with these worth a line:

- AC is the carry out of bit 3, or the borrow into it. `INC` and `DEC` set it and leave CY.
- `ADDW`, `SUBW` and `CMPW` leave AC undefined. It is cleared here.
- `ADDW SP` and `SUBW SP` change no flag.
- `MOVS [HL + byte], X`: Z when X is 0; CY when A or X is 0.
- `CMPS X, [HL + byte]`: Z and AC as a compare; CY when they differ, or A or the byte is 0.

## Clocks

Table 5-5: the column "Note 1", or "Note 2" when the data came from flash or its mirror. A
conditional branch that is taken adds 2, or 1 if its bit came from flash. Writing PSW by its
address adds 2, except in `BTCLR`. A skipped instruction takes 1, with `ES:` 2. Entering an
interrupt takes 9: the manual of the device (below) has 9 to 14 from the request on, and the rest is that of the
instruction that is still running. What is left out is in [STANDINS](../STANDINS.md), 85.

### With `--device-times`

The chip's marking is not known, but its registers and interrupt vectors are those of Renesas' 78K0R/Kx3-L family, so what
follows is from that family's hardware manual (R01UH0106JJ), and from the instructions' (7.2.5). It is off by default.

- **A register that was just written** and that the next instruction finds an address with costs one clock: DE, HL, B, C, BC, SP
  for everything that uses the stack, CS and the register of `BR AX` and `CALL rp`. `SEL RBn` counts as writing all eight. The
  model gives the clock to the instruction that writes, by a look at the next one in the flash (`k0r_waits`), so nothing has to be
  remembered between two instructions; an interrupt right after a write of SP misses it. The interpreter and the translator count the same
  (`k0r_translated_programs_that_wait`).
- **The clock**: after a reset the processor runs on half of its internal oscillator, 4 MHz, until CKC chooses the crystal undivided,
  8 MHz. The timers are not started before that and have 8 MHz always. OSTC's bits come one after another, 2^8 to 2^18 clocks after CSC
  switched the crystal on and no further than OSTS says; how long the crystal takes to begin at all is not in it. Setting FSEL in OSMC stops the
  processor for 140.5 clocks. A divided clock below 250 kHz or the slow one for watches stops the run.
- **The divider** takes 16 clocks: until then bit 0 of MDUC stays 1, then interrupt `0x5E` is requested. (The interrupt comes without the
  option too, at once.) A product takes one clock, which no program can see.
- **The converter** takes 342 clocks at the firmware's setting (ADM `0x83`), and what the manual's table says for the others.

That the crystal has 8 MHz is not a guess any more: with it the firmware's settings for its I2C bus are those of 400 kHz, and its timers
make 4, 6, 8, 14 and 112 ms.

## Interrupts and HALT

An interrupt is taken between instructions, when IE is 1 and the request's level (0 is the
most urgent) is not above ISP. PC and PSW go onto the stack in four bytes, IE is cleared,
and ISP becomes the level less 1, or 0. `BRK` does the same through the vector at
`0x0007E` and leaves ISP.

None is taken between one of these and the next instruction (manual): a write to PSW by its
address, `EI`, `DI`, `POP PSW`, `RETI`, `RETB`, a skip, whether it skips or not, and the prefix `ES:`.
The interrupt controller asks for the same with `hold_interrupts()` when its own registers
are written.

`STOP` is a HALT that stands the main clock still as well. The board says what runs on that clock (converter, serial
transfers): while something does, `STOP` ends the run; else it sleeps as HALT does, for the RTC or a pin to wake it. The timers
stand still meanwhile and count on afterwards.

A request that is not masked ends HALT, also when IE is 0. The interrupt controller is not
part of this: it is a `K0rInterruptController`, which the chip's model provides.

## What stops the run

| Kind | When |
|---|---|
| `unknown instruction` | no such opcode, or `ES:` where the manual has none, also when it would only be skipped |
| `unmapped access` | nothing on the bus answers; a word at PSW, CS, ES or PMC |
| `unaligned access` | a word at an odd address |
| `address out of range` | a sum the manual forbids |
| `write to flash` | in the flash or its mirror |
| `stack outside RAM` | for any of the bytes. The chip would ignore the write (manual 3.1.3) |
| `execution outside the flash` | the instruction or a byte of it |
| `unsupported instruction` | `STOP` while something runs on the clock it stops; and data from flash for an instruction whose time from flash the manual does not give |

The report has the address of the instruction and that of the data. It never has the opcode
or a value: with the real firmware these would be parts of it.

## Code in the mask ROM

`set_rom_call` puts host code at one address outside the flash: reaching it runs the function and
returns to the caller, in no time unless it asks for some (`rom_takes`). The board uses it for the flash library ([ernie.md](ernie.md)).

## What it was checked against

- **The tables.** The manual's table 5-5 (operands, length, both clocks) was read by a script and
  compared with all 911 rows, and opcodes and lengths with binutils. No difference is left but
  those named above.
- **Cases by hand**: more than 2,200 (`tests/k0r_cases.cpp`), with at least one for every opcode. Each
  compares all registers, flags, clocks and RAM, and runs again skipped, and with `ES:`
  where that is allowed.
- **GDB's simulator**: 4 million random instructions (all but `HALT`, `STOP`, `BRK` and `FF`)
  on random registers and memory. 306,311 stop here by a rule of the table above; 3,693,619 end the same;
  the other 70 are explained. Where GDB is wrong by the manual's text, the
  comparison used the manual's rule instead:
  - AC of byte operations: GDB misses the carry when bit 4 of the second operand is set, and
    uses the rule of addition for subtraction;
  - CY of `CMPS` and `MOVS`; the flags of `ADDW SP` and `SUBW SP`;
  - `PUSH PSW` and `POP PSW` have the two bytes the other way round;
  - `CALL` leaves the fourth byte of the stack as it was, where the manual has `00H`;
  - `CALLT` reads one byte of its table, and at `0xF0080`.

  The 70: `ES:` is ORed and not added when the sum carries; `CALL rp` with the stack over
  the register; a `DEC` of PSW through its address, where the comparison itself is wrong.
- **The real firmware, in step with the trial**: from reset over a pressed power button to
  the end of both handshakes and the sealed reads. 1,899,595 instructions at 18,612 addresses,
  1,201 interrupts and 17,862 register accesses, with every register compared after every
  instruction and all of RAM after every 2,000. No difference. Both are ours, so this
  shows slips and not shared misunderstandings; that the firmware's checksums and handshakes
  work out shows more.

Errors found on the way: the trial skipped a byte too many for `61 90` and its like, and
took interrupts right after a skip; here, `XCH A, PSW` put the old PSW into A of the new
bank.

## Guesses

- The new ISP at an interrupt: from rl78prox and the trial.
- `XCH A, PSW`: that A of the old bank gets the old PSW. The manual does not say, and the
  run of the firmware above never does it.
- SP is 0 after a reset. The manual says undefined.
