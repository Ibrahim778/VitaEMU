# Timers

`0xE20B6000` on the ARM's bus is long timer 5, the clock the system's software reads:
64 bits, counting microseconds. The kernel boot loader starts it before progress code
`0x88` and reads the low word from then on. The Cmep's bus does not have it. The
addresses and values are from traces of the 3.65 loaders, the name is psp2's.

| Offset | Name | |
|---|---|---|
| `+0x00`, `+0x04` | count, low and high word | read and write; written only while it is stopped |
| `+0x08`, `+0x0C` | limit, low and high word | write; all ones is the only one modelled |
| `+0x1C` | control | write; `0x2F345008` stops the count, `0x2F34500D` lets it run |

What the bits of the control word mean is not known, so any other value stops the run,
and so do a start with another limit and a write to the count or the limit while it
runs. Everything else on the page does not exist here (`docs/STANDINS.md`, 74).

The count follows the simulated time of the core that reads it: with the default of 1000
picoseconds per instruction, 1000 instructions are one count. A core that is a little
behind the one that started the timer reads the count it started with. A program that
waits for the count to change is not reported as a stuck wait; one that waits on a
stopped timer is.

Tested by `long_timer_counts` and `vita_machine_timer`.

## The other timers

The kernel's timer module clears twelve more when it starts, and nothing has run one
yet. Each has a page. The addresses, offsets and values are from the 3.65 kernel, the
names are psp2's; what the offsets are is only known by analogy with long timer 5.

| Timers | Pages | Take 0 | Takes 3 |
|---|---|---|---|
| long timer 0-4 | `0xE20B1000` to `0xE20B5000` | `+0x00 +0x04 +0x08 +0x0C +0x10 +0x14 +0x1C` | `+0x18` |
| word timer 0-6 | `0xE20B7000` to `0xE20BD000` | `+0x00 +0x04 +0x08 +0x0C` | `+0x14` |

The word that takes 3 clears the timer's interrupt (psp2). Another value in one of these
registers stops the run with `unknown timer setting`, naming the timer: that is somebody
starting one. A read, or another offset, stops it as everywhere (`docs/STANDINS.md`, 81).

Tested by `idle_timer_only_clears` and `vita_machine_set_up_blocks`.
