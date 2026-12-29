# Virtual USB

Two ways, both over Linux' own protocol, [USB/IP](https://docs.kernel.org/usb/usbip_protocol.html):

- **The console at the PC** (`--usb usbip`): any program on the PC finds it as a USB device.
- **The PC's devices at the console** (`--usb-device`): a device that is in the PC is at one of the console's ports, 0 to 2.

# The console as a USB device of the PC

`--usb usbip` gives the emulated console to a USB/IP client on this PC. The client is a virtual USB host controller: the PC
finds the console among its USB devices, `054C:04E4`, and any program can use it as it would use a real one on a cable.

## How to

1. Start the emulator with `--usb usbip`, and the console to its home screen.
2. Plug the cable in: `U` in the window, or `cable in` in an `--input` file. The emulator then says that a console is there for a
   USB/IP client.
3. Attach it with a client:

| PC | Client | Command |
|---|---|---|
| Linux | in the kernel (`vhci-hcd`), with the distribution's `usbip` tool | `sudo modprobe vhci-hcd`, then `sudo usbip attach -r 127.0.0.1 -b 1-1` |
| Windows 10 (1903) and later | [usbip-win2](https://github.com/vadimgrn/usbip-win2), which brings a driver. Its authors advise a restore point before it is installed, and the installation restarts the PC's USB 3 hubs | `usbip.exe attach -r 127.0.0.1 -b 1-1` |
| macOS | none that we know of: a virtual host controller needs a permission of Apple's there | |

`U` again pulls the cable: the PC sees the device go. If the client detaches it, the console sees a PC that let go, and is there for
the next one. A console that is switched off or restarts leaves the bus too.

Port 3240 is the protocol's, and usbipd-win, which gives a PC's own devices away, uses it as well. `--usb usbip:<port>` takes another; the clients
have an option for that (`--tcp-port`).

The port is open to programs on this PC only, because the protocol asks for no password. For another machine, take an SSH tunnel:
`ssh -L 3240:127.0.0.1:3240 <this PC>`, run on that machine. WSL 2 is such a machine too: with its ordinary network (NAT), its 127.0.0.1 is not
that of Windows.

## What to expect

- The console decides what it is at the PC. With 3.65 that is MTP, for Content Manager.
- Its drivers run as they are, so a wrong request fails as it does on a real console.
- At its home screen the console names no storage over MTP. That is the firmware's answer, and not the emulator's.
- Requests go at the machine's clock: a machine that runs at half speed is a slow USB device.
- Two runs with a client are not alike, since it answers when it likes.

## What was tried

| With | Result |
|---|---|
| 3.65 firmware and a small client of our own, which asks what an operating system asks: the lists, the descriptors, the names, a configuration, then MTP | works; seen on 2026-12-28 |
| Linux' `vhci-hcd`, kernel 6.6 in WSL 2, attached by a script that does what `usbip attach` does | works; seen on 2026-12-28 with 3.65. The kernel finds a high speed device and configures it. A program that uses it through `/dev/bus/usb` gets MTP's answers, also after a bus reset and after a request that it took back. Detached and attached again twice with the cable in, and gone when the cable is pulled |
| usbip-win2 | not tried yet |

# The PC's devices at the console

`--usb-device <port>:<bus id>` takes a device from a USB/IP server on this PC and puts it into the console's port 0, 1 or 2. The console's own
drivers then have it, and the PC no longer does.

## How to

1. Give the device away, with a server on the PC:

| PC | Server | Commands |
|---|---|---|
| Windows 10 and later | [usbipd-win](https://github.com/dorssel/usbipd-win), which brings a driver and a service | `usbipd list` shows the bus ids; as administrator, once for each device: `usbipd bind --busid=1-4` |
| Linux | in the kernel (`usbip-host`), with the distribution's `usbip` tool | `sudo modprobe usbip-host`, `sudo usbipd -D`, `usbip list -l` for the bus ids, then `sudo usbip bind -b 1-4` |
| macOS | none that we know of | |

2. Start the emulator with that bus id, for example `--usb-device 0:1-4`. Several go with commas between them: `0:1-4,2:1-7`. A server at
   another port than 3240: `0:1-4@3241`.

Up to four devices can share a port: `0:1-4,0:1-7`. They are then behind an emulated USB 1.1 hub, which has no high speed, so a high speed device
is refused there. `0:controller` is the PS TV's emulated controller: `--retail-tv --usb-device 0:controller,0:1-4` keeps it beside the PC's device.

The emulator says when the device is in the console's port, and once why it is not. It asks again every two seconds, so the device or its server may
come later, and a device that is pulled out and put back in is back. Ending the emulator gives it back to the PC.

**A device is really used.** What the console writes to a USB stick is written to the stick, so do not give it one whose contents you need.

## Which port, and what for

| Port | What it is | |
|---|---|---|
| 0 | a PS TV's USB socket | takes the place of the emulated controller there, so that a real one can be used, unless `0:controller` is named too. A kit does not look there after a cold start |
| 1 | the 3G modem's | a kit does not look there after a cold start. A console with a modem was not tried |
| 2 | the connector; on a PS TV, which has none, its LAN: 3.74 finds the wired network there | not together with `--usb` or `--network`; for a kit's network adapters |

The firmware decides what it can use ([the list](../hardware/usb.md#which-devices-the-firmware-can-use)): a PS TV takes controllers, a kit
only network adapters. Hubs, and everything else, are the kernel's to handle or to leave alone.

## What to expect

- Control, bulk and interrupt transfers work, at low, full and high speed.
- Isochronous transfers, as for sound, work at full speed, which is what USB headsets have. They come about 30 ms late. **At high speed they end the
  run** as soon as the console starts one.
- A device that runs at a USB 3 speed is refused: put it behind a USB 2 socket, cable or hub.
- Each transfer goes to the PC and back, which takes longer than on a wire. It is asked for whole, not packet by packet.
- Two runs with such a device are not alike.

## What was tried

Both servers were small ones of our own, with a device that is made up. No device of a PC's was rerouted yet.

| With | Result, on 2026-12-28 |
|---|---|
| A network adapter (LAN9500) at port 2, 3.65 for the kit | the kernel gives it an address, and its driver sets up the pipes (`kernel_finds_adapter_over_usbip`) |
| A DualShock 3 at port 0, 3.74 of a PS TV | works: the driver starts it, lights the lamp of player 1. The cross-shaped keys, CROSS and CIRCLE walk through the home screen and Settings, the left stick does so too, and PS leaves an application. Its other buttons, the right stick, sensors and motors were not looked at |
| A headset (USB audio class 1) and the emulated controller at port 0, behind the hub, 3.74 of a PS TV | the controller works. The sound driver takes the headset, chooses its microphone and 48 kHz. No program that records was found, so no sound was heard with this firmware |
| A USB stick at port 0, 3.74 of a PS TV | gets an address and its configuration. The firmware then asks it for nothing |
| A USB stick at ports 0 and 1, 3.65 for the kit | the kernel never asks it anything in the first 31 s |
| usbipd-win, Linux' `usbipd` | not tried yet |

# Code and tests

`src/host/usb/usbip.{h,cpp}` has the messages, `src/host/usb/usbip_server.{h,cpp}` gives the console away behind the PC's port in
`src/host/usb/usb_host.{h,cpp}`, and `src/host/usb/usbip_device.{h,cpp}` is a device of the PC's. Tested by `usbip_*`, `vita_machine_usb_devices` and
`kernel_finds_adapter_over_usbip`.
