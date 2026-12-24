# The network: a USB adapter and the router behind it

A development kit gets a wired network through its multi connector: a USB Ethernet adapter there makes USB port 2 a host.
The 3.65 update for kits has drivers for two adapters, SMSC's LAN9500 and Realtek's RTL8152; VitaEMU has the first.
The Wi-Fi chip is not there: it runs firmware that the kernel sends it on top of a ROM nobody has published. The design with
the ways that were compared is `docs/superpowers/specs/2026-12-24-network-design.md`.

```
kernel's driver - EHCI lists - LAN9500 - NetLink - router - the test host
                                                          - sockets of this PC (--network internet)
                                         or a recording (--network <file>)
```

| Part | Where |
|---|---|
| The connector: P2.0 of the syscon at 0, converter channel 11 at 0 | `src/hw/syscon/ernie_board.cpp` |
| USB host controllers and their lists | `src/hw/usb/host_ports.*`, `ehci_lists.*`; [usb.md](usb.md) |
| The adapter | `src/hw/usb/lan9500.*` |
| What a cable's end is to the adapter | `src/hw/usb/net_link.h` |
| The router: ARP, DHCP, ICMP, fragments, the gateway's name service | `src/host/net/router.*`, `packets.*` |
| TCP; UDP and names to the outside | `router_tcp.*`, `router_udp.*` |
| Which names are refused | `name_filter.cpp` |
| Sockets, and which addresses are refused | `outside.*` |
| Recording and playing back | `net_record.*` |
| One plug at a time in the connector | `src/machine/plugs.*` |

## What the firmware does

- The kernel finds the adapter as soon as its USB server starts, resets the port, gives it an address and starts its driver.
  It reads the hardware address from the adapter's EEPROM. VitaEMU puts one there that belongs to nobody (locally
  administered), made from the console's own secrets, so each console keeps its own.
- An address is asked for only when a connection profile is started. The kit's Settings have one for the adapter, "USB Ethernet",
  behind the entry for saving an access point by hand; a console with a released one's switches (`console new --release`) does not show it. "Connect" in Settings and the connection test stay grey: before they look
  at any profile they ask the Wi-Fi driver for its state, and it has no chip. An application that wants the network starts
  the saved profile all the same: the Browser does. From then on the console connects by itself as it starts.
- It then asks for two names of PlayStation Network. They are refused, and it goes on without.
- A sleep takes the power from the port. Waking up it finds the adapter again and asks for a new lease.
  The same with the adapter behind the hub, and when it was out and in again during the sleep.
- An adapter that is pulled out and put back while the console is awake gets no address by itself. The kernel starts it, and
  the next application that wants the network, such as the Browser, has it ask.

## The adapter

Registers go over vendor requests (`0xA0` writes, `0xA1` reads, 4 bytes, the register in the index). Frames go over bulk
pipes 1 (to the console) and 2. Register names, offsets and bits are from the public register list of this chip; the
driver decides which matter. An unknown register, request or bit stops the run.

| | In front | Behind |
|---|---|---|
| Frame to the chip | 8 bytes: length with first and last piece marked, length again | the next begins at a multiple of 4 |
| Frame from the chip | status word with the length, 2 empty bytes | check sequence (4), and with the receive checksum on 2 more; the length counts both |

With `--usb-hub` a USB 1.1 hub is between the console and the adapter, which then runs at full speed, 12 Mbit/s, over the OHCI controller
([usb.md](usb.md)).

Resets, the PHY and the EEPROM answer at once. Received frames wait in a queue of 20 KB; what does not fit is lost, as on the
real chip.

## The router

`10.86.0.0/24`: the gateway is `.1`, the console gets `.2`, and the test host `test.vitaemu` is `.80`. That one answers ping, UDP on
port 7 and a page on port 80. Every answer comes 200 us of the machine's time after its question. A router drops what it
cannot use; each kind of dropped thing is named once in the log, so nothing is silent.

TCP connections end in the router and are opened again outside, so the console sees its own quick network and the
far end sees the PC. The console's SYN is answered when the outside is connected, refused when that is refused, and not
at all when nobody answers there.

**What cannot be reached** with `--network internet`:

| | |
|---|---|
| This PC, by any of its addresses | always refused |
| Link-local, multicast and reserved addresses | always refused |
| Private addresses: the home network | refused without `--network-lan` |
| Names of PlayStation Network and Sony's console services | the question is answered "refused". Nothing here signs in, answers in PSN's place or imitates it |

Addresses are looked at when a connection opens, after the name is known, so a name that points inside does not help.
Nobody outside can open a connection to the console.

## Repeatability

| Mode | The same run again? |
|---|---|
| no `--network` | yes, and as if this page did not exist |
| `test` | yes |
| `internet` | no: the PC's network and its clock decide |
| a recording | yes, to the last instruction |

The router looks at its sockets and timers once a millisecond of the machine's time, always, as long as the adapter is
in. A replay has the same ticks and sets each answer at the moment at which it was set then, so the processors' turns are the same
too. It compares every frame the console sends, bytes and moment, and the first difference stops the run. The console,
its storage, the input and `--cp-time` have to be the same as well.

A recording made with `internet` holds whatever passed: names, pages, passwords on pages without encryption.
Do not give it away.

## What was seen

With unmodified 3.65 firmware: an address by DHCP; the test host's page and `http://example.com/` in the Browser; both runs
again from their recordings with the same memory at the end; the adapter out and in; sleep and wake.
Assumptions are rows 218 to 227 of [STANDINS](../STANDINS.md).
