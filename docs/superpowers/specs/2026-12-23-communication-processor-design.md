# The communication processor: a development kit that is whole

Date: 2026-12-23. Status: approved under the goal of 2026-12-22. Parent: `docs/superpowers/specs/2026-12-23-kernel-threads-design.md`, whose
remark that `0xE5800000` is not worth modelling this design replaces. Plan: `2026-12-23-communication-processor.md`.

Marks: **[fw]** psp2's reconstruction of the firmware does exactly this (file and line given). **[2]** both sides, the kit's
driver and the CP's, say the same. **[file]** seen in the user's unpacked CP firmware. **[run]** seen in a run of VitaEMU
and written down in `docs/`. **[wiki]** the wiki in `Research/wiki`. **[sum]** follows from several places. **[guess]** ours to
confirm. Nothing here has been built or run.

Short names, all in psp2:

| Name | File or directory |
|---|---|
| `DR/` | `sys/internal/driver/src/` |
| `DF/` | `NGP/cp/confidential/scei/bin/dfcpm/`, the CP's bridge program |
| `CPD/` | `sys/internal/deci/driver/`, the CP's Linux drivers |
| `WIN` | `sys/internal/include/driver/dfmgr/sdio_window.h` |
| `SKBL` | `sys/internal/kernel/src/kernel_boot_loader/skbl/boot.c` |
| `TOOL` | `sys/internal/kernel/src/psp2config/vita/config/tool.txt`, the kernel's module list |

"The CP" is the communication processor; "the kit" is the Vita side of a development kit; "the PC" is the developer's.

## Intent

A console made as generated is a development kit in development mode, and stops when it looks for its CP: a read of
`0xE5800040` after 125,456,783 instructions [run]. After stage 1 it finds a CP that has no PC attached, and goes on to the home
screen. Later stages give the CP a clock and a PC side on a local TCP port, so that people who write homebrew can read
the console output and start a program from a directory of their PC.

**Recommendation: model the CP (section 5, way a). Do not emulate its computer (way b).** The default is a CP that is there,
with no PC. "No CP" cannot be the default: a kit whose CP is dead waits for it for ever.

## 1. What the CP is

| Fact | Shown by |
|---|---|
| A second computer in the kit: NEC/Renesas EMMA Mobile1-S (one ARM1176), 256 MiB of DRAM, 2 GB of eMMC, USB hub and PHY, a small PIC as board controller, a clock chip with a coin cell | [wiki] `grover.wiki` |
| It runs Linux 2.6.23.17: boot ROM, miniboot, NBL, kernel, two read-only AXFS images | [wiki]; kernel and images [file] |
| Its firmware in the user's 3.65 package is 1.3.0.1; NBL is still encrypted there, kernel and images are not | [file] `spec`, `nbl.nui` |
| At start it loads drivers for GPIO, USB device and SDIO, then runs one program: `dfcpm`, hosts on USB, target on SDIO, and the kit's console on its UART 1 | [file] `fsimage0.img/sbin/init:25-46` |
| `dfcpm` does everything this design is about; it also knows TCP in place of USB or SDIO (ports 8541 and 8542) | [fw] `DF/main.cpp:112-113, 619-664` |

### Every connection

| Connection | Between | What goes over it | Shown by | Needed |
|---|---|---|---|---|
| SDIO function 0, `0xE5800000` | CP is the SDIO host, the kit the card | the kernel's own debug protocols, a channel for each core | [2] | stage 1 |
| SDIO function 1, `0xE5810000` | same | all other debug protocols; the CP's version and clock | [2] | stage 1 |
| UART 1, 115200 | kit to CP `ttyS1` | console text | `init:46` [file]; wiring [sum] | exists, transmit only |
| UART 1, back | CP to kit, interrupt 225 | power control packets (`deci4p_sdfctl`) | [fw] `DR/dfmgr/sdfctl/uart.c:13-14` | stage 5 |
| CP `ttyS2`, 38400 | CP and syscon | text packets: version, mode, state, read and write of the 32 bytes of DIP switches | [fw] `DF/syscon.cpp` | its effect: stage 2 |
| GPIO | CP and syscon, board | request, busy and link lines; the CP can hold the kit in reset; board ID pins; lights and switches | [fw] `DF/gpio.cpp`, `spi0.cpp`, `power.cpp` | no |
| SPI | CP and PIC | power state, clock, lights | [fw] `DF/spi0.cpp` | no |
| I2C | CP and its own board | sensors, EEPROM | [fw] `CPD/i2c/cp`; which chips: not read | no |
| USB | CP and the PC | DECI packets | [fw] `CPD/usb/cp` | stage 3, as TCP |
| USB, the kit's own | the kit is a USB *device* to the PC (`dbgusb`) | the same protocols on a faster link | [fw] `DR/dbgusb/dbgusb.c` | no: switch 195 turns it off |

### Who starts first, and what the syscon is told

The CP starts first and keeps the kit off. It gives the syscon 32 bytes, the kit's DIP switches, and does it again at every reset
with the time of that moment (`DF/main.cpp:848-891`; order of the first start [sum] from 1226-1281, 1524).

| Word | What the CP writes | Read by |
|---|---|---|
| 0 | its clock plus the difference set by the user, in seconds since 1970 | the kernel's clock, when it has none of its own: `DR/rtc/rtc.c:489-506` |
| 1 | version, packed (`0x1301`); board ID from bit 16; board class from bit 24 | SKBL |
| 2 | its clock as it is, without the difference | the activation check: `post_ss_mgr/licmgr.c:141-169` |
| 3 | 0 | replaced by second_loader |
| 4-7 | the kept settings; as shipped **only switches 159 (development mode) and 128 (memory size)** (`DF/main.cpp:724-729`) | SKBL |

The kernel's own names for words 0-2 are the same (`include/kernel/sysmem/dipsw.h:14-19`) [2]. Board IDs 3 (DEM-3000H) and 4
(PDEL-1000) are also in `docs/boot/kbl-param.md`.

### The correction that decides stage 1

It looked as if real CP words would keep the kit away from the debug channel, as `--dip 32` does. **They do not.** On a kit
SKBL does two things in a row (`SKBL:451-528`):

1. if word 1 is zero it ORs in a set of defaults, 159 among them;
2. **whatever word 1 is**, unless switch 203 is on: with 159 on it turns *on* 192-194, 197-201, 204, 206, 212 and 228, and 210 on
   this memory size; with 159 off it turns them all *off*. 253 goes on in both cases.

So the debug channel belongs to *development mode*, not to a missing CP. The example words in `docs/boot/kbl-param.md` agree bit for
bit with this list, 192-194, 197-201, 204, 206, 210, 212, 228 and 253, which is a check from a second source. Hence:

| Console | What it is | Debug channel |
|---|---|---|
| as generated | a kit in development mode that the CP has not told anything yet | used |
| with a CP's true words | a kit in development mode; **the same switches as above** [sum] | used |
| `--dip 32` | a kit in **release mode**: a state every kit can be put in | not used |

`--dip 32` is therefore honest as it stands. Its word 1 is not (a CP of version 0.0.0.1); stage 2 gives it true words. It also is the way out if
stage 1 takes longer than planned: the same mode as default would need a few lines. Section 7 says why not to begin with it.

## 2. The debug SDIO blocks

Each is 64 KB, a function of an SDIO card: shared memory with mailboxes. The kit works on it as memory, the CP through SDIO commands.
`WIN:1-126` against `CPD/sd/cp/sdio.c`; the offsets, bits and orders below are [2] unless marked.

| Offset | Name | Behaviour |
|---|---|---|
| 0x040 | card information valid | storage. Function 0's driver reads it first and writes only if it is not 1; function 1's writes 0, then 1. 0 before sleep |
| 0x100 + 0x10 n | control of channel n | the kit writes a mail; the bits stand until the CP takes them, then read 0 |
| 0x108 + 0x10 n | status of channel n | the CP sets bits; the kit writes ones to clear them |
| 0x140 | interrupt pending, a bit for each channel | read only, by function 1's interrupt handler |
| 0x400-0x7FF | card information | storage, byte writes |
| 0x800 + 0x100 n | window from CP to kit | descriptor 16 bytes, reply at +0x10, data at +0x20 |
| 0xC00 + 0x100 n | window from kit to CP | the same |
| 0xFFE8-0xFFF4 | bus error log | not touched in a normal start [sum]; stops the run |
| 0x0 in function 1, as a DMA address | FIFO | DMAC6 with a fixed address: out in stage 1, in in stage 3 |

| Control bit | Meaning | Status bit | Meaning |
|---|---|---|---|
| 0x2 | kit's descriptor is there | 0x1 | first part of a message |
| 0x4 | kit's data is there | 0x2 | CP's descriptor is there |
| 0x20000 | the reply is there, send | 0x4 | CP's data is there |
| 0x40000 | the data was read | 0x1000 | error |
| | | 0x20000 | descriptor taken, send |
| | | 0x40000 | data taken |

| | Function 0 | Function 1 |
|---|---|---|
| Driver | `sdbgsdio`, by `psp2bootconfig` | `dbgsdio`, from the module list |
| Switch | 193, and the kit is none of CEX, DEX, Diag (`psp2bootconfig/bootconfig.c:83-90`) | 194 |
| Channels | 4, one for each core | 2, the first is used |
| Interrupts | 176-179, each for its core | 184 (185 for the second) |
| Longer than 0xE0 bytes | pieces of 0x100 through the window | DMAC6: channel 0 out, 1 in, blocks of 64 |
| Reset and clock | `0xE3101040`, `0xE3102040`, by SKBL (`SKBL:655-658`) | **`0xE3101044`, `0xE3102044`, by the driver. `Pervasive` does not have these two yet: the next stop after the block itself** |

### The four transfers

- **Kit to CP, up to 0xE0 bytes.** Descriptor {offset of the data, size, 2, 0x100}, data at +0x20, control = 2. The CP takes both and sets
  status 0x40000. The kit clears it.
- **Kit to CP, longer (function 0).** Descriptor, control = 2, status 0x20000; then for each 0x100 bytes the window is filled, control = 4, status
  0x40000. Function 1: status 0x20000, control = 4, DMA, then the kit waits for control bit 4 to read 0.
- **CP to kit, up to 0xE0 bytes.** {size, flags with 2} and data at +0x20, status 7 (6 if it continues a message). The kit clears the bits
  and answers with control = 0x40000.
- **CP to kit, longer.** Status 3; the kit's reply {offset, size, flags, 0x100} and control = 0x20000; then data and status 4 for each piece,
  answered with 0x40000. Function 1 by DMA: status 4 once, no answer at the end.

### No PC, and no CP

**The kit has no timeout.** `sdbgsdio` turns in a loop until the status bit comes (`DR/sdbgsdio/sdbgsdio.c:84-92`), with nothing else to
run on that core. The first send comes at once, in `sceSDfMgrModuleBoot` (`DR/dfmgr/sdfmgr/sdfmgr.c:752-755`). This is the endless wait at
`0xE5800108` of `Research/m5-emmc-from-the-arm.md`. So:

| CP | PC | What the kit sees |
|---|---|---|
| dead or not fitted | any | waits for ever in the kernel's start [sum] |
| there | none | every transfer completes; to each "I am ready" comes "connection down"; the CP answers questions meant for itself; the rest is dropped |
| there | there | the same, with "connection up", and packets pass both ways |

## 3. What is said over them

All packets are DECI4P: size (24 bits), version 0x40, source, destination, protocol, a zero word, then the protocol's own data
(`include/driver/dfmgr/deci4p.h:14-28`).

### Protocols, and what a CP without a PC does

| Protocol | Who | CP without a PC | Shown by |
|---|---|---|---|
| 0x100 DCMP | each link's manager | to power kind 0 or 1, state 1 ("ready", "ready again"): **type 0, code 1, "down"**. To an echo: the echo. The others, 0xF ("this node is up", the first packet of all) among them: no answer | `DF/handlers.cpp:1766-1839` |
| 0x3000 CPUP | the CP itself | answers always. Request code + 1 | `DF/cpup.h:14-30`, `handlers.cpp:760-825, 941-974, 1983-2044` |
| 0x2000 TSMP | the kit's settings, kept by the CP too | asks the kit for its settings when the protocol appears (type 6, code 4), and keeps what comes. **The kit does not need the question**: after 0.5 s it goes on and sends what changed by itself, with the link down, in packets of up to about 28 KB; these notices (type 6) need no answer | `handlers.cpp:1118-1158`; `DR/dfmgr/tsmp/tsmp.c:931-980, 1070-1151, 1371-1479` |
| 0x90030080-83 | the kernel's text, one for each core | takes it; nobody reads it | `handlers_receive_all`, 1841-1878 |
| 0x4000 | not known; the kit may send it with the link down too | a packet of it stops the run | `dfmgr.c:626-630` |
| all others | the PC | cannot come: the kit refuses to send while the link is down | `DR/dfmgr/dfmgr/dfmgr.c:626-655` |

**CPUP is the second place where a kit can hang**: the kit waits for the answer for ever (`DR/dfmgr/cpup/cpup.c:206-236`), and the CP is
always there to give it. It has requests for the version (0x00), the clock (0x10 read, 0x12 set), the serial number (0x14), a command (0x0E)
and firmware updates (0x02-0x0C).

When a PC arrives, every link gets DCMP code 0, "up", and when the last one leaves, code 1 (`handlers.cpp:1289-1330`). Protocols that asked
for it start with the link; for the others the PC sends DCMP code 4.

### The kit's modules after the blocks

In development mode the list has about 20 more modules (`TOOL:28-141`). What the readings show:

| Module | What it touches | Expected |
|---|---|---|
| `sdfmgr` with switch 228 | clears 6 breakpoints and 4 watchpoints in CP14 and sets bit 15 of the debug control register; maps four debug pages from `0xE3310000`, does not read them at start (`sdfmgr.c:683-721`) | Unicorn's Cortex-A9 has these registers as storage (`helper.c:5675, 6128-6200`): goes on |
| `sdfctl` | UART 1's receive interrupt; sends a packet in binary over the console's line | `Uart` may stop at a register it lacks. A failure of the module itself is passed over: the `-` in the list (`sysstatemgr/confreader.c:883`) |
| `dbgsdio`, `dfmgr`, `cpup` | function 1 | stage 1 |
| `dbgusb` | the USB device controller, waits for a cable | the controller is modelled as far as `--dip 32` needs it |
| `loadp`, `drfp`, `ttyp`, `dbgp`, `userp`, `vcp`, `tmcp`, `ctrlp`, `rdrfp` | dfmgr only, at start [sum]; not read to the end | go on |
| `pamp`, `pamgr`, `dtracep`, `syslibtrace` | performance and trace hardware: `dtracep` maps the A9's private timers | **not known until run**: `0xE50D0000` may be here |

`net_ps_dev` and `gpucoredump` are in the list too and were not read.

## 4. The clock and the activation

- The kit asks CPUP for the seconds (`post_ss_mgr/rtcmgr.c`); it accepts times from the start of 2010 to the start of 2038.
- The activation check takes word 2 as "is there a CP clock at all": zero gives "not activated" without looking further (`licmgr.c:141-169`). With a time
  it asks the secure processor, with the activation files of this console. There are none, so the true answer is again **"not activated"**, now for the true reason.
  Whether the flat-battery text goes away: [guess], stage 2 shows it.
- The CP keeps an expiry date that the kit tells it (`TSMP`), and may carry a key with "set clock". **Neither is modelled.** No activation file, no expiry
  and no key is made, kept or answered. A request that carries a key stops the run with its name, not its content.
- The model's clock is the PC's clock at the start of the run plus the machine's own time, or a time given on the command line. Tests always give one, so that
  they repeat. The run's report says which time it began with.

## 5. The two ways

| | (a) A model of the CP | (b) The CP's own Linux |
|---|---|---|
| What it is | about 800 lines for no PC, 2,300 with the PC side | an EMMA Mobile1-S: ARM1176, interrupt controller, timers, 3 UARTs, SD/MMC and SDIO hosts, GPIO, SPI, I2C, DMA, USB device, clock chip, PIC |
| Firmware | none | kernel and images are readable; **the boot loader is encrypted**, so we would write a loader of our own; an eMMC image with a settings partition |
| Brings | the home screen in development mode; console text; starting programs | exact answers of `dfcpm`; the CP's updates; Sony's PC tools, only with a USB device that Windows can see |
| Cost | the lines above | [guess] 6,000 to 10,000 lines, and a second ARM machine to run always |
| Speed | nothing to run | a fifth ARM core with its own Linux |
| Risk | our answers differ from the CP's where we did not read | large, late, and the PC side is still to be written |
| Checks | both sides' sources say the same, and the kit's own driver runs against it | itself |

**(a).** The kit's drivers and protocols are the firmware's own in both ways; only the other end of a cable is ours. Everything (b) adds
is behind that cable. (b) stays possible: its SDIO host would sit where `DebugSdio::Partner` is.

What we cannot serve in either way without a USB device for Windows: Sony's Target Manager. It is the only owner of the
connection to a kit, for all of Sony's tools (`SDK_Tools_Internals_Guide.md`, section 3).

## 6. The model

```
 ARM --- DebugSdio (two: function 0 with 4 channels, 1 with 2)      registers, windows, handshakes, interrupts
              | whole packets
            Cp                                                      DCMP, CPUP, the clock, which links are up
              | whole packets, only with a PC
            KitPort  (127.0.0.1)  --- vitaemu-kit                   console text, LOADP, a file server for host0:
```

- **`DebugSdio`** knows nothing of protocols. It joins pieces to messages of up to 0x11000 bytes and cuts them. It gives a message
  to the partner when complete, and holds a queue for each channel towards the kit; the next one goes when the last is acknowledged.
- **The CP takes a mail as it is written.** The status bit stands before the kit's next instruction. This is allowed, since the kit only waits for a level.
- **The CP speaks after a set time** (0.1 ms on the machine's clock), by the scheduler, never inside the kit's own write. So an answer cannot come
  before the kit has finished its send.
- **Interrupts** are levels: line 176 + n (184 + n) is up while the low 16 bits of the channel's status are not zero. 0x140 shows the same.
- **Unknown things stop the run**: an offset not in section 2, a control bit not in the table, a descriptor longer than the largest message, a DCMP type, a CPUP code not
  answered, a TSMP message that is not a notice. A packet for a PC that is not there is *not* unknown: it is dropped, as the CP does, and shown in the trace channel `cp` by protocol, code and size.
- **`KitPort`** speaks what `dfcpm` speaks over TCP: plain DECI4P packets, the length in the header (`DF/tcp.cpp:664-700`). It listens on
  127.0.0.1 only, and only when asked. Packets are taken between slices. Without `--kit-port` nothing of it exists and runs repeat; with a PC
  they do not, and the report says so.

### Starting a program, the kit's own way

1. The PC connects; the CP says "up"; `loadp` and `drfp` are ready. **Switch 195 must be on**: without it `loadp` and `drfp` register for the
   kit's USB link when that driver is there (`loadp.c:2275`, `drfp.c:430`, `dfmgr.c:550-555`). SKBL leaves 195 as the CP set it.
2. PC to kit, protocol 0x24000, command 0: flags (debug, suspended), attributes, priority, stack, arguments, a path `host0:...`, a launch parameter for the
   application manager (`loadp.c:137-146`). The answer has the process, its main module and segments.
3. The kit reads the file through protocol 0x11100: open, stat, read in pieces of up to 64 KB, close, directories (`DR/dfmgr/drfp/drfp_internal.h:43-62`).
   Errors are 0x11000 + a Linux error number.
4. Its text comes as protocols 0x80030000 and up, with port, process and thread (`DR/dfmgr/ttyp`).

**What the kit accepts is the kit's decision.** The path rule allows `host0:` (`loadp.c:978-983`), a start *without* the application manager needs QA
flags (1207-1212), and the SELF passes the authentication module as always. Whether a kit that is not activated starts a debug SELF from
`host0:` is **not known** and the largest question of stage 4. If it refuses, the tool shows the kit's own error. No check is patched, no flag set to get around it.

## 7. Risks

| Risk | Weight | How it shows |
|---|---|---|
| The modules after the blocks touch more hardware | high | stage 1, step 5: further stops. Each is a block to read about; the plan has a limit and a way out |
| A kit that is not activated refuses programs from the PC | high for stage 4, none for 1-3 | first step of stage 4, by hand |
| The kit asks the CP something we did not read | medium | the run stops with the protocol and code |
| `sdfctl` puts binary into UART 1's text and its receive side is needed | medium | the console text has a few escaped bytes; a stop in `Uart` |
| TSMP sends its settings in the first start: the first long messages, and the only ones by DMA without a PC | medium | stage 1 has DMAC6's way out for this. A stop in `Dmac` if the form is another |
| A program looks for `host0:` with no PC | low | five tries, 0.5 s apart, the first time; then "no such device" at once (`drfp.c:19-21, 500-519`) |
| Development mode is slower: text over UART and SDIO, asserts, debug memory partition | medium | time to the home screen against `--dip 32` |
| Word 1 zero is read as something else by a later module | low | stage 2 removes the case |

Why not make release mode the default and be done: homebrew needs development mode, the kit as shipped is in it, and STANDINS 41 and 77 made this
console a kit on purpose. It would hide the missing part, not supply it.

## Out of scope

Sony's PC tools; USB between CP and PC; updates of the CP's firmware (CPUP 0x02-0x0C stop the run); the debugger protocols (they pass to the PC like all others, but
we write no debugger); lights, sensors, power button; the CP's log and event store; activation in any form.

## 8. Assumptions to record in STANDINS.md

The last row there is 126 today. Row 62 changes in stage 2: "the console has no CP" ends.

1. The console has a CP with firmware 1.3.0.1 and board ID 4 (PDEL-1000), board class 0, and it is ready before the kit starts.
2. The CP takes each mail at once, and speaks 0.1 ms later.
3. The interrupt lines follow the low 16 status bits, not 0x20000 and 0x40000. The driver switches the line off while it waits for those, which fits either way.
4. Control reads 0 as soon as the CP has taken the mail.
5. The windows and card information read back as written; bytes, halfwords and words are all allowed; all is zero at reset.
6. The CP's driver version, which it leaves in the windows at its start, is not there: the kit is not seen to read it.
7. Reset and clock of the function (`0xE3101044`, `0xE3102044`) are storage without effect, like port 0's.
8. The CP never asks for the kit's settings (a real one does), takes the notices that come and keeps nothing of them.
9. The CP sends nothing on UART 1.
10. The CP's clock is the PC's, or the time given; the difference set by the user is kept with the console.
11. Until stage 2: words 0-2 are zero though there is a CP; a kit that has not been told yet.
12. The debug pages at `0xE3310000` are mapped by the kernel and not modelled; an access stops the run.

## 9. Notes for the user

- `Research/wiki/grover.wiki` **is tracked by git and holds cipher key values in plain text**. That is against this project's own rule. Nothing of it is repeated here.
  So do the notes and the `keys` directory beside the unpacked CP firmware, outside the repository. The user decides what happens to the page and to its history.
- `docs/boot/kbl-param.md` describes only the first of SKBL's two steps. Its text on switches needs the second (section 1), and 206 and 212 in the list.
