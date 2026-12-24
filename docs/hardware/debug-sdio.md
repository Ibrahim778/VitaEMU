# The debug SDIO blocks and the communication processor

A development kit holds a second computer, the communication processor (CP), which talks to the PC. The kit and the
CP share two functions of an SDIO card, 64 KB each: the CP is the card's host, the ARM sees shared memory with
mailboxes. Sources: psp2's drivers of both ends (`sdbgsdio`, `dbgsdio`, `sdfmgr`, `dfmgr`, `cpup`, `tsmp`, and the CP's
`dfcpm`), and runs of the unmodified 3.65 firmware here. The design is
`docs/superpowers/specs/2026-12-23-communication-processor-design.md`.

| Function | Address | Driver | DIP switch | Channels | Interrupts | Reset and gate in pervasive |
|---|---|---|---|---|---|---|
| 0 | `0xE5800000` | `SceSDbgSdio` | 193 | 4, one for each core | 176-179 | `0x1040`, `0x2040` (by SKBL) |
| 1 | `0xE5810000` | `SceDbgSdio` | 194 | 2 | 184, 185 | `0x1044`, `0x2044` (by the driver) |

The switches are on because the console is in development mode, whether or not a CP has told it anything:
[kbl-param.md](../boot/kbl-param.md), "DIP switches".

## Registers

| Offset | Name | Behaviour |
|---|---|---|
| `0x040` | card information valid | storage |
| `0x100 + 0x10 n` | control of channel n | the kit writes a mail; the CP takes it at once, so it reads 0, except bit `0x4` of a transfer by DMA |
| `0x108 + 0x10 n` | status of channel n | the CP sets bits; the kit writes ones to clear them |
| `0x140` | interrupt pending | a bit for each channel whose line is up; read only |
| `0x400`-`0x7FF` | card information | storage |
| `0x800 + 0x100 n` | window from CP to kit | descriptor of 16 bytes, reply at `+0x10`, data at `+0x20` |
| `0xC00 + 0x100 n` | window from kit to CP | the same |

Offset 0 of function 1 is a FIFO, which only DMA controller 6 writes to. Anything else stops the run.

| Control (mail) | Meaning | Status | Meaning |
|---|---|---|---|
| `0x2` | the kit's descriptor is there | `0x1` | first part of a message |
| `0x4` | the kit's data is there | `0x2` | the CP's descriptor is there |
| `0x20000` | the reply is there, send | `0x4` | the CP's data is there |
| `0x40000` | the data was read | `0x20000` | the kit's descriptor is taken, send |
| | | `0x40000` | the kit's data is taken |

A channel's interrupt line is up while the low 16 bits of its status are not zero.

## Transfers

A descriptor from the kit is {offset, size, flags, piece size}; flags `0x2`: the data is in the window at `+0x20`
(up to `0xE0` bytes); `0x1`: it goes by DMA.

- **Kit to CP, inline.** Control `0x2`; the CP takes descriptor and data: status `0x40000`.
- **Kit to CP, in pieces.** Control `0x2`; status `0x20000`; then for each 256 bytes of the window, control `0x4`,
  status `0x40000`.
- **Kit to CP, by DMA (function 1).** Control `0x2`; status `0x20000`; control `0x4`; a chain on DMA controller 6 whose
  target stays at the FIFO (length flag `0x40000000`, command `0x00100000`, block of 64 bytes). Control bit `0x4` reads 0
  when the card has the descriptor's size; what the blocks have beyond it is dropped.
- **CP to kit, inline.** {size, flags `0x2`} and data at `+0x20`, status `0x7`; the kit answers with control `0x40000`.
- **CP to kit, longer.** Status `0x3`; the kit's reply and control `0x20000`; then data and status `0x4` for each piece,
  answered with `0x40000`. By DMA towards the kit is not modelled (function 1, no CP without a PC sends one).

A packet (DECI4P: size in 24 bits, version `0x40`, source, destination, protocol, a zero word) may come from the kit in
several transfers: the driver sends one for each range of memory, and the layer above may send header and data apart.
The block gives the CP a packet when its header's size is reached; more than that, or no header, stops the run. Data in the
windows is masked in traces: the kernel's text passes through them.

## The CP with no PC

It speaks 0.1 ms after what it answers.

| From the kit | Answer |
|---|---|
| DCMP (`0x100`), power kind 0 or 1, state 1 ("ready", "ready again") | connection "down", on the same link and channel |
| DCMP, other power and protocol notices | none |
| DCMP echo | the echo |
| CPUP (`0x3000`) version | protocol 1.0.7.0, firmware 1.3.0.1 (also as recovery version), board ID 4 |
| CPUP clock, with or without the difference | the CP's time: the PC's as the run begins, or that of `--cp-time`, plus the machine's; plus the difference, if one was set |
| CPUP set clock | the difference, or the clock itself, for as long as the run lasts. With an activation key it stops the run |
| TSMP (`0x2000`) notices (type 6): the kit's settings | none; nothing is kept |
| The kernel's text (`0x90030080`-`0x90030083`, one for each core) | none; nobody reads it |

Every other packet stops the run, naming protocol, code and size. `--trace cp` shows each packet by link, channel,
protocol, code and size.

The kit has no timeout: it waits for ever for a CP that does not take its mail or does not answer a CPUP request.
