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

Offset 0 of function 1 is a FIFO, which only DMA controller 6 writes to and reads from. Anything else stops the run.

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
  answered with `0x40000`.
- **CP to kit, by DMA (function 1).** Status `0x3`; the kit's reply has flags `0x1`; control `0x20000`; status `0x4`, once.
  A chain on DMA controller 6 whose source stays at the FIFO (length flag `0x04000000`, command `0x8000`, block of 64 bytes)
  takes whole blocks; what the last one has beyond the message is zeroes. The kit says nothing at the end: the message
  is over with its last byte.

A packet (DECI4P: size in 24 bits, version `0x40`, source, destination, protocol, a zero word) may come from the kit in
several transfers: the driver sends one for each range of memory, and the layer above may send header and data apart.
The block gives the CP a packet when its header's size is reached; more than that, or no header, stops the run. Data in the
windows is masked in traces: the kernel's text passes through them.

## The CP

Without `--kit-port` there is no PC.

It speaks 0.1 ms after what it answers.

| From the kit | Answer |
|---|---|
| DCMP (`0x100`), power kind 0 or 1, state 1 ("ready", "ready again") | connection "down", or "up" with a PC, on the same link and channel |
| DCMP, power kind `0x8E` or `0x8F` ("about to sleep") | "down": the kit does not sleep before it has heard so on every link |
| DCMP, power kind `0x0E`, state 1 ("awake again") | "up" on the kernel's links, function 0, which count as up from the start of a console; on the others as for "ready" |
| DCMP, other power and protocol notices | none; it keeps which protocol is on which link |
| DCMP echo | the echo |
| CPUP (`0x3000`) version | protocol 1.0.7.0, firmware 1.3.0.1 (also as recovery version), board ID 4 |
| CPUP clock, with or without the difference | the CP's time: the PC's as the run begins, or that of `--cp-time`, plus the machine's; plus the difference, if one was set |
| CPUP set clock | the difference, or the clock itself, for as long as the run lasts. With an activation key it stops the run |
| CPUP order (`0x0E`) 0 and 1 | 0: the kit holds the power, 1: it lets it go. Kept, and nobody asks |
| CPUP order 2 and 4 | 0, and then the kit goes off (2), or off and on again (4). See below |
| CPUP order 5 and 6 | 0. 5 comes before an update of the CP that the kit is to start again after; 6 comes before every off and restart, and what a CP does with it is not known |
| CPUP `0x02` to `0x0C`, an update of the CP's own program | begin (version and size; the answer has a number for the rest), its pieces of up to 64 KB in their order, give up, "that is all", how far it is (over, 100 %), and install: the version is the new one from then on, and the kit goes off, or off and on again if order 5 came before. The program itself is dropped |
| TSMP (`0x2000`) notices (type 6): the kit's settings | none; nothing is kept |
| The kernel's text (`0x90030080`-`0x90030083`, one for each core) | none; nobody reads it |

Every other packet stops the run, naming protocol, code and size, as long as no PC has been there. `--trace cp` shows each packet by link, channel,
protocol, code and size.

**The CP switches the kit off and on.** Most restarts go through the syscon. Sony's updater, once it has brought the CP a program,
leaves the last one to the CP (order 5, order 6, install). The CP answers, and 0.1 ms later the whole kit loses its power, the syscon too. The
syscon's program then starts from its beginning, with its flash, scratchpad and clock as they were, which a battery keeps; after a
restart it finds the power button pressed, so that it lets the SoC go: 2.8 s later. This takes `--syscon firmware`; without it the run stops.

The kit has no timeout: it waits for ever for a CP that does not take its mail or does not answer a CPUP request.

## With a PC

`vitaemu run --kit-port <n>` opens a TCP port of 127.0.0.1, where the CP's network plug would be. The stream is DECI4P packets one after
another, their length in the header; a wrong header closes it. One PC at a time: a second connection is closed at once. The PC
stays connected while the console restarts, and the port is silent while it sleeps or is off. The machine looks at
the port once in each millisecond of its clock, so what a PC sends arrives when it arrives: runs with a PC are not repeatable.

| Event | The CP |
|---|---|
| A PC comes | connection "up" on every link that has told of its power, ready or not, but for the kernel's own, which hear of it once they are ready; to the PC, the kit's notices of its protocols |
| It goes | connection "down" on the same links; what was on its way to it is dropped |
| The kit starts, and a PC is there | "up" when the link says it is ready |
| A packet from the kit, not CPUP | to the PC. CPUP is answered as before |
| A DCMP echo from the PC | the echo |
| A DCMP "start" or "stop" from the PC | to the link of the protocol it names |
| Another packet from the PC | to the link whose notice had that protocol, or its second number |
| A protocol that nobody has | back to the PC behind a DCMP error (type 3, code 2) |

A notice has bit 0 for a protocol that is there and bit 1 for one that is started, and a protocol answers only once it is started
and the connection is up. A start order has no answer. The kit repeats its notices each time the connection comes up,
and only then do they show what was started before. So an order for a notice that came again is taken as heard
(`deci4p::Starter`).

`--kit-port` puts in DIP switch 195 as well, with which the kit's file service, its program loader and most of the protocols below use this
link and not USB. A console in
release mode (`console new --release`) starts none of the kit's modules, and says nothing here.

The kit of firmware 3.65 announces, on function 1: `0x2000`, `0x3000`, `0x11100` (second number `0x11000`, files), `0x12000`, `0x20000`
(debugger), `0x24000` (programs), `0x28000`, `0x29000`-`0x29003`, `0x2B000`, `0x2C000`, `0x2E000` and the programs' text
`0x80030000`-`0x80030007`; on function 0 the kernel's text, `0x90030080`-`0x90030083`. The kernel's text begins by itself with "up"; that of programs once
the PC has sent "start" for it.

## A controller on the PC

With DIP switch 152, in development mode, the kit does as a PS TV. Its controller driver then takes port 0 from the wireless
controllers and a television's remote, and of the console's own buttons only the power button. There is no radio here, so
`src/hw/devkit/pc_controller.*` is a PC on this link that has nothing but a controller (`CTRLP`, protocol `0x2C000`). It is there unless
`--kit-port` is given, needs switch 195 as well, and works on the machine's clock: runs with it are repeatable.

After the DECI4P header comes the length from here on (16 bits), a code (16 bits) and a number (32 bits). Code `0x10` presses:
the port, 16 as the length of what follows, the buttons as programs see them, and eight bytes of sticks: left x and y, right x and y, twice.
The answer has code `0x11`, the same number and an error, 0 for none. The kit takes port 0 alone (error 7 for another), holds what it was told
for 3600 of its samples, about a minute, and has room for one request: while an answer waits, the next one comes back behind a DCMP
error (type 3, code 3). So the controller waits for each answer, sends again what came back or had none for a second, and repeats
every 30 s what is held.

The PC comes as soon as the kit has the protocol, not when it is ready: a consumer firmware in its first setup is not ready before the end of it.
After a sleep it comes when the kit says it is awake.

## Text and programs

A packet of text has after its header: port (16 bits: `0x1000` a process, `0x8000` the kernel), kind (0 text, 2 a process has ended), a zero, process, thread, tag, time (64 bits),
length, and the text. `vitaemu-kit console --port <n>` shows it, each line with who wrote it.
