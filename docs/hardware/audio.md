# Sound

What memory gives the sound devices is heard: `--window` plays it, `--sound <file>` writes it to a
WAV file. `--microphone <file>` is what the console hears. The rest of the
devices only lets the drivers start and keeps their threads in time.

| Block | Address | Here |
|---|---|---|
| I2S 0-5, 7 | `0xE0420000` and on, a page of 64 KiB each | keeps settings; port 1 has what is recorded |
| mixers 0-2 | `0xE04A0000`, `0xE04B0000`, `0xE04C0000` | keep settings |
| S/PDIF | `0xE04D0000`, `0xE04D2000`, `0xE04D3000` | keeps settings |
| audio clocks | `0xE04DC000` | keep settings |
| codec, Wolfson WM1803 | I2C bus 0, `0x1A` | 16-bit registers that keep what they are given; `0x0001` its revision, `0x005D` never busy; what it records is below |

Sound moves by DMA controller 4, whose transfers wait for the device's request (bits 14-23 of
the command). Such a transfer takes the time that its bytes would play for: 192,000 bytes a
second (`STANDINS.md`, 107). The driver adds to a chain while it runs, in the word at
`+0x1C` of its last tag, so that word is read when a tag is done and not before.

## What is played

The driver gives a mixer samples of 16 bits in two channels, 48,000 a second, at `+0x100` and
`+0x140`; a second transfer takes the result from the mixer (`+0x240`) to the I2S port of the codec.
`SoundTrack` takes the samples on their way from memory, at the time they play, and adds up what
plays at once. What goes from one device to another is not counted a second time. The programs
that the mixers run, their volumes and the codec's are not modelled (`STANDINS.md`, 107). Mixer
2 and S/PDIF are not listened to.

The machine is slower than a console. The window therefore plays each sound once it is over,
at its right speed; the file has every sound at its place on the machine's clock.

## What is recorded

The microphone goes through the codec to I2S port 1. While a program records, one endless chain
of transfers takes its samples to mixer 2 (`0xE0430100` to `0xE04C0100`), and another takes them from
the mixer (`0xE04C0200`) to memory, 48,000 a second in two channels. 16,000 or 8,000 a second are
made of these by the driver, on the ARM; the clocks of mixer 2 stay at 48,000. Both transfers are
at the same moment of the sound, so nothing is stored in between: what a piece to memory holds is
asked of the codec for the time the piece took (`SoundInput`). Before the first chain began, and
after a gap in it, that is silence. A chain from I2S port 1 while the port is off (bit 0 of its `+0x04`)
stops the run.

The codec's recording side has the registers of the WM8962. On the way of the left half:

| Register | |
|---|---|
| `0x19` | bit 5 the amplifier's power, bit 3 the converter's (4 and 2: right). Bit 1 feeds a headset's microphone |
| `0x25` | bit 4 amplifier on, bits 3-0 which of four inputs it hears (`0x26`: right) |
| `0x00` | bits 5-0 its volume, -23.25 dB and 0.75 a step; bit 7 mute; bit 8: both sides' volumes hold from now on (`0x01`: right) |
| `0x22` | bit 3 lets it into the mixer (bit 0: right) |
| `0x1F` | mixers: bits 1 and 0 on, 3 and 2 mute. The sequencer (`0x5A`) switches them on |
| `0x20` | bits 5-3 how much the mixer adds: 0, 6, 13, 18, 20, 24, 27, 30 dB (`0x21`: right) |
| `0x15` | the converter's volume, 0 dB at `0xC0` and 3/8 a step, 0 mute, bit 8 as in `0x00` (`0x16`: right) |
| `0x05`, `0x07` | bit 5 turns the left half over; bit 8 swaps the halves |

The driver knows three sources: the console's own microphone (left, first input), a headset
(right, first input) and one more (left, fourth input). The first is the one that hears
something: the file of `--microphone`, 16 bits PCM, on the machine's clock from the start of
the run, and silence after its end. The PC's microphone is never used: it would be the
owner's room in a file, and no run would come out twice.

A film that Photos records with a tone in the file plays back with that tone, each second of it in
its place. A quiet one comes out 11.8 dB louder than the file, and from somewhere between an
eighth and a quarter of full strength on the firmware holds it back. That is not the codec:
memory gets what the file has.

Tested by `audio_codec_registers`, `audio_codec_records`, `microphone_plays_file`,
`sound_input_follows_clock`, `vita_machine_records`, `dmac_paces_sound`,
`sound_track_places_and_mixes` and `sound_file_is_wav`.
