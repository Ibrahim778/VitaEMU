# Syscon model and SPI port 0

Sources: psp2 `security/second_loader/syscon.c` and `gpio.c`, read as specification;
`ernie.md` for the command list. This is a host model standing in for the syscon's own
firmware until an RL78 core runs it (`docs/STANDINS.md`).

## SPI port 0, `0xE0A00000`

All registers are 32 bits wide; anything else stops the run.

| Offset | Behaviour |
|---|---|
| `0x00` | receive FIFO, one 16-bit word a read (first byte low). Reading it empty is a fault |
| `0x04` | transmit FIFO, one 16-bit word a write |
| `0x08` | control: only 0 is modelled |
| `0x10` | enable: 0 or 1 |
| `0x20` | mode: only 0 is modelled |
| `0x24` | status: write one to clear; nothing is ever set |
| `0x28`, `0x2C` | words waiting in the receive and transmit FIFOs |

The port's clock gate and reset are pervasive `0x2104` and `0x1104`.

A transfer runs when GPIO 0 pin 3 (the request line) rises while the port is enabled:
everything in the transmit FIFO goes to the syscon and its whole answer lands in the
receive FIFO at once. GPIO 0 pin 4 then goes high ("answer ready") and falls when pin 3
falls. The line is high while the syscon works and falls when the answer is there.

The two FIFO registers are masked in traces and stop reports.

## Packets

Request: command (2 bytes, low first), length = payload + 1, payload, checksum.
Reply: status, a second status byte (0), length = data + 2, result, data, checksum.
The checksum is the complement of the sum of every byte before it.

Status bit 5: an accepted command's answer is ready. Result `0x00` success, `0x80`
accepted. A result with any of its low six bits set is an error to the loader; the
values this model uses (1 unknown command, 2 bad checksum, 3 bad argument, 4 refused)
are its own.

A command whose low byte has bit 7 set is answered in two phases, the rule the loader's
own queue uses: the first send is accepted, command 0 is polled until status bit 5
shows, and the same request sent again collects the answer. Side effects happen once,
when the command is accepted.

## Commands

| Command | Answer |
|---|---|
| `0x0000` | nothing: the status poll |
| `0x0001`, `0x0005` | version, hardware info (profile) |
| `0x0002` | build date, twelve digits |
| `0x0003`, `0x0100` | four zero bytes |
| `0x0006` | refused: the board has no second hardware info, and the loader zeroes its copy |
| `0x0010`, `0x0800` | wakeup factor (cold boot), USB state |
| `0x1100` | storage version, most significant byte first |
| `0x0080`, `0x0190` | two payload bytes, accepted and ignored |
| `0x00B2`, `0x0888` | one payload byte, accepted and ignored |
| `0x088E` | rail and voltage code, recorded |
| `0x00C0` | the program asked for a power-state change: the run stops ("power off") |
| `0x1082`, `0x0090` | read up to 0x20 bytes of NVS or of the scratchpad |
| `0x00A0` | handshake with keyset 0xB (below) |
| `0x00D0` | handshake with keyset 0xF (below) |
| `0x00D2` | read 32 bytes of sealed storage under the session key (below) |

A request that is not a packet stops the run. A packet with a bad checksum, and a
command not listed, get an error result; the unknown command is also reported as an
event, without its payload.

## Handshakes

Source: psp2 `security/second_loader/handshake.c`, `boot.c` and `snvs.c`, read as
specification, and the Keys page's description of the keysets. The keys themselves come
from the user's key file at run time (`SharedKey_B_A` and so on); without them a
handshake stops the run and says which keyset is missing.

Both sides hold a keyset: key A, key B, a master key and 16 bytes of closing data.
Every packet is 40 bytes: `0x30`, a step number, a status byte, the keyset number, four
bytes, and a 32-byte body. All encryption is AES-128-CBC with a zero IV.

| Step | From | Body |
|---|---|---|
| 0 | SoC | empty: start |
| 1 | syscon | an 8-byte challenge, drawn fresh for each start |
| 2 | SoC | under key A: the SoC's own 8 random bytes, the challenge, the closing data. The four header bytes carry a revision word (1) |
| 3 | syscon | under key B: the challenge, the SoC's 8 bytes, 16 more bytes |
| 4 | SoC | keyset 0xF only. Under the session key: 16 bytes, then 16 zero bytes |
| 5 | syscon | under the session key: the same 16 bytes back |

The session key is the challenge and the SoC's 8 bytes, encrypted under the master key.
Command `0x00A0` (keyset 0xB) stops after step 3 and keeps no session; second_loader
uses it to prove the syscon genuine before it trusts the console's identity leaves.
Command `0x00D0` (keyset 0xF) runs all six steps; the loader keeps the session key in
keyring slot 0x511 and uses it for sealed storage.

What the model checks: in step 2, the challenge and the closing data (the SoC's own
8 bytes are free); in step 4, the 16 zero bytes, which is how a wrong session key
shows. A failed check is answered with status `0x10` and an empty body, and ends the
handshake. Each step answers once: a repeated step 2 or step 4 fails. A new step 0
discards the handshake in progress and, for keyset 0xF, the open session.

## Sealed storage (SNVS), command `0x00D2`

Sixteen bytes in and 48 out, both under the session key. The request holds a byte
offset (16 bits), the length `0x20`, a 32-bit sequence number, and at its end the
inverted 16-bit sum of the first 14 bytes. The answer repeats the offset, length and
sequence number, carries the 32 stored bytes at offset 14, and ends with the same kind
of sum over its first 46 bytes. The stored bytes are the first `0x400` bytes of
`nvs.bin` exactly as they are: 32 sectors, sealed with keys only the SoC side derives,
which the loader opens and checks itself.

The model refuses a request when no session is open, when the sum is wrong (so also
when the key is), when the offset is not a sector boundary inside those `0x400` bytes,
or when the length is not `0x20`. It models reads only, and it repeats the sequence
number without tracking it (`docs/STANDINS.md`).

With the `dev` profile (syscon version `0x01000306`) the loader chooses this protocol
over reading the sealed sectors with command `0x1082`.

Traces show a handshake or a sealed read as a command number, a payload length and a
result, like any other command; the SPI data registers are masked.
