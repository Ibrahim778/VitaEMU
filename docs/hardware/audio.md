# Sound

What leaves the codec is heard: `--window` plays it, `--sound <file>` writes it to a WAV file.

| Block | Address | Here |
|---|---|---|
| I2S 0-5, 7 | `0xE0420000` and on, a page of 64 KiB each, data at `+0x100` | keeps settings; number 7 is the codec's and is heard while bit 0 of `0x04` and of `0x24` is set |
| mixers 0-2 | `0xE04A0000`, `0xE04B0000`, `0xE04C0000` | `AudioMixer` |
| S/PDIF | `0xE04D0000`, `0xE04D2000`, `0xE04D3000` | keeps settings; what goes to `0xE04D8000` leaves over HDMI, past the codec and its volumes ([hdmi.md](hdmi.md)) |
| audio clocks | `0xE04DC000` | the rates of the mixers' inputs |
| codec, Wolfson WM1803 | I2C bus 0, `0x1A` | `AudioCodec`; `0x0001` its revision, `0x005D` never busy |

## The way

    memory -> mixer 0 +0x100 (all programs), +0x140 (voice)
    mixer 0 +0x200 -> mixer 1 +0x140
    memory -> mixer 1 +0x100 (music in the background)
    mixer 1 +0x200 -> I2S 7 +0x100 -> codec -> speakers or headphones
    I2S 0, 1, 2 -> mixer 2 +0x100, mixer 2 +0x200 -> memory (recording)

DMA controller 4 makes each of these steps, with transfers that wait for the device's request
(bits 14-23 of the command). `Dmac` moves all of them forward together, those nearest to memory
first: whenever a tag ends, and before a register changes that has to do with sound. So a new
volume counts from the sample that plays when it is written. `AudioPath` is what is at the other ends.
The driver adds to a chain while it runs, in the word at `+0x1C` of its last tag, so that word is
read when a tag is done and not before.

The driver sends some frames of nothing first, 8 from mixer 0 to mixer 1 and 64 to I2S, so all is heard
71 frames (1.5 ms) after memory gives it, and later by what the mixers' program takes. An input holds what waits (`STANDINS.md`, 261).

## The mixers

A mixer is a small signal processor that no document describes. The driver loads a program into it, the same one into all three.
That program runs here, in `MixerCore`. What its processor does was worked out from this one program, and the program does its work with it: it
measures the rate of what comes in, brings it to 48,000 a second and mixes. With `--mixer-model` a model stands for the program instead ([below](#the-model)).

**Loading.** At `0x00` go words, in packets that `0x80` opens (0) and closes (1); `0x84` says whether it is busy. A packet `0x20`
begins. Four packets carry the program and its tables, 4,516 words: `0x000060` and `0x120060` the program from its first and from its 256th word on,
`0x280060` and `0x300060` y memory from `0x400` and `0x800` on. A packet `0` starts it. From then on packets are commands for the program:
`0x20AANN` gives it NN + 1 words from place AA on. `0x90`, `0x94` and `0x98` switch the inputs and the output on (`0x10001`), `0x9C` a second
output at `+0x240`, which the driver does not use.

**What the program is told:**

| Place | What |
|---|---|
| `0x10` | the rate of the output: 0 is 44,100, 1 is 48,000, 2 is 32,000 |
| `0x11` | bit 0: input 1 is off, and input 0 may then come at up to 192,000 a second; with both on, up to about 50,000. Bits 1 and 2: the inputs are not filtered |
| `0x12`, `0x13` | the volumes of input 0 and of input 1; `0x400000` is one |
| `0x16` | the volume of the sum; `0x80000` is one |
| `0x14`, `0x15`, `0x17`, `0x18` | how fast these change |
| `0x19` | 1: it runs |
| `0x1A`, `0x1B` | the gains of the two inputs, before the volumes; `0x400000` is one |
| `0x1C`-`0x27` | a limiter for sums that are close to full scale |
| `0x28` | a last gain, for both outputs; `0x7FFFFF` is one |

The second output is input 1 after `0x1B` and `0x28`. The first thing the program does with an input is to count its clock for 1,024 frames, and
it is silent for as many again; what it plays later is about 250 frames (5 ms) late. A new volume is approached step by step. The volume of
mixer 1 is what the driver calls the hardware's volume. A console with a codec leaves it at one.

**The processor**, as far as this program shows it:

- Words have 24 bits and are fractions. There are two memories for data, x and y, of 4,096 words each. Instructions have 16 bits, some a second half.
- Registers `0x04`-`0x07` are free, `0x00` is always 0 and `0x01` always 1. `0x02` and `0x03` are what the multiplier and the ALU take.
- Two accumulators, `0x08` and `0x0C`, have 24 bits, 24 more behind the point and 8 above. Read as a word, one is limited; the three registers behind each are its
  parts. The multiplier has a third one that no register shows. What it gives arrives after the next instruction.
- Four pointers: `0x12`, `0x13` into x memory, `0x1A`, `0x1B` into y memory. Each goes up or down by one, or by one of two steps (`0x14`, `0x15`; `0x1C`,
  `0x1D`), and stays inside a ring if `0x16`, `0x17`, `0x1E` or `0x1F` gives its size less one.
- One instruction multiplies, adds, loads a word from x and one from y, and moves both pointers. A block or a single instruction is repeated without a jump:
  that is how the filters go, 768 of these sums for a frame.
- `0x40` and `0x41` are the ports of the inputs, read left then right; `0x42` that of the output, written four times a frame: both sides of output 1, then of output 2.
- Three interrupts, at halfwords 2, 4 and 6: the clocks of the inputs, and the end of a frame. Bits of `0x58` let them through. `0x64` and `0x65` read a command,
  and bit 6 of the flags in `0x66` says that there is one.

It runs about 870 instructions a frame with nothing to do, 1,440 for one input and 2,000 for both. `mixer_core_*` in `tests/` have an example of each kind.

**How it runs here.** Translated for the PC ([translators.md](../translators.md)) that is about 0.06 s of its time for a second of sound, interpreted 0.29 s.
Each mixer has a host thread of its own (`Lane`), and `AudioPath` tells of what
is heard at most a tenth of a second later. When that is depends on the console's clock alone: two runs give the same sound to the last bit.
Who listens to a window is told sooner, as soon as a mixer has made a piece (`AudioPath::hear`), and the console does not notice. Only while something is recorded
has the emulator to wait for mixer 2, which took about 0.4 s of a second when it was interpreted, and was not measured since.

### The model

`--mixer-model` recognises the driver's program by its SHA-256 and does what it does with the volumes and gains, at once and without the filters' delay.
Another program stops the run. It costs next to nothing. The program needs a thread for each mixer, so the model is for a PC with few cores.

### Rates

An input's rate comes from two dividers of the audio clocks that take turns: bits 0-15 the divider of
24.576 MHz, bits 16-31 how many times. The first input of mixer n has them at `0x08 + 0x18 n`, the second one 8 bytes on, the output
16; bits 3n to 3n + 2 of `0x00` switch the three on. A transfer to an input goes at its rate. The program brings that to 48,000 by itself; the model has a filter
of our own for it (`STANDINS.md`, 262).

## The codec

Its registers are those of the public WM8962 as far as the driver writes them:

| Register | What |
|---|---|
| `0x02`, `0x03`; `0x28`, `0x29` | volume of the headphones and of the speakers, left and right: `0x79` is 0 dB, steps of 1 dB, below `0x30` mute |
| `0x0A`, `0x0B` | volume of the converter: `0xC0` is 0 dB, steps of 3/8 dB, 0 mute; the driver leaves it alone |
| bit 8 of a volume | both sides change now |
| `0x05` bit 3 | the converter is mute |
| `0x1A` | power: converters (bits 8, 7), headphones (6, 5; 1 and 0 mute them), speakers (4, 3) |
| `0x31` bits 7, 6 | the speakers' amplifiers, right and left |
| `0x45` | the headphones' outputs: all four bits of a side when it is on |

The volume keys write both pairs. Near the middle one press is 1 dB on the speakers and 2 dB on the
headphones. What is heard is the speakers while they are on, else the headphones.

## The headphones' socket

A plug ties a pin of the syscon to ground (`ernie.md`). The driver hears of it with the buttons, waits until four
pictures in a row say the same, and moves the sound: speakers off, headphones on with their own volume, and back when the
plug is out. Then it asks whether there is a microphone in the cable. It has the syscon switch the cable's supply on (command
`0x0899`; bit 1 of the reasons that command `0x0003` tells says that it is), feeds the microphone (`0x19` bit 1) and reads
register `0x30` 4 ms later. The driver sets bit 9 there, to watch the feed's current:

| `0x30` bit 7 | What is in |
|---|---|
| 0 | a headset: recording changes to its microphone, and the feed stays on |
| 1 | plain headphones; asked again after 2 to 3 seconds, then the feed goes off |

Seen with a film and firmware 3.65: 10 dB less on the headphones than on the speakers at the volume the console starts with,
and the film goes on as they go in and out. A film that Photos records with a headset in has the sound of the headset's microphone.

Seen with firmware 3.65: the sound of the unlocked screen is 11 dB below what memory holds at the volume
the console starts with, 13 dB after two presses of "volume down", and silent at volume 0.

## What is recorded

The console's own microphone goes through the codec to I2S port 1 and from there through mixer 2 to memory,
48,000 a second in two channels. 16,000 or 8,000 a second are made of these by the driver, on the
ARM. `AudioPath::on_record` asks the codec for what the port brings. The port brings silence while it is off (bit 0 of
its `+0x04`); so do ports 0 (Bluetooth) and 2 (the modem) always.

On the way of the left half:

| Register | What |
|---|---|
| `0x19` | bit 5 the amplifier's power, bit 3 the converter's (4 and 2: right). Bit 1 feeds a headset's microphone |
| `0x25` | bit 4 amplifier on, bits 3-0 which of four inputs it hears (`0x26`: right) |
| `0x00` | bits 5-0 its volume, -23.25 dB and 0.75 a step; bit 7 mute; bit 8 as above (`0x01`: right) |
| `0x22` | bit 3 lets it into the mixer (bit 0: right) |
| `0x1F` | mixers: bits 1 and 0 on, 3 and 2 mute. The sequencer (`0x5A`) switches them on |
| `0x20` | bits 5-3 how much the mixer adds: 0, 6, 13, 18, 20, 24, 27, 30 dB (`0x21`: right) |
| `0x15` | the converter's volume, 0 dB at `0xC0` and 3/8 a step, 0 mute, bit 8 as above (`0x16`: right) |
| `0x05`, `0x07` | bit 5 turns the left half over; bit 8 swaps the halves |

The driver knows three sources: the console's own microphone (left, first input), a headset
(right, first input) and one more (left, fourth input). The first hears the file of `--microphone`, and so does
a headset while it is in and fed: 16 bits PCM, on the machine's clock from the start of
the run, and silence after its end. The PC's microphone is never used: it would be the
owner's room in a file, and no run would come out twice.

A film that Photos records with a tone in the file plays back with that tone, each second of it in
its place. In memory a quiet one is then 11.8 dB louder than in the file, and from somewhere between an
eighth and a quarter of full strength on the firmware holds it back. That is not the codec: a recording
reaches memory as loud as the file has it.

The machine is slower than a console. The window therefore plays each sound once it is over,
at its right speed; the file has every sound at its place on the machine's clock.

Tested by `audio_codec_registers`, `audio_codec_volumes`, `audio_mixer_gains`, `audio_mixer_unknown`,
`sound_line_is_a_fifo`, `sound_line_changes_the_rate`, `sound_goes_its_way`, `sound_rates`, `sound_records`, `vita_machine_sound`,
`audio_codec_records`, `audio_codec_hears_headset`, `microphone_plays_file`, `vita_machine_records`,
`dmac_paces_sound`, `sound_track_places_and_mixes` and `sound_file_is_wav`.
