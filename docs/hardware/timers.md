# Timers

Fourteen timers on the ARM's bus, a page each. All of them are one class, `SocTimer`. The
Cmep's bus does not have them. Addresses and values are from runs of the 3.65 firmware, the
fields of the control word and the clocks from the wiki, the names psp2's.

| Timers | Pages | Interrupts |
|---|---|---|
| long timer 0-5 (64 bits) | `0xE20B1000` to `0xE20B6000` | 136 + n |
| word timer 0-7 (32 bits) | `0xE20B7000` to `0xE20BE000` | 128 + n |

| Register | Long | Word | |
|---|---|---|---|
| count | `+0x00`, `+0x04` | `+0x04` | read; written only while it stands still |
| limit | `+0x08`, `+0x0C` | `+0x00` | written, also while it counts: each half counts at once |
| status | `+0x18` | `+0x14` | writing ones clears it and lowers the interrupt |
| control | `+0x1C` | `+0x08` | bit 0 runs, bits 23:20 the clock, bits 31:24 the divider less one |
| value | `+0x10`, `+0x14` | `+0x0C` | the kernel clears it; see below |

Everything but the value reads back.

## Control words

| Bits | |
|---|---|
| 0 | runs |
| 1 | a word timer interrupts when it is full |
| 2, 3 | together: interrupts at the limit |
| 4 | starts again from 0 at the limit |
| 5, and 12-15 | takes the count into the value when something happens, by number (below) |
| 6, 7, and 16-19 | the same for another input |
| 8-10 | which of the clocks of number 2 |
| 20-23, 24-31 | the clock, and the divider less one |

The kernel's timer module uses them so (`docs/STANDINS.md`, 93). A word that runs a timer in
another way stops the run.

**Bits 5 to 7 and the value** belong to three functions of `SceSystimer` (NIDs `0xC34D7940`, `0x904DF737` and
`0xFD5F1742`) that no module imports. What the inputs are and when they take the count is a guess from the code, so
setting one of these bits, writing the value with anything but 0, or reading it, stops the run.

## Clocks

By the wiki, measured on a PS TV. Tested by `soc_timer_clocks`.

| Number | | |
|---|---|---|
| 0 | 222 MHz | |
| 1 | 37 MHz | |
| 2 | 27 MHz with bits 8-10 zero | with 1, 6 or 7 there: none |
| 3 | 48 MHz | |
| 6, 7, 10-15 | none | the timer runs and does not count |
| 2 with 2 to 5; 4, 5, 8, 9 | the audio clock, the displays' pixels; frames and lines | not modelled: a stop. Only `SceSystimer`'s own functions could choose them, and no module of 3.65 asks |

| Word | Counts | Who |
|---|---|---|
| `0x2F345008`, `0x2F34500D` | stopped; 1 MHz | long timer 5, the system's clock |
| `0xDD00000D` | 1 MHz | word timer 7, a sleep in the secure world |
| `0x2F30....` | 1 MHz, repeating | DTrace's driver |
| `0x00200000`, `0x0020001D` | stopped; 27 MHz, starts again from 0 at the limit | word timer 0, 450,450 counts: 59.94 Hz |

## The interrupt

A timer that runs on interrupts **one count after its limit** (`docs/STANDINS.md`, 92). The
handler of word timer 7 needs it: it wakes a sleeper only when the count is greater than the
wake time, and otherwise sets the same limit again. A limit of all ones, or one that has
passed, interrupts nobody. A timer that repeats interrupts when it returns to 0.

A timer that repeats with a limit of 0 goes round at 2^32 if it is a word timer, and never if it is a long one: the GPU's
driver starts word timer 1 so after a sleep (`soc_timer_repeats_without_limit`; `docs/STANDINS.md`, 196).

## Time

The count follows the simulated time of the core that reads it: with the default of 1000
picoseconds an instruction, 1000 instructions are a microsecond. A core that is a little
behind the one that started the timer reads the count it started with. Every processor's
slice ends at the next interrupt that is due, and setting one ends the slice of the core
that did it: so it comes at the same instruction whatever the slices are.

A program that waits for the count to change is not reported as a stuck wait; one that
waits on a stopped timer is.

Tested by `soc_timer_counts`, `soc_timer_modes`, `soc_timer_clocks`, `soc_timer_interrupts`, `soc_timer_unknown_settings`,
`vita_machine_timer`, `vita_machine_alarm` and `vita_machine_set_up_blocks`.
