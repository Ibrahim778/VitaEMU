# Virtual USB: design

Goal, asked for on 2026-12-28: real virtual USB for the console's ports 0 to 2. A PC sees the emulated console as a USB device among
its own, so that any program finds it (client mode), and a device of the PC's is at one of the console's ports (host mode).

## Approaches

| | What it is | Why, or why not |
|---|---|---|
| **USB/IP, chosen** | The [public protocol](https://docs.kernel.org/usb/usbip_protocol.html) for USB devices over TCP, both ways, in code of our own | Linux has both ends in its kernel. Windows has signed drivers: [usbip-win2](https://github.com/vadimgrn/usbip-win2) to take a device in, [usbipd-win](https://github.com/dorssel/usbipd-win) to give one |
| A driver of our own | A virtual host controller for Windows | With Secure Boot Windows loads signed drivers only. macOS wants a permission of Apple's for it |
| VitaEMU plays the PC and the devices | `--usb <folder>`, `--usb qcma`, the emulated DualShock 3 | Needs no driver, but no other program sees a console. It stays beside this |

macOS has no USB/IP client that we know of. VitaEMU on a Mac can still give its console to a Linux machine, by an SSH tunnel to this PC's port.

## What the console has

| Port | As a device at a PC | As a host |
|---|---|---|
| 0 | no: the chip has no device controller there | yes |
| 1 | a controller at `0xE40C0000`, not modelled; no function for a PC uses it | yes |
| 2 | yes: Content Manager, storage and serial all use it | yes |

So client mode is port 2, and host mode is all three.

## Client mode

`UsbHost` is the PC's port: it waits for the pull-up, resets the bus, gives the address and reads the descriptors. What comes after that is a
`UsbDriver`'s, which has the device to itself:

- `MtpDriver`: what there was before, for `--usb <folder>` and `--usb qcma`.
- `UsbipServer`, for `--usb usbip[:<port>]`: offers the device as `1-1` and carries requests, each to its endpoint, one packet at a time.

| Point | Decision |
|---|---|
| Who may connect | this PC only (127.0.0.1): the protocol knows no password |
| Port | 3240, the protocol's own. usbipd-win uses the same one, so another can be given |
| Address | USB/IP clients keep SET_ADDRESS to themselves. So `UsbHost` gives one before the device is offered |
| Configuration | the client's to set: a device is offered with none |
| NAK | costs nothing: the request waits until the device's `on_change` |
| Client gone | a bus reset: the console sees a PC that let go, and is offered again |
| Cable out, or the console leaves the bus | the connection is closed, which a client takes for unplugging |
| Isochronous requests | the connection is closed, with a line that says so: the console's controller has none here |
| Repeatable | no, as with QCMA |

## Host mode

A client of our own takes a device from a USB/IP server on this PC and is a `UsbLink` at port 0, 1 or 2. Requests are whole transfers there and
packets here, so an endpoint says NAK until the server has answered.

| Point | Decision |
|---|---|
| Length of a transfer | the console's lists know it. `UsbLink::expect` tells it before each packet, and only a device that is far away listens |
| OUT | gathered, and sent with its last packet, which alone waits for the server. So an error is told before the transfer ends, at one round trip each |
| SET_ADDRESS | answered here: the PC gave the device its own |
| Bus reset | the protocol has none. What is under way is taken back, and the console sets the device up anew |
| SET_CONFIGURATION, SET_INTERFACE, the end of a halt | their endpoints begin anew, so that no old data is given to a new request |
| Not there | said once, asked for again every two seconds of the PC's time. The console sees an empty port |
| USB 3 speeds | refused, with a line that says what helps |
| Port 0 | in the place of the PS TV's emulated controller |
| Port 2 | shows the console an adapter's plug, without which it does not become a host; not beside `--usb` or `--network` |
| Which servers | on this PC only, as for the client mode |
| Several at one port | behind the emulated USB 1.1 hub, up to four, the PS TV's emulated controller among them if it is named |
| Isochronous | eight packets a request, four requests ahead. Only the OHCI lists have them, for full speed; at high speed a run still ends |

## Tests

The server against a made-up console and a client over loopback; `VitaMachine` with it; then a real client: Linux' `vhci_hcd`, and usbip-win2 once it is
installed.
