# The eMMC from the ARM, and the kernel's 13 core modules

Date: 2026-12-22. Status: approved and built 2026-12-22.

Parent: `2026-12-21-vitaemu-design.md`. This is the storage part of its milestone 6, done
before milestone 5 (the syscon chip). Evidence: `Research/m5-emmc-from-the-arm.md` (what the
runs showed) and `Research/m6-sdif-from-psp2.md` (what psp2 says).

## Intent

Today the boot ends at 0xA9, at the first register of the SD host controllers. After this
work the non-secure kernel loader reads the eMMC itself, the real secure_kernel decrypts what
it reads, and Sony's kernel starts: the boot configuration module and the 13 core modules
(memory, exceptions, interrupts, bus errors, timers, access control, threads, DMA, the secure
module proxy, authentication, processes, files, modules).

## What the user decided (2026-12-22)

- This work comes next, with the syscon chip designed at the same time.
- The scope is all 13 core modules, not only the first read or the first module.

Everything else in this document is the author's call.

## Goals

- On both test consoles the 13 core modules start. Real code does everything: the loader's
  eMMC driver, `kprx_auth_sm` on the Cmep, the modules.
- Every register the ARM touches on the way is modelled on purpose, and nothing else is.
- Runs stay repeatable, with the same digest at every slice length and with `--arm-fresh`.

## Non-goals

- Threads. The kernel starts its threads after the 13th module. The timer alarm they need is
  where the `--dip 32` console will stop.
- The device modules (`lowio`, `syscon`, display, ...). They start after the threads.
- The development kit's debug hardware at `0xE5800000`, where the default console will stop.
- Counting timers, DMA transfers, VFP exceptions. The 13 modules set these blocks up and do
  not use them, so there is nothing to test a model against yet.
- Writing to the eMMC, SD cards, game cards, the real time a card takes.

## Anti-goals

As in milestone 4: no patched guest code beyond STANDINS 6, and no register that is accepted
only because nobody modelled it. The throwaway trial had a catch-all for unknown registers.
It is not part of this design, and the last trial runs did without it.

## Constraints

As in milestone 4: Windows and MSVC first, C++20, no Sony code, keys or firmware (its serial
text included) in the repository, firmware tests only with the `VITAEMU_*` variables set.

## Approaches

1. **The registers the real run touches, a stop at everything else** (chosen). Every address
   below was seen in a run. A block that is only set up gets a small model that takes the
   settings seen and stops at any other. The next piece of work then starts from a clear
   stop. Against: threads will need the timers extended at once.
2. **Whole devices now**: counting timers with interrupts, a DMA controller that copies.
   Nothing in this part of the boot would exercise them, so their details would be guesses
   that look tested. They belong to the work that needs them.
3. **Plain storage for whole blocks.** Quickest, and what the trial did. Rejected: it hides
   the first real use of a block, which the anti-goals rule out.

## What happens after 0xA9

Seen in the runs unless marked.

1. NSKBL resets and clocks the three SD controllers through pervasive, clears controllers 1
   and 2, which have no card, and identifies the eMMC on controller 0. It asks first as if it
   were an SD card (CMD8, CMD5, CMD55) and expects no answer.
2. It reads os0 with CMD23 and CMD18 through ADMA2. No write.
3. Every module goes to the Cmep for decryption. SKBL loads `kprx_auth_sm` there, and from
   then on the two sides also use a second pair of mailbox words, about 190 messages each
   way. The secure module runs on today's Cmep model unchanged.
4. All modules are loaded first. Then the 13 core modules start in order; then, on the default
   console, the kit's debug modules; then threads; then device modules (the order after the
   13 is psp2's).

Controller 0 is one object on both processors' buses. The loaders do not use it at the same
time: second_loader is finished with it before the ARM starts.

## Parts

### Storage

| Part | Change |
|---|---|
| `Pervasive` | six more storage words: `+0x110`, `+0x114`, resets `+0x10A4`, `+0x10A8`, clock gates `+0x20A4`, `+0x20A8` |
| `Sdif` | controller 0 also on the ARM's bus at `0xE0B00000`; two more without a card at `0xE0C00000` and `0xE0C10000`. No new register |
| `EmmcCard` | CMD5, CMD55, and CMD8 in the idle state get no answer, as from a real MMC card, so the controller reports a command time-out. CMD6 may write byte 175 (erase group size) as well as 183 and 185 |

A DMA table that points outside RAM stops the run, as now.

### Mailbox

One pattern for each pair of words; word 0 exists already.

| Word 1 | Cmep's side | ARM's side |
|---|---|---|
| `+0x04`, Cmep to ARM | a write sets the word | a write clears its ones. Not 0: interrupt 201 |
| `+0x14`, ARM to Cmep | a write clears its ones. Not 0: interrupt channel 9 | a write sets its ones |
| `+0x44` | clears the Cmep's own word | |
| `+0x54` | | clears the ARM's own word |

- Interrupt 201 is not a guess: core 3 took it once for each of the 190 messages.
- Words 2 and 3 carry nothing in either run. The Cmep clears its own once with all ones
  (`+0x48`, `+0x4C`); the ARM does the same (`+0x58`, `+0x5C`) and writes 0 to `+0x18` and
  `+0x1C`. Exactly those writes are taken. Anything else on words 2 and 3 stops the run, so no
  interrupt number has to be guessed for them.
- `+0x40`, today "a write-only register of unknown purpose", is the same thing for word 0.
  Its page and its row in STANDINS change; its behaviour stays "all ones only".

### Blocks that are only set up

| Block | Taken | Anything else |
|---|---|---|
| VFP interrupt registers, one page a core from `0xE3320000` | writes to `+0x000` (which VFP exceptions trap; 0x87 seen) and `+0x100` (trace control; 1 seen), kept | stops, reads included |
| Long timers 0-4, `0xE20B1000`-`0xE20B5000` | 0 to the count, limit and value words and to control; 3 to `+0x18`, which clears the interrupt | stops, starting the timer included |
| Word timers 0-6, `0xE20B7000`-`0xE20BD000` | the same, with their own offsets: 0 to `+0x00`-`+0x0C`, 3 to `+0x14` | the same |
| DMA controller 4, `0xE0400000` | the four interrupt gates `+0x904`, `+0x90C`, `+0x914`, `+0x91C`, added to its write-only list | stops, starting a channel included |

The timers share one new small class, `IdleTimer`, in `src/hw/soc/`: a name and two lists of
offsets, those that take 0 and the one that takes 3. The other two use `RegisterList`. Long
timer 5, the system clock, keeps its model, and still stops when its limit is written while
it runs. Interrupt controller registers need no change.

### The tool

No new option. 0xA9 stays the last progress code: the kernel shows none after it. A run
without `--until` still ends with status 0 once 0xA9 was reached. The default console now
also prints the module lines, and the last line says what stopped the run, as now.

### STANDINS

New rows, from 78: the mailbox's words 2 and 3; the two empty SD controllers; the VFP
interrupt registers that trap nothing; the timers that cannot be started; DMA controller 4's
gates that raise nothing. Changed rows: 32 (it says the mailbox is one word), 39 (the card's
new commands), 46 (what `+0x40` is), 48 (word 1 beside word 0), 72 (controller 4).

### Documents

`docs/hardware/` pages `sdif-emmc`, `cmep-io`, `timers`, `dmac`, `pervasive`; the VFP
interrupt registers get a short part in `cortex-a9`. New: `docs/boot/kernel-start.md`, what
happens between 0xA9 and the first thread. The README says how far the boot gets.

## Stages

One plan, three stages, each ending with the suite green with and without firmware. Before
the real firmware is run, each stage writes down where it expects the run to stop.

| Stage | Adds | The real 3.65 firmware then stops at |
|---|---|---|
| 1 | storage | SKBL's first use of the mailbox's own-word clear, `0xE0000054`, with os0 being read |
| 2 | mailbox | the exception manager's write to `0xE3320100`: the boot configuration module has started, and the memory manager has |
| 3 | the blocks that are only set up | **default console:** a read of `0xE5800040`, the kit's debug hardware, after 14 modules have reported (boot configuration and the 13). **`--dip 32`:** long timer 5's limit written while it runs |

**How `--dip 32` proves its 13.** That console prints nothing. But the write that stops it is
the thread manager arming its alarm, which happens only once threads run, and threads start
only after the 13th module (psp2; the default console, which shares this code, agrees up to
its stop). The test checks the writes that come before it, in order: `0xE3320100` (exceptions),
the timers, controller 4's gates, then `0x87` to `0xE3320000`, the thread manager switching to
a thread.

## Tests

- **Unit**, each seen failing first: the card's silences and byte 175; an empty controller;
  every rule in the mailbox table from both sides, both interrupts rising and falling, and
  stops on words 2 and 3; each set-up block's accepted writes and its stops.
- **A small guest program**, no firmware: an ARM program asks the Cmep something through word
  1 and gets an answer by interrupt, and another reads a sector through controller 0 by ADMA2.
- **Real firmware:** both consoles to the stops in stage 3. The default console's module
  lines are checked by name and order, not by text. Only reads reach the eMMC, and the image
  file is unchanged afterwards.
- **Same run:** the digest at the new end, twice, at slices of 16 and 4096, and with
  `--arm-fresh`. A slice of 1 is compared at 0xA9 in the suite, as now, and once to the new
  end by hand in stage 3: in the trial it took over a minute in a Release build, against 6
  seconds. With `--arm-fresh` the trial took 25 seconds and gave the same instruction count.
- The firmware tests are separate CTest entries, so they run side by side.

## Left to the builder

- Names inside the mailbox class, and whether its words become an array.
- How a test sees the order of the set-up writes: `peek` or the trace.
- The number of tasks per stage.
