# A debug mode (for later)

Asked for by the owner on 2026-12-23, as a thing for the future. Not designed, not started.

- **Trace everything the chips say to each other**: each bus and each line between two of the
  virtual chips, such as SPI, I2C, the mailboxes, interrupts, DMA, the eMMC and the memory card.
- **For each processor** (the Cmep, the four ARM cores, Venezia, the video chips, the PSP's core, the
  syscon): breakpoints, memory as it is at that moment, and disassembly.
- **Only in a mode of its own.** By default the emulator runs as fast as it can, and pays nothing
  for this.

What is there to build on: `Diagnostics` and its channels (`--trace`), the bus observer, and turns
that end where the guest's code says, so that a run that is watched is the run that is not.
What a trace may not show stays hidden there too: the ranges with key material that traces mask
today, and the contents of the syscon.
