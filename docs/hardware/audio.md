# Sound

Nothing is heard. What is here lets the drivers start and keeps their threads in time.

| Block | Address | Here |
|---|---|---|
| I2S 0-5, 7 | `0xE0420000` and on, a page of 64 KiB each | keeps settings |
| mixers 0-2 | `0xE04A0000`, `0xE04B0000`, `0xE04C0000` | keep settings |
| S/PDIF | `0xE04D0000`, `0xE04D2000`, `0xE04D3000` | keeps settings |
| audio clocks | `0xE04DC000` | keep settings |
| codec, Wolfson WM1803 | I2C bus 0, `0x1A` | 16-bit registers that keep what they are given; `0x0001` its revision, `0x005D` never busy |

Sound moves by DMA controller 4, whose transfers wait for the device's request (bits 14-23 of
the command). Such a transfer takes the time that its bytes would play for: 192,000 bytes a
second (`STANDINS.md`, 107). The driver adds to a chain while it runs, in the word at
`+0x1C` of its last tag, so that word is read when a tag is done and not before.

Tested by `audio_codec_registers` and `dmac_paces_sound`.
