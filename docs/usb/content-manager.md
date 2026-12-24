# Content Manager: the protocol a PC speaks

What the console's Content Manager (firmware 3.65) expects from the PC at the other end
of the cable, as `src/host/usb/folder_host.cpp` implements it. Sources: the reconstruction
of the console's software (what the console asks and accepts) and the public VitaMTP/QCMA
projects (what a PC answers); facts only, in our words. "Guess" marks what neither source
settles.

## Shape

MTP over USB. The console asks by sending an **event**; its first parameter is a
**context** number for that task. The PC answers with one or more MTP transactions, which
it starts itself, and ends the task with **ReportResult** `0x9518` (context, result
[, value]). Data the console has for the task is fetched by the PC, data it wants is sent
by the PC. One transaction runs at a time.

## Connecting (PC)

| Step | Code | Content |
|---|---|---|
| GetDeviceInfo | 0x1001 | |
| OpenSession | 0x1002 | session 1 |
| GetVitaInfo | 0x9511 | console to PC: `VITAInformation` XML |
| SendInitiatorInfo | 0x951C | PC to console, XML below |
| GetVitaCapability | 0x953B | console to PC |
| SendPCCapability | 0x953C | `<capabilityInfo version="1.0"/>` |
| SendHostStatus | 0x952A | parameter 0: connected |

The order is a guess where it is not forced (the capability exchange).

An XML data phase is a 32-bit length (little endian, counting the closing NUL), the text,
the NUL.

`<initiatorInfo platformType="PC" platformSubtype="Unknown" osVersion="0.0"
version="1.0" protocolVersion="01900010" name="..." applicationType="4"/>`. The console
refuses a protocol version above 1900010.

Host status values the console takes: 0 connected, 2 locked, 3 busy, 4 error, 6 not
supported.

## Events

| Event | Parameters after context | The PC does | Folder host |
|---|---|---|---|
| C104 number of objects | parent, flags (0, or 0x100 refresh) | 0x9513 (context, number), result | answered |
| C105 metadata list | | 0x9514 get what is browsed, 0x9515 send metadata, result | answered |
| C107 send an object | OHFI, target folder handle | 0x100C, 0x100D, result (value: new handle) | answered |
| C108 cancel | | drop or end the task with "cancelled" | answered |
| C10B get data from the net | | 0x951F get URL, 0x9520 send data, result | update list only |
| C10D a setting of the PC | setting | 0x9523 | refused |
| C10F object status | | 0x9528 get the question, metadata if it exists, result | answered |
| C110 thumbnail | handle, type | 0x9516, result | small JPEG only |
| C111 delete | handle | | refused |
| C112 console's settings | | 0x9524, result | read and dropped |
| C113 HTTP properties | | 0x9529 | refused |
| C115 part of an object | | 0x952B get the range, 0x952C send it, result | answered |
| C117 file operation | | | refused |
| C118 send part of an object | | | refused |
| C119 storage size | storage or OHFI | 0x9533, result | answered |
| C120 compare for overwrite | handle | result | "different" |
| C122 take an object from the console | resume id | 0x9534, then plain MTP from the console, result (value: new OHFI) | answered |
| C123 total size | | 0x9537 get the list, 0x9535 send the size, result | answered |
| C124 metadata of one object | | 0x9536 get which, 0x9515, result | answered |
| C125 account of the network | | | refused |
| C126 end | | stop | answered |
| C127 to C12D network, search, handover, resume | | | refused |

A refusal is a ReportResult with an error and nothing else.

## Result codes

| Code | Meaning |
|---|---|
| 2001 | OK |
| 2002 | general error |
| A001 | invalid context |
| A003 | invalid OHFI |
| A004 | invalid data (used for "no thumbnail") |
| A005 | too large |
| A00A | no such object |
| A012 | not permitted |
| A018 | download failed |
| A01F | operation failed |
| A020 | cancelled |
| A021 | invalid account |
| A023 | different object |

## Data layouts (little endian)

- 0x9514 from the console, 20 bytes: parent u32, reserved u32, first index u32, count
  u32, flags u32.
- 0x9528 from the console: category u32 (the root), length u32, the title or path bytes.
- 0x952B from the console, 20 bytes: handle u32, offset u64, size u64. 0x952C to the
  console: size u64, the bytes.
- 0x9533 to the console, 28 bytes: capacity u64, free u64, objects that still fit u32,
  most objects u32, objects held u32.
- 0x9534 from the console, 12 bytes: target folder u64 (the low half is used), handle u32.
- 0x9537 from the console: count u32, that many OHFIs. 0x9535 to the console: total size
  u64, count u32, the same OHFIs.
- 0x9536 from the console: OHFI u32, count u32, property ids.
- 0x951F from the console: URL length u32 at offset 8, the URL at 12. 0x9520 to the
  console: length u64, the bytes.
- 0x9516 to the console: XML (length, text, NUL), image size u64, image.

## The tree

The console's roots are OHFI 1 music, 2 photos, 3 videos. Everything else (backups,
applications, saves) is another root. A PC numbers its own objects from 256.

How the applications read a list (seen with 3.65):

- Photos, when it copies, opens the first entry of root 2 as a folder. If that is a picture it waits for ever.
- In a root's list that begins with a folder, no application offers "Copy", not even for the files in it.
- Below the root, "Copy" is always offered, and what is ticked is copied as **one file**, a folder too.
  C107 then names the folder. If the PC sends it as an association with files in it, the console keeps
  them under empty names, fails, and leaves the pieces on the card.
- Music opens a folder only if its `type` says how its content is meant: 5 (albums) works, 4 shows the
  folders in it as artists. A plain one (1) does not open.

So `--usb <folder>` has every folder with media in the root's list, however deep it lies, and only files in
each. A deeper one is named by its way: "Band - First album". Files beside folders, and pictures that are in
none, are in a first folder named like the root. A whole folder is copied by opening it and "Select All".

## Metadata

Root `objectMetadata`, one child per object: `folder`, `video`, `music` or `photo`.

| Attribute | On | Meaning |
|---|---|---|
| index | all | position in the parent's list, from 0 |
| ohfiParent, ohfi | all | |
| size | all | bytes; for a folder, of all below it |
| dateTimeCreated | all | `YYYY-MM-DDThh:mm:ss+00:00` |
| title | all | |
| name, type, numOfItems | folder | type: 0x01000000 music, 0x02000000 photo, 0x04000000 video, ORed with the kind: 1 plain, 4 artists, 5 albums, 6 genres, 7 playlists, 8 songs. We send 1, and 5 for music |
| fileName, fileFormatType, statusType | objects | status 1 (what QCMA sends for every file); format: 1 MP4, 2 WAV, 3 MP3, 4 JPEG, 5 PNG, 6 GIF, 7 BMP, 8 TIFF |
| album, artist | music | |
| dateTimeOriginal | photo | |
| dateTimeUpdated, parentalLevel | video | |

Each object has a `track` child: `index` (1), `type` (1 audio, 2 video, 3 photo),
`codecType` (2 MPEG-4, 3 AVC, 12 MP3, 13 AAC, 15 PCM, 17 JPEG, 18 PNG, 19 TIFF, 20 BMP,
21 GIF), `width` and `height` for pictures, `duration` in milliseconds for sound and
video. The console reads a copied file itself; these values only fill its lists (guess).
The console's own file-format table does not list the values 2 to 8, so it may treat them
as unknown.

A thumbnail's document has one `thumbnail` element with `codecType` 17, `width`,
`height`, `type` 0, `orientationType` 1, `aspectRatio` with a comma ("1,000000") and
`fromType` 2 (as QCMA sends them). The console takes at most 1 MiB.

## Sending a file to the console

SendObjectInfo (0x100C) with parameters (storage, target folder), then SendObject
(0x100D) with the file. The storage must be the one the folder handle names:
`((handle >> 27 & 3) + 1) | (((handle >> 29 & 3) + 1) << 16)`. The console answers the
first with (storage, parent, new handle). The dataset: storage u32 at 0, format u16 at 4
(0x3000 undefined), size u32 at 8, parent u32 at 38, then from 52 the file name, the
creation date, the modification date (`YYYYMMDDThhmmssZ`; the console wants the Z) and keywords as PTP strings
(count of UTF-16 units with the NUL, then the units). An object of 4 GiB or more is not
sent.

## Taking a file from the console

0x9534 names a target folder of ours and a handle of the console's. The PC then reads that
object with GetObjectInfo and GetObject. The folder host takes only music, photo and video
files, writes only inside its folder and never over an existing file; folders are refused.

A name from the console loses its path, what Windows forbids and the names of devices, and is cut to 240
bytes in whole letters with its ending kept. If fewer bytes come than were announced, or the file cannot
be written, no piece of it stays; the console gets an error and says "Could not copy some content items".

## The cable, sleep and errors (seen with 3.65)

- Out in the middle of a copy: the console says that it could not copy, and deletes its `.part` file; the PC
  keeps nothing. In again, it connects by itself if the PC was chosen in Content Manager before.
- If no PC has been chosen, the console is on the bus to charge only: it answers 0x9511 with 0x2005. When the
  user chooses the PC it leaves the bus and comes back with its own MTP.
- With a PC connected the power button turns off the screen only. The console sleeps when the cable goes out.
- A file of 0 bytes: Music copies it and cannot play it; Photos and Videos refuse it.
- Events that no task waits for (0x4xxx of MTP, C801 to C803) get no answer, not even a ReportResult.

## Update check

Content Manager asks the PC for `.../<region>/psp2-updatelist.xml` (C10B). The folder host
answers with a list of its own naming no newer system:
`<update_data_list><region id="<region>"><version system_version="00.000.000"
label="0.00"/></region></update_data_list>` (guess).
