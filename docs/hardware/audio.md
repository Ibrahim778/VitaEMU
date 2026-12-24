# Sound

What memory gives the sound devices is heard: `--window` plays it, `--sound <file>` writes it to a
WAV file. The devices themselves only let the drivers start and keep their threads in time.

| Block | Address | Here |
|---|---|---|
| I2S 0-5, 7 | `0xE0420000` and on, a page of 64 KiB each | keeps settings |
| mixers 0-2 | `0xE04A0000`, `0xE04B0000`, `0xE04C0000` | keep settings |
| S/PDIF | `0xE04D0000`, `0xE04D2000`, `0xE04D3000` | keeps settings; the samples for HDMI go to `0xE04D8000` ([hdmi.md](hdmi.md)) |
| audio clocks | `0xE04DC000` | keep settings |
| codec, Wolfson WM1803 | I2C bus 0, `0x1A` | 16-bit registers that keep what they are given; `0x0001` its revision, `0x005D` never busy |

Sound moves by DMA controller 4, whose transfers wait for the device's request (bits 14-23 of
the command). Such a transfer takes the time that its bytes would play for: 192,000 bytes a
second (`STANDINS.md`, 107). The driver adds to a chain while it runs, in the word at
`+0x1C` of its last tag, so that word is read when a tag is done and not before.

The driver gives a mixer samples of 16 bits in two channels, 48,000 a second, at `+0x100` and
`+0x140`; a second transfer takes the result from the mixer (`+0x240`) to the I2S port of the codec.
`SoundTrack` takes the samples on their way from memory, at the time they play, and adds up what
plays at once. What goes from one device to another is not counted a second time. The programs
that the mixers run, their volumes and the codec's are not modelled (`STANDINS.md`, 107). Mixer
2 and S/PDIF are not listened to.

The machine is slower than a console. The window therefore plays each sound once it is over,
at its right speed; the file has every sound at its place on the machine's clock.

Tested by `audio_codec_registers`, `dmac_paces_sound`, `sound_track_places_and_mixes` and `sound_file_is_wav`.
