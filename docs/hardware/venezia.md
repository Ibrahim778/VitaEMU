# Venezia

The media processor: eight Toshiba MeP-c5 cores with a vector unit ([ivc2.md](ivc2.md)). The ARM's
kernel loads a firmware for them, which decodes and encodes sound, pictures and video. VitaEMU runs
that firmware (`src/hw/venezia/venezia.{h,cpp}`). Everything here was seen in what the firmware of
3.65 and the ARM's driver do; there is no description of the hardware.

## From the ARM

- Reset: bit 0 of pervasive `+0x1030`. Let go, all eight cores start at `0x00800000`.
- Windows: pervasive2 `+0x103A0`-`+0x103AC` (public memory) and `+0x10390`-`+0x1039C` (uncached)
  say what the cores see where; they are read as the cores are let go.
- Shared RAM: 128 KiB at `0x1F840000`. The first word is a state: the ARM writes 1 before it lets the
  cores go, the firmware 8 when it is ready; `0x10000` is "powered down", `0x80000` "back again".
- Doorbells: pervasive `+0x6000`. `+0x110 + 4n` rings slot *n* there, `+0x010 + 4n` is the ring back,
  whose ones the ARM clears. Interrupts 80-95 for slots 0-15. What would be slots 16 and 17 is the VIP's ([vip.md](vip.md)).
- A slot is 0x100 bytes from `+0x400` of the RAM: command (`+0x00`: the call's number, and `0x10000`
  to be told when it is done), a number that counts up (`+0x04`), arguments (from `+0x08`), result
  (`+0x18`), state (`+0x1C`: 1 begun, 2 done, 3 and a ring back when somebody waits).

## From the cores

| Addresses | What |
|---|---|
| `0x00000000` | the NMI's vector, a RAM of 16 bytes |
| `0x00800000` | the image, 8 MiB |
| `0x004B0080` | the level 2 cache, one line of 256 bytes: write only |
| `0x004E0000` | RAM the cores share; code of theirs is copied into it |
| `0x004FD000`-`0x004FD03C` | 16 locks. Reading one takes it: 0 is read by the core that gets it, 1 by others until 0 is written. The firmware keeps its cores apart with these alone |
| `0x004FD080` | a timer that never stops; here it counts the clock of the cores (`STANDINS.md`, 102) |
| `0x004FD568` | the switch of counters of events (`0x004FD540`, `+0x48`): the firmware reads it before it sleeps and writes it back. Only "off", 0, is modelled |
| `0x004F0000` | the level 2 cache's controller: address, command (`+0x04`, starts), busy (`+0x0C`) |
| `0x004F1000 + 0x20n` | calls between the cores, below |
| `0x004F5000` | the unit that takes video apart, with interrupt 21 ([venezia-video.md](venezia-video.md)); its encoder's neighbours at `0x004E8000` are not modelled |
| `0x18000000`-`0xBFFFFFFF` | physical memory as it is |
| `0xC0000000`, `0xF0000000` | the four public and the four uncached windows |
| `0xE3106000` | the doorbells: what the ARM rings is cleared here, and the other way |

A core's `$id` is `0x00300500` with its number at bit 16. Interrupts: channel 15 is the ARM's
doorbells, 17 another core's call. For calls each core has `+0x00` who called (0 is written when that
has been seen), `+0x08` whom it hears, `+0x10` whom it calls, a bit for each core. A second set of
the same from `+0x800` is only ever cleared.

The caches keep nothing from memory in VitaEMU: all of it is seen at once by everybody.

## Time

The eight run side by side, 16 instructions each in turn, one instruction or bundle a clock of
266.7 MHz. A core that sleeps costs nothing, and all of them sleep unless the ARM wants something.

Tested by `venezia_cores`, `venezia_stops`, and by the shell's applications.
