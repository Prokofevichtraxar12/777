# Host-side CRSF test helper

`elrsmock.lua` encodes byte sequences and chunks for `tests/elrs.lua`.
Run `lua tests/elrs.lua` from the repository root. Do not copy this folder
to the radio. The tool only renders fields received through the CRSF queue,
including in the simulator.