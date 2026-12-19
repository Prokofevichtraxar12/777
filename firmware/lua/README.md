# Zarnitsa 1 — EdgeTX / TX12 (128×64)

Copy the raw scripts to the SD card, keeping their filenames:

| SD path | Purpose |
| --- | --- |
| `/SCRIPTS/TOOLS/elrs.lua` | **Zarnitsa 1** — configure the module |
| `/SCRIPTS/TOOLS/znstat.lua` | **Zarnitsa 1 Stats** — read the local TX's pair report |
| `/SCRIPTS/TELEMETRY/znmon.lua` | **znmon** — read the model's telemetry sensors |

Run one tool at a time. The two tools consume the same CRSF Lua queue.
The `mockup` directory is for host tests only; no script on the radio loads it.

## Configure the module

1. On the bench with propellers removed and the model disarmed, power the TX
   module. In **MDL → Model Setup** enable **CRSF** for the module in use
   (External RF for the module bay). For an internal CRSF module, also check
   **SYS → Hardware → Internal RF**.
2. Hold **SYS**, open **Tools → Zarnitsa 1**, and wait for the progress bar
   to finish. `Waiting for TX...` means there is no module reply yet. Check
   module power, model RF protocol and Lua CRSF support. **RTN** exits while
   waiting. No telemetry sensor discovery is needed for this tool.
3. Turn the wheel to select a row. Press it to open a folder or edit a
   setting, turn to change the blinking value, then press again to send.
   **RTN** cancels an edit or goes up one folder. Bracketed commands can
   start immediately; follow the prompt when confirmation is requested.
4. Wait for readback. `Not sent - retry` means the outgoing queue did not
   accept the request. A queued request alone does not prove the TX applied it.
   At the TX root **RTN** reloads the fields. Select **[EXIT]** to close.

For **Packet Rate**, connect a matching RX with live RC input and telemetry
before editing. Remain disarmed. The slow-link menu offers **7, 14, 24, 44, 3 Hz**
in that order. Standard telemetry is 1:8 at 3 Hz and 1:4 otherwise.
The TX may retain the old value during `Rate: wait RX`.
`Rate unchanged` means the request expired. Wait for telemetry to return,
reload the menu and verify the actual rate and controls before use.

The tool uses device ping/info (`0x28`/`0x29`), parameter read/entry
(`0x2C`/`0x2B`) and write (`0x2D`) with handset `0xEA` and TX `0xEE`.
It keeps the firmware's `0x454C5253` device signature for status polling
(`0x2D` field zero → `0x2E`). Fields, including **Other Devices** entries
when present, come from the connected CRSF devices. Empty selection slots
are skipped without renumbering the wire values.

## Read-only displays

- **SYS → Tools → Zarnitsa 1 Stats** uses this firmware's local `0x76`
  frame. `NO TX DATA` means no fresh local report for three seconds, not
  necessarily loss of the radio link. `DOWN` includes telemetry off.
  `Map stale` suppresses the old RX map. No write or poll is sent.
- For **znmon**, discover CRSF sensors in the model's Telemetry page,
  stop discovery, then assign `znmon` to a **Script** telemetry screen.
  Open the screen to sample `RQly`, `TQly`, `1RSS`, `TRSS`, `RSNR`, `TSNR`
  and `RFMD` once per second. RFMD codes 40/41/42/43/44 mean 24/14/7/44/3 Hz;
  these are not the editable menu indices or measured packet throughput.
  No link gives `NO TELEMETRY`. Missing or stale values give `---`.
  With [getSourceValue](https://luadoc.edgetx.org/2.11/api-reference/variables/getsourcevalue/)
  both `isCurrent` and `isFresh` must be true. Legacy `getValue` cannot
  verify per-sensor age; ambiguous zeroes are suppressed. A quality drop
  of more than ten points below the smoothed baseline after ten consecutive
  samples can be announced at most once per five seconds. This is not a failsafe.
- Optional packed Temp pages require explicitly named, compatible sources
  in `packed` (four per row, up to five rows, `false` for gaps). The firmware
  does not supply these sensors. Do not use ordinary temperatures. The wheel
  changes pages. A zero word or signed byte −128 is treated as absent.

From the repository root, run `lua tests/elrs.lua`, `lua tests/znmon.lua`
and `lua tests/stats.lua` with Lua 5.2–5.4. These are simulated interface
tests, not hardware or over-the-air verification.
