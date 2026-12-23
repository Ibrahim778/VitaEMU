# Venezia runs its own firmware

Date: 2026-12-23. Status: approved under the user's goal ("finish the rest of these milestones and
then go as far as you can beyond"). Parent: `2026-12-21-vitaemu-design.md`, milestone 8.

Marks: **[seen]** in a trial of the 3.65 image on our MeP core, **[wiki]**, **[sim]** the published
MeP simulator's description, **[guess]**.

## Intent

A model answers for the media processor today, and stops at any codec. After this work the image the
ARM loads runs on eight MeP cores, so sound, pictures and video are decoded by the real codecs.

## What the trial showed

- Eight cores start at `0x00800000`, where they see the image (physical `0x40800000`). In about
  230,000 instructions they are ready: the first word of the shared RAM goes from 1 to 8, and all
  eight sleep. [seen]
- A ring from the ARM reaches core 7 on channel 15. The firmware takes the ring, clears it, does the
  call, writes result and state, and rings back. [seen]
- The cores interrupt each other through a unit at `0x004F1000` (channel 17). [seen]
- They share a small RAM at `0x004E0000` and `0x004FD000`; code of theirs is copied there and run. [seen]
- An L2 cache's controller is at `0x004F0000`. [seen]
- Accelerators for pictures and video are at `0x004F5000`. [seen in the code only]
- 95 routines use VLIW and the media extension (IVC2), among them those of the sound codecs. [seen in
  the code only]

## Parts

1. **The core's options.** `MepCpu` gets what these cores have beyond the Cmep: `cache`, the vectors'
   other base, interrupt register 1. The Cmep keeps what it has.
2. **`Venezia`** (`src/hw/venezia/venezia.{h,cpp}`): the cores, their address space, the unit between
   them, the L2 controller and the doorbells. The machine runs it as one more processor whose turn
   runs all its awake cores side by side, a few instructions each. No host threads.
3. **IVC2 and VLIW**: 64 registers of 64 bits, two accumulators, the 64-bit bundles.
4. **The accelerators**, each when something asks for it.

The model goes away with part 2.

## Goals

- The firmware's own answers for every call the model answered, and the same shell as before.
- Sound codecs decode (part 3). Pictures and video as far as the accelerators can be understood.
- Same run every time, at any `--arm-slice`.

## Non-goals

Cache contents: all memory is seen at once by everybody. Timing better than one instruction a cycle.

## Approaches

- **Run the firmware** (chosen): one more program on a core we have; what it does is right by itself.
- Keep the model and write codecs for the host: less work for each codec, but not what the machine
  does, and the parent design asks for hardware.
- Translate the MeP code: faster, and not needed until the interpreter is shown to be too slow.

## Constraints

As before: no register accepted only because nobody modelled it, no firmware bytes in the repository,
every assumption in `docs/STANDINS.md`.
