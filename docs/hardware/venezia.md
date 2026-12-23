# Venezia

The media processor: eight MeP cores with a media extension, which run a firmware of their own
for video, sound and the camera. **VitaEMU does not run it.** `VeneziaModel` answers for it
(`STANDINS.md`, 102), and stops the run at a call it has no answer to.

- Shared RAM: 128 KiB at `0x1F840000`. The first word is a state: the ARM writes 1 before it
  lets the cores go, the firmware 8 when it is ready; `0x10000` is "powered down", `0x80000`
  "back again".
- Reset: bit 0 of pervasive `+0x1030`.
- Doorbells: pervasive `+0x6000`. `+0x110 + 4n` rings slot *n* there, `+0x010 + 4n` is the ring
  back, whose ones the ARM clears. Interrupts 80-95 for slots 0-15; 56 and 57 for the VIP's.
- A slot is 0x100 bytes from `+0x400` of the RAM: command (`+0x00`: the call's number, and
  `0x10000` to be told when it is done), four arguments (`+0x08`), result (`+0x18`), state
  (`+0x1C`: 1 begun, 2 done). Slot 8 takes system calls, which are for performance counters.

Answered: what allocates and frees memory of the firmware's two heaps (100, 496-499), what asks
how much memory a sound codec wants (128, 176, 192, 256, 264, 272, 280), the echo canceller's
(416-421), and the kernel's of its own (500, 503-505, 508, 509). No codec runs, so nothing can
be played, recorded or decoded.

Tested by `venezia_calls`.
