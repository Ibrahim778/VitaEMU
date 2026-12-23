# The touch panels

Two Atmel maXTouch controllers behind the **syscon's** serial channel 2, the front one
selected by its pin P0.1 and the back one by P0.0. The syscon's own code finds their objects
and reads them; the SoC gets the touches from the syscon. The Cmep and the ARM never see
these chips.

An exchange is two bytes with twice the register's address, bit 0 set for a read, then data.
At 0 is a block of seven bytes that says what the chip is and how many objects it has, then
six bytes for each object: type, address, size less one, instances less one, report IDs. A
checksum of three bytes follows, which is 0 and which nobody checks.

`TouchPanel` has one of each object that the syscon looks for (types 6, 7, 9, 18, 20, 22, 25,
28, 34, 38 and 51), with sizes that hold what it reads and writes (`STANDINS.md`, 101). A
command is done at once. The report, in object 34, has eight fingers of six bytes from
`+0x0E`: id, or `0x80` for none, x and y of 11 bits, force.

`ErnieBoard::set_controls` moves the fingers of the front one: the mouse in `--window`, or an
`--input` file. `ErnieBoard::touch(n)` gives either panel to a test.

Tested by `touch_panel_registers`.
