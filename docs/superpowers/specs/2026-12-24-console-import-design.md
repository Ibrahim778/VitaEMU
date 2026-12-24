# Importing a console's identity from a psp2etoi backup

Status: approved and built on 2026-12-24. Not yet run with a real backup.

## Intent

The owner of a development kit has a backup of it, made with
[psp2etoi](https://github.com/SKGleba/psp2etoi) (MIT). VitaEMU makes a console with that kit's
ConsoleID and OpenPSID and, if the kit has QA flags, with its QA token. Sony's unmodified
`second_loader` then checks the token as it does on the kit. The backup's own data decides: if the
kit has no QA flags, the console has none.

## What a backup holds

Read from psp2etoi's source:

| File | Size | Contents |
|---|---|---|
| `output.cfg` | text | ConsoleID, OpenPSID, management words, offset, size and CRC-32 of `nvs.bin` |
| `nvs.bin` | 0xB60 | 0x000 to 0x3FF: the 32 SNVS sectors, **decrypted**. 0x400 to 0xB5F: the plain NVS |
| `udi.bin` | 0x200 | the idstorage sections of the two IDs, each 0x100 bytes: the ID, then data sealed for the kit |

The kit's own keys are in none of them.

## What the loader checks

From the psp2 reconstruction (`qaf.c`, `boot.c`), in order. The body of the comparison of the IDs is not in it, so
that step is known by its name only.

| Check | Depends on | In the backup |
|---|---|---|
| NVS 0x480 bit 0 clear: a token is there | | yes |
| RSA signature over the token (NVS 0x400, 0x5A0) | Sony's key | yes, genuine |
| the token's decryption and CMAC | keys in the loader, the same for all kits | yes, genuine |
| the token's IDs against the console's | ConsoleID (OpenPSID by the name) | yes |
| SNVS initialised, QA flags present | management sector | we write it already |
| CMAC of SNVS sector 21, and its digest against the token | keys in the loader | yes, genuine |

Nothing on this path uses a key of the one kit, except the encryption of the SNVS sectors, which `nvs.bin` has already
undone. A refusal does not stop the start: the loader reports it and goes on without QA flags.

## Approaches

1. **The genuine parts into a generated console (chosen).** The IDs, the token, its signature and sector 21 are taken
   as they are. Everything that describes keys or installed firmware stays ours.
2. **The whole `nvs.bin`.** Simple, but wrong: sectors 1 to 20 describe the firmware on the kit's eMMC, not what we
   installed, and a sector the kit never encrypted comes out of psp2etoi as noise.
3. **A whole real console.** It would remove STANDINS 6, but needs key slots and an idstorage leaf that psp2etoi does
   not save. Not possible from this backup. STANDINS 6 stays.

## Behaviour

    vitaemu-fw console import <new console-dir> <backup-dir>

Then `install` as for `console new`. The command makes a new folder and never changes an existing console.

1. Read `output.cfg` and `nvs.bin`; use `udi.bin` if it is there.
2. Refuse, saying which check failed, if a file is missing or has the wrong size, the CRC-32 differs, or the IDs in
   `output.cfg` and `udi.bin` differ. Only psp2etoi's full backup is taken, not an input configuration.
3. Refuse a console that is not a development kit (product code 0x0101), or whose sub code is not the board we model
   (0x10). Retail loaders check QA tokens with other keys, and other boards have other chips.
4. Generate the keys as `console new` does. Take from the backup:

| Taken | From | To |
|---|---|---|
| ConsoleID, OpenPSID | `output.cfg` | the leaves 0x44 and 0x46, sealed by the installer as today |
| token, flag, signature | NVS 0x400-0x47F, 0x480 bit 0, 0x5A0-0x69F | the same places |
| SNVS sector 21 | `nvs.bin` 0x2A0-0x2BF | kept in the console folder (`qa_record.bin`); the installer encrypts it for this console's key |

   The last two rows only if NVS 0x480 says that there is a token.
5. Everything else in the backup is left out: versions, update state, safe mode, manufacturing mode, language, serial
   number, activation area. The command names what it took and left out, and **never prints an ID or a token**.
6. `console.json` records `"identity": "imported"`.

`console import` has `--dip` as `console new` has; switches 240 and 241 turn the flags off again, as on a kit.

## Limits

- **No token is made, changed or moved.** Data goes in as it was read. There is no option for a different ConsoleID, for
  a token from another file, or to skip a check, and `second_loader` is not patched. psp2etoi's published samples
  belong to other consoles; they are not test data, and no byte of them comes into the repository.
- **The backup is private.** It is read where it lies and never copied into the repository, logs, tests or documents. The new
  console folder holds the kit's identity: the command says so, and that it should not be passed on.
- **Internet only when told.** `--network internet` is refused for an imported console unless `--network-imported` is given
  for that run (the owner's decision, 2026-12-24; first it was refused always). PlayStation Network's names stay refused, as for
  every console, so that two consoles with one identity do not appear there. `--network test` works.
- **Activation is left out.** It also needs files that are not in the backup. If its genuine QA flags make the firmware
  treat the kit as activated, that is the firmware's own decision.

## Code

| Part | Change |
|---|---|
| `src/console/backup.h`, `.cpp` (new) | `ConsoleBackup read_psp2etoi_backup(const std::filesystem::path&)`: parsing and all refusals of steps 2 and 3; own code |
| `Console` | `Console::create_from(Random&, const ConsoleBackup&)`; keeps sector 21 in a new part `qa_record.bin` |
| `seal_console_data` | writes sector 21 if the console has one, at every installation |
| `tools/vitaemu-fw` | the command |
| run options | the refusal of `--network internet` without `--network-imported` |
| docs | STANDINS row (generated keys behind a real identity), `docs/boot/idstorage.md`, README |

## Tests

- Made-up backups (random IDs, random token): each refusal; what is taken and what is not; the part survives saving,
  loading and a second installation; no ID in the output.
- The real loader with a made-up token: it refuses the token and still starts. This proves that the check is alive.
- The owner's backup, only where `VITAEMU_CONSOLE_BACKUP` names it, otherwise skipped: the loader accepts the token, slot
  0x50A is not zero, and the home screen comes up. The test prints pass or fail only.

## Open until the first run

- Whether the token really passes: the comparison of the IDs has not been read, and our models of the ciphers have never seen
  a genuine token.
- What the firmware does differently with the kit's QA flags. It may reach hardware that no run has reached so far; that
  stops the run with a report, as always.
