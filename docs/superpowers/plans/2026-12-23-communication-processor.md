# The communication processor and the debug SDIO blocks. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the main session (the
> user's decision). No implementer or reviewer agents and no advisor calls. Steps use checkbox (`- [ ]`)
> syntax. "Order" at the end says what can be done at the same time in separate checkouts.

**Goal:** a console made as generated finds its CP and reaches the home screen; then its CP has a clock; then a PC can read the console
text and start a program from a directory, over a local TCP port.

**Architecture:** `DebugSdio` is the block the ARM sees and passes whole packets. `Cp` answers as a CP with no PC attached. `KitPort` is
the PC side, there only when asked for. `vitaemu-kit` is the PC's tool: console text, LOADP, a file server for `host0:`.

**Tech Stack:** C++20, MSVC, Winsock for stage 3. No new dependency.

**Spec:** `2026-12-23-communication-processor-design.md`. Facts: psp2 (read, never copied).

## Global Constraints

- No Sony code, firmware bytes, key bytes or text printed by the firmware in the repository, documents, tests, logs of tests or messages.
- No activation data is made, kept, changed or answered. No signature check and no guest code is patched. If the kit refuses, it refuses.
- No silent tolerance: an unknown register, mail, protocol message or DMA form stops the run and names itself. Each assumption of the design's section 8 gets its row in
  `docs/STANDINS.md` with the stage that brings it in.
- One host thread for the machine, repeatable: without `--kit-port` the same input gives the same instruction counts.
- The port listens on 127.0.0.1 only. The file server never leaves its directory.
- At most 8 compile jobs; every command under a timeout; one console at a time.
- Each test is seen to fail once, with the code broken. The suite passes with and without the firmware files.

## Files

| File | What | Stage | Lines, about |
|---|---|---|---|
| `src/hw/devkit/debug_sdio.{h,cpp}` | windows, mails, messages, interrupts | 1 | 330 |
| `src/hw/devkit/cp.{h,cpp}` | DCMP, CPUP, TSMP notices, links, clock | 1, 2 | 260 |
| `src/hw/devkit/deci4p.h` | the header, protocol numbers, building and reading | 1 | 70 |
| `src/hw/soc/dmac.{h,cpp}` | a tag whose one end is a device's FIFO | 1, 3 | 80 |
| `src/hw/soc/pervasive.cpp` | reset and gate 0x44 | 1 | 2 |
| `src/machine/vita_machine.{h,cpp}` | two blocks, interrupts 176-179, 184-185, DMAC6, the CP | 1 | 60 |
| `src/console/console.{h,cpp}`, `src/machine/run_command.{h,cpp}`, `tools/*/main.cpp` | CP words, `--cp-time`, `--release`, `--kit-port` | 2, 3 | 170 |
| `src/hw/devkit/kit_port.{h,cpp}` | TCP | 3 | 250 |
| `tools/vitaemu-kit/*.cpp` | the PC's tool | 3, 4 | 900 |
| `src/hw/soc/uart.{h,cpp}` | receive side of UART 1 | 5 | 80 |
| `tests/tests_devkit.cpp`, `tests/tests_kit_tool.cpp`, changes in `tests_skbl.cpp`, `tests_m2.cpp` | | all | 1,300 |

About 2,200 lines of code and 1,300 of tests, by estimate.

---

## Stage 1: the default console reaches the home screen (about 800 lines, 550 of tests)

Independent of all other stages. The CP is there and has no PC.

### 1. The block (test first)

- [ ] `DebugSdio(function, channels, Scheduler&, Diagnostics&)`, with `on_message(channel, Bytes)`, `send(channel, Bytes)`, `on_interrupt(channel, bool)`. Registers: design section 2.
  Tests in `tests_devkit.cpp`, with the test playing the ARM's part, register by register:
  - `debug_sdio_short_out`: 1, 0x20 and 0xE0 bytes; status 0x40000; control reads 0; the message arrives whole.
  - `debug_sdio_long_out`: 0xE1, 0x100, 0x130 and 0x11000 bytes in pieces.
  - `debug_sdio_in`: short and long to the kit; a second message waits for the first's 0x40000; statuses 7, 6 and 3 then 4.
  - `debug_sdio_both_ways`: the CP has a message while the kit is in the middle of a long send; neither is lost.
  - `debug_sdio_interrupts`: each channel's own line; it falls when the low 16 bits are cleared; 0x140 agrees.
  - `debug_sdio_unknown_stops`: another offset, an unknown control bit, a length over 0x11000, the bus error log.
- [ ] A message that is not a whole DECI4P packet (the header's size against the length) stops the run.

### 2. The CP without a PC

- [ ] `Cp`: DCMP power kind 0, state 1 ("ready") and kind 1, state 1 ("ready again") are answered on the link they came from with type 0, code 1, 0.1 ms after the send. Kinds 0xF and 0xE ("this node is up"), which come
  first, get **no** answer, so the kernel goes on sending its text until "ready". DCMP echo. Other power states and protocol notices: only traced. Tests `cp_says_down` (and says nothing to 0xF), `cp_echoes`.
- [ ] CPUP: version (error 0, 0x01000700, firmware 1.3.0.1, board ID 4, recovery version and flag as the CP gives them: read `DF/handlers.cpp:760-825` once more for these two) and clock read (raw
  or with the difference). The answer is the request's header with source and destination exchanged, code + 1 and the same sequence number. All other codes stop the run. Test `cp_answers_cpup`, `cp_unknown_cpup_stops`.
- [ ] TSMP: type 6 notices are taken; anything else stops. Kernel text (0x90030080-83) is taken. Test `cp_takes_notices`.
- [ ] The clock is a constant given to the constructor plus the machine's time. In stage 1 the machine gives a fixed date; stage 2 makes it real.

### 3. The wiring

- [ ] `VitaMachine`: `armmap::debug_sdio0/1`, 64 KB each; lines 176 + n and 184 + n through `gic_->set_line`; `wake_ends_slice` when the CP sets an event.
- [ ] `Pervasive`: 0x1044 and 0x2044 in `is_skbl_block`. Test: extend `pervasive_skbl_registers`.
- [ ] `Dmac`: controller 6, target fixed (length flag 0x40000000), command 0x00100000, block 64: the source is read and given to function 1. The device clears control bit 4 when it has all of it.
  The padding to whole blocks is cut by the descriptor's size. Test `dmac_to_debug_sdio`; the other forms still stop (`dmac_copies_and_fills` unchanged).

### 4. The first run

- [ ] A run of the default console with a time limit. Expected: past `0xE5800040`, the modules of the design's section 3, the logo.
- [ ] Trace channel `cp`: link, protocol, code and size of each packet. No text of the firmware in it.

### 5. What comes after, one stop at a time

- [ ] For each further stop: which module, which block, what its driver expects; then a small honest model with its STANDINS row. Candidates, in the order of the module list: UART 1's registers (`sdfctl`), the performance and
  trace blocks (`pamp`, `pamgr`, `dtracep`; `0xE50D0000`), the debug pages at `0xE3310000`, the USB device controller (`dbgusb`), the A9's private timers.
- [ ] **Limit: three blocks or 400 lines beyond this plan.** Then stop and ask the user: go on, or make new consoles in release mode until it is done (stage 2's `--release`, a few lines).

### 6. Tests and documents

- [ ] `tests_skbl.cpp`: `kDefaultEnd` (line 42) and its four uses end at the bus fault today. They need another end: the same instruction count for all variants, chosen after the block (for example the first
  picture, or a set number of instructions within `kLimit`). `skbl_same_run` must still compare the digests of all variants: slices 1, 16 and 4096 and the fresh core show that the mailboxes do not depend on slices.
- [ ] `docs/hardware/debug-sdio.md` (new); `docs/boot/kernel-start.md` (steps, table); `docs/boot/kbl-param.md` (SKBL's second step, switches 206 and 212); STANDINS rows 1-9, 11 and 12 of the design.
- [ ] Compare the time to the home screen with `--dip 32`. If the kernel's own work is much more, say so in the README.

**Done when** the default console shows the home screen in a run without any DIP switch, twice with the same instruction count; `--dip 32` still does, with the count it had before; and the suite passes with and without firmware.

## Stage 2: the CP tells the kit who and when it is (about 200 lines, 200 of tests)

- [x] `Console`: at the start of a run the CP writes words 0-2 of the scratchpad: seconds, 0x1301 and board ID 4, raw seconds. The rest of the switches stay as the console has them.
  - All words zero (a console as generated): 159 and 128 are put in, as the CP is shipped.
  - Switches in 32-95 set by hand: refused from now on with a message that names `--release`; a console that has them gets the true words. What `--dip 32` meant, no 159, stays: it *is* release mode.
- [x] `vitaemu-fw console new --release`: 159 off, nothing else. `--dip` for 128-255 as before.
- [x] `--cp-time <seconds since 1970>`; without it the PC's clock. The report says which. The kept difference (CPUP "set clock", bit 0 off) goes into the console's directory. A "set clock" with a key stops the run.
- [x] Tests: `console_cp_words` (both kinds of console, with and without `--release`), `cp_clock_runs`, `cp_clock_set`; all tests that boot give a fixed time. **Instruction counts change here** (`console_dip_switches`, the skbl tests): expected, once.
- [x] Check in a run: the switches the kernel sees in development mode are the same as in stage 1, but for words 0-2 (the design says so from the source). The date and time screen: does the shell still ask?
- [x] The shell's activation text before and after. Expected: "not activated" still, the battery text perhaps gone. Write down what is seen, whichever it is.
- [x] STANDINS: row 62 rewritten, rows 1 and 10 of the design.

**Done when** the console's clock is the PC's at the first start without anyone setting it, a run with `--cp-time` repeats, and the activation is still "not activated".

**Done, 2026-12-23.** The date page no longer comes: the home screen is there after 10 s, with the PC's time. The red text changed from the battery's to the true one, that the kit
was never activated; the system's applications start as before. Differences from this plan: `--dip` refuses 0-95, not 32-95 only; a time that the kit sets
lasts as long as the run and is not kept with the console (nothing in the firmware was seen to set one); a restart within a run finds the words of the first start.

## Stage 3: a PC on a TCP port; console text (about 650 lines, 350 of tests)

- [x] `KitPort`: `vitaemu run --kit-port <n>`, 127.0.0.1, one PC at a time; a second is refused. The socket's thread only fills and empties two queues; the machine looks at them between slices, and every millisecond of its own time while idle.
- [x] `Cp` with a PC: on arrival DCMP "up" to each link, on leaving "down". Packets for others pass both ways, by protocol and link as `DF/route.cpp` does (read it first). The CP keeps answering CPUP itself. `KitPort` closes on a bad header.
- [x] `DebugSdio` and `Dmac`: long messages to the kit on function 1, DMAC6 channel 1 with a fixed source (length flag 0x04000000, command 0xA000). Test `dmac_from_debug_sdio`, round trips of 0xE1, 0x1000, 0x1001 and 0x11000 bytes.
- [x] With the PC attached and the console asleep or stopped the port stays open and says nothing.
- [x] Switch 195 is put in when `--kit-port` is given, so that `loadp` and `drfp` use this link. Document that it changes the run.
- [x] `vitaemu-kit console`: prints the text of protocols 0x80030000 and up and of 0x90030080-83, with core or process. Escapes control bytes. `--log <file>`.
- [x] Tests: `kit_port_local_only`, `kit_port_connects` (a fake kit, no firmware), `kit_port_bad_packet`, `kit_tool_text`; one with firmware: the text over SDIO holds at least one line, and none is printed by the test.

**Done when** a second window shows the console's text while it starts, closing it does not disturb the console, and a run without the option has the count it had before.

**Done on 2026-12-23.** No thread: the port is asked without waiting, once in each millisecond of the machine. The text of programs has to be started by the PC, that of the kernel starts by itself. A kit starting up gives 120 lines in 12 seconds. A console in release mode gives none. A run without the option: 2,978,583,470 instructions, as before.

## Stage 4: start a program from the PC (about 650 lines, 350 of tests)

**4a needs nothing but the packet formats. 4b needs stage 3.**

- [x] **4a, the file server** for protocol 0x11100 (and its second number 0x11000): open, close, read, write, stat, directories, create, remove, rename, truncate (`DR/dfmgr/drfp/drfp_internal.h`). Read only unless `--write` is given. Paths: no `..`, no drive, no absolute
  path, no link that leads out; checked after the path is resolved. Errors as 0x11000 + number. Reads in pieces of 64 KB, numbered. Tests against a fake kit: `drfp_reads`, `drfp_pieces`, `drfp_stays_inside`, `drfp_read_only`, `drfp_directories`, `drfp_unknown_code`.
- [x] **4a, LOADP**: spawn, kill, and the notices about processes and modules. Test `loadp_spawn_packet`: the fields, padding of arguments, the reply, an error reply.
- [x] **4b, first by hand:** which SELF does a kit that is not activated start from `host0:`? Try a homebrew SELF made with VitaSDK's own tools, through the application manager. Write down the kit's error if it says no. **No way around a refusal is built**: if it is one, stage 4 ends with the file
  server and a clear message, and the user decides what comes next.
- [x] **4b:** `vitaemu-kit run --dir <directory> host0:/eboot.bin [arguments]`: connects, starts, serves files, prints the program's text, returns its exit code; Ctrl+C kills the program.
- [x] A page `docs/kit.md` for people who write homebrew: how to make the console, start, limits (no debugger, not Sony's tools).

**Done when** a homebrew program in a directory of the PC starts with one command, reads a file of its own from `host0:` and prints a line that the tool shows; or the kit's refusal is documented.

**Done on 2026-12-23, with a refusal.** The kit takes the order, looks the program up on `host0:`, reads it in pieces of 64 KB, and its secure kernel then says
0x800F0B3A: development programs only on an activated kit (loader's error 0x30019). Written down in `docs/kit.md`. Found on the way: the PC has to start the
file service and the loader with DCMP before they answer. What comes after a start is tested against made-up packets only. What comes next is the user's decision.

## Stage 5: sleep, and the rest of the line (about 250 lines, 200 of tests)

- [x] Sleep and wake: power states 0x80, 0x81, 0x8E and 0x8F; the link must be down before the kit sleeps (`dfmgr.c:1096-1119`); after waking, card information again, "resumed", "up" or "down". The kernel's side waits for a limited number of turns (`sdfmgr.c:201-232`).
- [ ] (Not seen to be needed.) UART 1's receive side and interrupt 225, `sdfctl`'s packets with their four bytes in front; they leave the console's text. Only if something is seen to need it.
- [ ] (Not seen to be needed.) TSMP's question for the settings; the CP keeps what it gets, as names and values, without the activation's.

**Done when** a console goes to sleep and wakes in development mode with and without a PC.

## Not planned: the CP's own Linux

Way (b) of the design. If it is wanted for its own sake, it starts with a loader of ours for the kernel and the two images, an ARM1176 with
interrupt controller, timer and UART up to a shell on the CP's console (no kit attached), and only then the SDIO host in place of `Cp`. The interface of `DebugSdio` is
made of whole packets; for (b) it would need the CP's side of the registers as well.

## Order

Stage 1 first, alone: it is what users meet. Then 2, 3, 4b, 5.

At the same time, in separate checkouts:

| With | Can run | Common files |
|---|---|---|
| stage 1 | **4a** (`tools/vitaemu-kit`, `tests_kit_tool.cpp`) | `CMakeLists.txt`; `deci4p.h` first, in a commit of its own |
| stage 1 | the part of stage 2 in `src/console` and the tools | `CMakeLists.txt`, `tests_skbl.cpp`: merge stage 1 first |
| stage 2 | stage 3's `KitPort` and `vitaemu-kit console` | `cp.cpp`, `run_command.cpp`: small |

Stages 1 and 3 must not overlap: both change `debug_sdio.cpp`, `dmac.cpp` and `cp.cpp`. Only one of the checkouts runs a console at a time.
