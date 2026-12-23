# USB and Content Manager: design

Goal: put videos, music and photos on the emulated console with its own Content Manager, connected to a PC
that runs QCMA. The firmware's USB, MTP and Content Manager code runs unmodified on modelled hardware.

Marks used below:

- **[V]** verified: read in our source, or in the 3.65 firmware's own code, or in the public source named.
- **[P]** read in the reconstruction (psp2) only. Facts, not proof.
- **[G]** a guess. It must become an entry in STANDINS or be measured.

No build, test or emulator run was done for this design. Nothing here has been seen working.

## 1. Short version

- Model one block, the USB device controller of port 2, and the cable's part of Pervasive.
- Put a small USB host inside the emulator. It enumerates the console and carries MTP.
- **Recommended PC side: a bridge.** The emulator is the USB host of the console, and acts towards QCMA as a console
  on the network. QCMA already speaks that protocol. The user installs no driver.
- **Fallback: a small MTP host of our own** that offers one PC folder. It is also what the tests need.
- **Account: a PC connection does not ask for one** in 3.65. This was read in the program, not seen running (section 6).
- About 2,900 lines of product code in five stages, plus about 1,600 lines of tests.

## 2. What exists

| Piece | State | Mark |
|---|---|---|
| VBUS word, PHY-ready word, their interrupt words | `src/hw/soc/pervasive.cpp`: always "nothing plugged in"; ready once the port's gate is open | [V] |
| Port modes `0x84`-`0x8C`, port control `0x17C`, resets `0x1090`+, gates `0x2090`+, clocks `0x3060`-`0x3070` | storage | [V] |
| Pervasive `0x150`-`0x164` | not mapped: a stop. Written only on boards `0x80` and `0x82` (slim), so not on ours | [V]/[P] |
| Device controllers, EHCI, OHCI | no model; any access stops the run | [V] |
| Syscon | the real firmware; the multi connector reads "empty" (STANDINS 104) | [V] |
| Charger's USB status, register `0xA2` | `power_chips.cpp`, always 0 | [V] |
| Content Manager | opens, and has nothing to connect to | [V] README |
| Scripted input | `src/machine/input_script.*`, actions at machine times | [V] |

STANDINS 95 and 109 describe the present state. Both change with this work.

## 3. The console's side of the cable

### 3.1 Which port, and which board

- Content Manager uses **port 2**, device controller at `0xE40D0000` [P]. The wiki agrees on the address.
- The same connector can also be a host port, `0xE4020000` (EHCI at +0, OHCI at +0x200) [P].
- Our board is `0x00416000`, a PDEL-1000 (`src/firmware/syscon_update.h`) [V].
- The controller driver knows three kinds of board. I read its test in the 3.65 driver's code: **ours is kind 0** [V].
  Kind 0 detects the cable with Pervasive's VBUS word alone. Kinds 1 and 2 (PCH-1000, slim) also use GPIO pins and a
  timer to tell a PC from a charger. We do not need that.
- The USB service driver asks the syscon what is in the multi connector, and makes port 2 a host for some answers [P].
  "Empty" keeps it a device. So the connector's reading stays as it is with a PC cable in **[G]**. A wrong value here
  would show at once: the run would stop at `0xE4020000`.

### 3.2 Detection, power and clocks (Pervasive) [P], addresses agree with the wiki

| Offset | Meaning |
|---|---|
| `0x10F50` | bit n: VBUS on port n. Port 2 is bit 2 |
| `0x10F54` | bit 4n rise, bit 4n+1 fall. Write 1 to clear |
| `0x10F58` | mask of those. The driver writes `0x333`, then clears a port's two bits when it starts |
| `0x10F30`, `0x10F34` | PHY ready, and its interrupt |
| `0x1098`, `0x2098` | port 2's reset and gate: bit 0 host, bit 1 device controller, bit 3 PHY |
| `0x017C` | two bits a port; 0 while the port is on |

The syscon and the charger are not part of detection on our board. The driver does ask for USB charging. A first
version leaves the charger's USB status at 0, so the cable does not charge the battery: a stand-in.

Interrupts, port 2 (GIC numbers): controller 155, endpoint DMA 156, PHY 170, VBUS 171. Port 1: 151, 152, 164, 165.

### 3.3 The controller

It is Toshiba's **UDC2** with a DMA bridge of its own.

- `0x200`-`0x3FF` is the UDC2 of Toshiba's public TMPA900/TMPA910 chips. The register names and places, the commands and
  the interrupt bits agree with IAR's public example for those chips (`iarsystems/ewarm-toshiba-example-projects`) [V].
- `0x000`-`0x03F` and `0x500`+ are **not** as on the TMPA900 [V]. For these we have psp2 only.

UDC2 part:

| Offset | Register | Bits |
|---|---|---|
| `0x200` | address and state | 0-6 address; 8 default, 9 addressed, 10 configured; 12-13 speed, 2 = high |
| `0x204` | frame number | |
| `0x208` | test mode | |
| `0x20C` | command | endpoint << 4, then the command |
| `0x210`-`0x21C` | SETUP packet, four 16-bit words | |
| `0x220` | interrupts | 0 setup, 1 status NAK, 2 status, 3 zero-length received, 4 SOF, 5 EP0, 6 endpoint, 7 NAK. Bits 8-15 mask them |
| `0x224`, `0x228` | endpoint interrupts, their mask | |
| `0x230` + 16n | packet size; status; data size; FIFO | below |

Endpoint status: bit 7 IN, bits 2-3 type, bit 8 disabled, bits 9-11 state (0 ready, 3 stalled, 7 invalid), bits 12-13
data toggle, bits 14-15 which side fills the FIFO.

Commands: 1 setup done, 2 toggle to DATA0, 3 endpoint reset, 4 stall, 5 invalid, 7 disable, 8 enable, 9 all invalid,
`A` ready (pull-up on), `B` setup received, `C` end of packet, `D` clear FIFO, `E` send an empty packet.
**psp2's names for 5, 7, 8, `D` and `E` are wrong**; use Toshiba's. A command is done at once in the model.
The driver configures an endpoint with 7 and then 3. It never uses 8. So a reset (3) must also clear "disabled";
the driver waits for exactly that [P], and the 3.65 code shows the same order [V].

Bridge part [P]:

| Offset | Meaning |
|---|---|
| `0x004` | bit n: endpoint n's DMA has something to report |
| `0x010`, `0x014` | mask (`0xFFFFFFFE`) and enable (1) |
| `0x024` | events. 0-7 mirror `0x220`. 16 bus reset, 17 reset over and speed known, 18 suspend or resume, 19-21 unknown. 16-21 write 1 to clear |
| `0x028` | the driver writes `0x380000`: a mask of 19-21 **[G]** |
| `0x02C`, `0x030` | written 0 before the PHY is ready |
| `0x034` | power: 2 suspended, 4 resumed |
| `0x038` | state: bit 1 suspended. Bits 0-2 let the driver leave its waiting loops; exact meaning unknown **[G]** |
| `0x500` + `0x100`(n-1) | DMA of endpoint n: +0 packet size, +4 busy, +8 control (1 start, 2 reset and reads back 2, 0), +C interrupts, +10 configuration, +18 descriptor's address, +28 bytes received |

DMA interrupts, write 1 to clear: bit 0 done, 2 and 3 short or empty packet, 4 cancelled, 6 stopped, 8 error,
18 endpoint reset. The model raises 0, and 2 for a short packet. It raises no others until something needs them.

Descriptor, 16 bytes: control, buffer, size, next (-1 is the last). Known control values: IN `2C` (last) and `20` (more
follow); OUT `D` and `C`; bit 18 of an OUT one is "ended short". Isochronous ones (`3C`, `30`, `1D`) stop the run.

Anything not in these tables stops the run (`UnmappedOffset`), as does an unknown command or descriptor control value.

Endpoints: odd numbers IN, even OUT. MTP uses 1 bulk IN, 2 bulk OUT, 3 interrupt IN. 512-byte packets at high speed.

### 3.4 From plug to configured [P]

1. VBUS rises: word, event bit, interrupt 171. The driver opens gates and resets and waits for the PHY.
2. It sets EP0 to 64 bytes and gives command `A`.
3. The host resets the bus: event 16, then 17 with the speed in `0x200`.
4. The first SOF, once. The driver then masks it, so the model makes no more while it is masked.
5. SETUP packets. Set-address ends with the new value in `0x200`. Only configuration 1 is accepted.
6. The status stage of set-configuration makes the driver attach MTP. The console is `054C:04E4`.
7. Unplugging: VBUS falls, event bit 9.

Suspend is modelled only as "never happens". Console sleep with the cable in is out of scope at first.

The console does this even with Content Manager closed: while its MTP service rests, a thread keeps the port open and
answers three basic requests [P]. So stage 1 can be seen working from the home screen.

## 4. How it is built in the emulator

### 4.1 Files

| File | What | Lines |
|---|---|---|
| `src/hw/usb/usb_link.h` | the cable: what a host can do to a device | 60 |
| `src/hw/usb/udc.{h,cpp}` | `Udc : Device`, the controller | 600 |
| `src/hw/soc/pervasive.*` | `set_vbus(port, bool)`, events, mask, interrupt lines | 70 |
| `src/machine/vita_machine.*` | `map_usb()`: the page, four interrupts, the host | 60 |
| `src/machine/input_script.*`, `run_command.*`, the option parser | `cable in`, `cable out`, `--usb <host>` | 110 |
| `src/host/usb/usb_host.{h,cpp}` | `UsbHost`: reset, enumeration, pipes, on the machine's clock | 350 |
| `src/host/usb/mtp_pipe.{h,cpp}` | MTP containers over the pipes, empty packets, events | 250 |
| `src/host/usb/net_socket.{h,cpp}` | non-blocking TCP, loopback only | 150 |
| `src/host/usb/qcma_bridge.{h,cpp}` | the bridge | 450 |
| `src/host/usb/folder_host.{h,cpp}` | our own host | 800 |

`usb_link.h` is written first and then fixed. Everything else depends on it and not on each other:

```
struct UsbLink {                         // the device's end, implemented by Udc
    enum class Answer { Ack, Nak, Stall };
    virtual bool pulled_up() const = 0;
    virtual void bus_reset(bool high_speed) = 0;
    virtual void frame(unsigned number) = 0;
    virtual Answer setup(std::span<const std::uint8_t, 8> packet) = 0;
    virtual Answer in(unsigned endpoint, Bytes& packet) = 0;
    virtual Answer out(unsigned endpoint, ByteSpan packet) = 0;
    std::function<void()> on_change;     // a NAKed endpoint may answer now
};
```

`on_change` saves polling: a host that got a NAK waits for it instead of asking 8,000 times a second.

Only controller 2 is mapped. The page of controller 1 (`0xE40C0000`) stays a stop.

### 4.2 Time, and repeatable runs

- **Without `--usb` nothing changes.** No event is scheduled and no socket is opened. All present runs stay identical.
- The cable goes in at a machine time: `12000 cable in` in the input script. In a window, a key does it.
- The bus runs on the machine's scheduler. Proposed: 100 ms from pull-up to reset, 10 ms of reset, then about 10 us a
  512-byte packet **[G]**. A DMA chain is one event whose length follows its packets.
- With the folder host a run is repeatable: its answers come at fixed machine times, files are listed in order of name,
  and dates come from the machine's clock.
- With QCMA a run is not repeatable, and cannot be. The bridge looks at its sockets once every millisecond of machine
  time. It never makes the machine wait. A NAK is what a slow PC looks like to the console.
- The emulator is slow (README: a boot takes 15 times as long). That helps on the console's side. Its MTP code waits up
  to 30 s for a PC and 4 s for an event to be collected [P]. That is minutes in real time.
- On the PC's side, QCMA over its network path has no time limit on data that I could find [V]. Over USB it has 20 s [V].

## 5. The PC side

### 5.1 The choices

| | (a) USB/IP server | (b) **Bridge to QCMA** | (c) Our own host | (d) Wi-Fi chip |
|---|---|---|---|---|
| What QCMA sees | a USB console | a console on the network | QCMA is not used | a console on the network |
| The user installs | QCMA, a third-party kernel driver, and a libusb driver for the console | QCMA | nothing | QCMA |
| Our size | about 600 lines | about 600 | about 800 | thousands: SDIO, the chip's own firmware interface, Wi-Fi security, a network behind it **[G]** |
| Slow emulator | 20 s limits in QCMA are about 1.3 s of the console's time; Windows' own limits come on top | no limit found | none | the console's 15 s limits; safe |
| Main risk | time-outs; Windows' own MTP driver may take the device | a detail of the protocol | it must follow the console's private MTP commands | size |
| Repeatable | no | no | **yes** | no |

(a) has one real advantage: it is a real USB device to the PC, so any PC program works. Its Windows driver,
`usbip-win2`, is active (0.9.8.1, September 2026), BSD-2-Clause, and described as signed by Microsoft [V, its page].
A kernel driver on the owner's PC is a lot to ask for copying a video. (d) is worth doing one day for the browser and
the PSN pages. It is the wrong way to get this feature.

### 5.2 Recommendation: (b), with (c) as the fallback

The console's side is real USB, driven by the firmware's own drivers. Only the PC's end of the cable is ours.
QCMA is unmodified. Both ends talk MTP, so the bridge copies requests and data and need not understand most of them.

What QCMA does on its network path (its source and VitaMTP's, `codestation` on GitHub) [V]:

1. It listens on TCP 9309. UDP 9309 is discovery; the bridge skips it and goes to `127.0.0.1`.
2. The console sends `CONNECT` with an ID and a port. **QCMA accepts every ID**: its check is still a to-do and always
   says yes. So no PIN. If a version says 605, the bridge reports it and stops; registering with a PIN is about 60
   more lines, and only then.
3. The console sends `STANDBY` and closes. One second later QCMA connects twice to the console's port: commands, events.
4. Each connection opens with a request and an answer (PTP/IP). Then QCMA opens the MTP session.

What the bridge does with each PTP/IP packet:

| From QCMA | To the console over USB |
|---|---|
| command request | a command container on endpoint 2 |
| start-data, data, end-data | one data container on endpoint 2, an empty packet when it ends on a full one |
| (nothing) | read endpoint 1: a data container becomes start/data/end-data, a response becomes a response |

An event on endpoint 3 becomes an event packet. One trap: QCMA marks every request as "no data to the console", also
when data follows [V]. The bridge must look at the next packet and not at that field.

The ID the bridge gives is made up by us and says so. The console's own serial number is not used.

### 5.3 Licences

- QCMA: GPL version 3. VitaMTP: version 3 or later, with parts under LGPL 2 or later [V, headers and COPYING].
- Ours is GPL-2.0-only. **No code of theirs may be copied or linked.** Reading them for the protocol is fine. Talking
  to a running QCMA over a socket is fine: two programs.
- The LGPL parts could be used in principle. We do not need them. The bridge is written from the facts above.
- IAR's example is read for register facts only.

### 5.4 The folder host

It offers one PC folder with `Videos`, `Music` and `Photos` in it. It answers the console's requests: number of
objects, their metadata (XML), the object, its thumbnail, free space, "does it exist", settings, host status. Anything
else ends the connection with a message that names the request. It does no backups and no licences.
The console supports MTP protocol version 1900010 in 3.65 [P]; QCMA offers the same number by default [V].

## 6. In the console: from the cable to the video

| Step | What could refuse | What the test console needs |
|---|---|---|
| Cable in | wrong controller state; connector read as host | stage 1 |
| Content Manager opens | no memory card | `console card <dir> on` |
| The user picks "PC", then "USB cable" | the console waits 10 s for a configured port [P] | the cable in before or within that time |
| The PC says who it is | wrong protocol version: the app asks for an update of the PC program [P] | 1900010 |
| Account check | **none for a PC**, below | nothing |
| Update check | the app asks the PC for the list of updates | QCMA's offline mode (its default) answers from its own file [V] |
| Lists | the PC's folders are empty or not set | folders set in QCMA |
| Copy | battery too low and no charger; not enough room; file too large [P] | the default battery; room on the card |
| Registering the file | format not known; the file's data cannot be read [P] | see formats |
| Videos, Music, Photos show it | nothing further is known | `--keep-writes`, to have it in the next run |

Formats the console names [P]: MP4 with MPEG-4 or AVC video and AAC sound; MP3, MP4 AAC, WAV; JPEG, PNG, TIFF, BMP, GIF,
MPO. The console makes thumbnails and reads the file's data itself. That may reach codec code not used before now.

### The account question

I read Content Manager's own code (3.65, development-kit firmware) [V, by reading; not run]:

- When a connection is made, a check asks what kind of host is there. Windows and Mac are one kind, a PS3 is the other.
- **For a PS3** it asks the console whether an account is set, and offers to sign up or stops with a message.
- **For a PC** it marks the account as present without looking, and goes on. It then tells the PC the account number.
  On a console without an account that number is 0. QCMA answers yes to that [V].
- The sign-up pages for a PC are still in the program. This path does not reach them.

So, honestly:

| Operation, PC | A console without an account |
|---|---|
| Copy videos, music, photos, both ways | should work |
| Playing them | should work; protected (bought) videos will not |
| Copy or back up games and saves | not followed to the end. The PC files them under the account number, and bought games need a licence tied to an account |
| Full system backup | not followed |

Guides from 2011, for the first firmware, say an account had to be entered first. Forum posts speak of later
firmware nagging about it. Stage 2 will show which is true here. **If the app does ask for an account, we stop and
report.** Nothing is forged: no account number, no activation, no licence.

## 7. Stages

| # | Ends in something seen | Product lines | Needs |
|---|---|---|---|
| 0 | `usb_link.h` agreed and committed | 60 | - |
| 1 | At the home screen, `cable in` gives a log line: high speed, `054C:04E4`, configured | 1,200 | 0 |
| 2 | Content Manager, "PC", "USB cable": the screen for choosing what to copy | 550 | 1 |
| 3 | Our folder's names in the app; one JPEG, one MP3, one MP4 copied, and shown in Photos, Music, Videos | 500 | 2 |
| 4 | **The same with QCMA** | 600 | 1; its last step needs 2 |
| 5 | Unplug in the middle of a copy; cable in again; copy to the PC; documents | 100 | 3 or 4 |

Who can work at the same time without sharing a file:

- **A** `src/hw/usb/udc.*` and its tests.
- **B** `src/host/usb/usb_host.*`, `mtp_pipe.*` and their tests, against a made-up device.
- **C** `pervasive.*`, `vita_machine.*`, `input_script.*`, `run_command.*`, the options.
- **D** `net_socket.*`, `qcma_bridge.*` and their tests, against a made-up QCMA on a local socket. From stage 0 on.
- **E** `folder_host.*`, from stage 0 on.

A to E share only `CMakeLists.txt` and the test list; whoever merges adds those lines. C touches files that `board-power`
and `sgx-2` also touch, so C starts after those are merged, or stays small. A to E run at most one console at a time.

If time is short: 0, 1, 4 and the part of 2 that 4 needs. The folder host is then only its test-sized core (300 lines).

## 8. Tests

Without firmware, in `tests/tests_usb.cpp`. Each is broken on purpose once to see it fail.

| Test | Checks |
|---|---|
| `udc_unknown_stops` | unknown register, command and descriptor values stop the run |
| `udc_commands` | the status bits each command must leave |
| `udc_enumerates` | a small made-up ARM program with its own descriptors: plug, reset, address, configuration |
| `udc_bulk_in`, `udc_bulk_out` | chains, short packets, an exact multiple of 512, an empty packet, bytes received |
| `udc_stall_and_reset` | halt, clear, toggles |
| `pervasive_vbus` | word, rise, fall, mask, interrupt |
| `usb_host_nak` | a device that says NAK for a long time costs no events |
| `usb_unplug` | the cable out in each phase |
| `usb_absent_same_run` | without `--usb` a run ends in the same state as before |
| `mtp_pipe_split` | containers across packets; header and data together and apart |
| `qcma_bridge_session` | a made-up QCMA: connect, standby, two connections, data both ways, an event |
| `qcma_bridge_refused` | nobody listening, 605, a connection lost: a clear message, and the machine runs on |
| `folder_host_lists` | the lists and the metadata for a made-up folder |

With firmware, skipped without inputs:

- `kernel_usb_enumerates`: boot, cable in, `054C:04E4` configured. Run twice: same instruction count.
- `content_manager_folder_copy`: scripted touches, one made-up JPEG, then the picture is on the card. Slow; its own time limit.

## 9. How to check with the real QCMA

1. The owner installs QCMA himself (last release 0.4.1, 2016; its source changed as late as November 2026) and sets its
   folders for videos, music and photos. We download nothing.
2. Start QCMA. Leave its offline mode on. Windows may ask about the firewall; the bridge needs only this PC.
3. Start the console with `--window --usb qcma --keep-writes` and a memory card.
4. Open Content Manager, plug the cable in with the key, choose "PC" and "USB cable", then PC to console.
5. Copy one small JPEG first, then an MP3, then a short MP4. Open Photos, Music, Videos.
6. Compare the file on the card with the PC's, byte for byte.

I read QCMA's present source, not 0.4.1's. If 0.4.1 differs, step 4 shows it.

## 10. Assumptions, for STANDINS

1. Port 2's connector reads "empty" to the syscon with a PC cable in.
2. The cable does not charge the battery; the charger's USB status stays 0. Syscon command `0x0800` keeps its answer.
3. Times: debounce, reset, packets.
4. A UDC2 command takes no time. Endpoint reset also clears "disabled".
5. `0x028` masks events 19-21, which never happen. `0x038` bits 0 and 2 read 0 except in a bus reset.
6. DMA reports only "done" and "short packet".
7. The bus is never suspended.
8. The PC is always high speed.

## 11. Risks

- **The bridge registers come from one source.** `0x000`-`0x03F` and `0x500`+ are psp2's reading of the driver. Before
  coding, A checks each against the driver's own code: half a day's work for a person, and it removes most of this risk.
- **The driver only logs a command that never finishes.** A mistake there does not stop the run. In debug builds the
  model should log each command, and the firmware test should fail on the driver's time-out path.
- **The app may reach new hardware or services** after connecting: metadata, thumbnails, codecs. Those stops are the
  usual work and are not in the estimates.
- **A long copy is slow.** Speed is bound by the machine's time, not by the network. A 100 MB video at, say, 10 MB/s of
  the console's time is 10 s there, about 150 s here **[G]**.
- **The account reading is from code, not from a run.** Stage 2 settles it, before most of the bridge is needed.
- **`--dip 32`** (the debug USB driver) uses the same controller and has not been looked at with a cable in.

## 12. Decisions for this build

- The headers `src/hw/usb/usb_link.h` and `src/host/usb/mtp_link.h` on branch `usb` replace the interface sketched in 4.1.
- QCMA shows a network console: accepted for now. The folder host is both the test tool and an option (`--usb <folder>`).
- `Controls::usb_cable` is the cable; `cable in`, `cable out` in the script; key `U` in the window.

## 12b. Questions for the owner

1. Is it fine that QCMA shows the console as a *network* one? The console itself is on a real USB cable either way.
   If it must be USB in QCMA too, choice (a) is needed, with a kernel driver on your PC.
2. Do you want the folder host as a feature for users, or only as our test tool?
3. Will you install and set up QCMA yourself for the check in stage 4?
4. Backups of games and saves: wanted later? They may need an account on the console, which only you could sign in.
5. Do you have a real console that could read the multi connector's value with a PC cable in? It would settle assumption 1.

## 13. Sources

- Ours: `src/hw/soc/pervasive.cpp`, `docs/hardware/pervasive.md`, `ernie.md`, `docs/boot/kbl-param.md`, STANDINS 95, 104, 109;
  branch `board-power`, `src/hw/syscon/power_chips.cpp`.
- psp2, facts only: `sys/internal/driver/src/` `udcd`, `usbmtp`, `mtpif`, `usbserv`, `syscon`; `sys/internal/include/driver/usb_regs.h`;
  `vsh/app/common/src/mtp/libmtp`, `host_collabo/av_content_handler`; `vsh/app/host_collabo/service`; `vsh/app/shell/src/np`.
- Firmware 3.65 (development kit), read with a disassembler: `udcd.skprx` (board kinds, order of commands), Content Manager's `eboot`
  (account check).
- Wiki: pervasive, physical memory, interrupts, udc, ehci, ernie.
- Web: `github.com/codestation/qcma`, `github.com/codestation/vitamtp`, `github.com/vadimgrn/usbip-win2`,
  `github.com/iarsystems/ewarm-toshiba-example-projects`.
