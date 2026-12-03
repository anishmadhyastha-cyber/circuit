# CIRCUIT ESP32 firmware (bench simulator, attacker, protected ECU)

| Sketch | Board | Bus | Role |
|---|---|---|---|
| `vehicle_attacker/` | ESP32 #1 via MCP2515 #3 | A (untrusted) | Normal J1939 traffic plus scripted attacks, selected over serial |
| `protected_ecu/` | ESP32 #2 via MCP2515 #4 | B (protected) | Reports what reaches Bus B: counts, gaps, timeouts, unexpected frames, signal values |
| `circuit_common/` | (library) | | Pure C++11 logic shared by both, plus the MCP2515 port layer |

## Status (read first)
- **Tested on a PC only.** The logic in `firmware/circuit_common/src` has host tests (`tests/test_common.cpp`, C++11) and a 16-mutant check (`tests/mutation_check.py`). Both sketches are only compile-checked against stub headers (`tests/stubs/`).
- **Not compiled with the ESP32 Arduino core, and not run on hardware.** First compile may need small fixes (library API differences, see below).
- Signal layouts, periods and source addresses are **lab values**: verify against J1939-71 or a DBC file before quoting them.
- **Flagged PGN (`61445` / ETC2, gear):** `61445` is in `kStreams` (`firmware/circuit_common/src/circuit_j1939.h`) for the gear/RPM/speed relationship, but it was **not** in the original frozen PGN list. One shared table (`kStreams`) is used by the ESP32s and the UNO Q gateway; the gateway allowlist is those 5 streams plus PGN `60928` (Address Claim).

## Hardware configuration (bench setup)
- **Level shifters:** 4-channel BSS138 (`3.3 V <-> 5 V`), covering `SCK`, `MOSI`, `MISO`, and `CS`.
- **MCP2515 modules:** HW-184 with **8 MHz** crystals (`CIRCUIT_MCP_CLOCK = MCP_8MHZ`).
- **ESP32 INT pins:** Both `vehicle_attacker.ino` and `protected_ecu.ino` set `#define USE_INT_PIN 0` (INT unwired; SPI polling).
- **UNO Q gateway (separate port layer):** Will use its own two-MCP2515 port layer (not `circuit_can_port.h`), keeping `INT_A` on `D2` and `INT_B` on `D3` (proposed pins `D13, D11, D12, D10, D9, D2, D3` — unverified; avoid 1.8 V JCTL/MEDIA pins).
- **Gateway frame policy:** Block allowlist violations, rate excess, out-of-range values, address-claim conflicts, and quarantined sources. Replay suspicion is only flagged and logged, never blocked.
- **Note on `replay_rec`:** Records ESP32 #1's own transmitted legitimate frames (not frames heard on Bus A) and replays them in `replay_play`.

## Install
1. Arduino IDE (or arduino-cli) with the ESP32 board package.
2. Library: **MCP_CAN_lib** by coryjfowler (header `mcp_can.h`). Check that `begin(MCP_ANY, CAN_250KBPS, MCP_8MHZ)`, `setMode`, `sendMsgBuf(id, ext, len, buf)`, `checkReceive` and `readMsgBuf(&id, &len, buf)` exist with these signatures in your installed version. All ESP32 hardware access is in `firmware/circuit_common/src/circuit_can_port.h`, so a different library is a one-file change.
3. Copy or symlink `firmware/circuit_common/` into your Arduino `libraries/` folder.
4. Crystal in `circuit_can_port.h` is set to `MCP_8MHZ` for the HW-184 8 MHz modules.
5. Serial monitor at **921600** baud, newline line ending.

## Pins (proposals; confirm against your board)
SCK 18, MISO 19, MOSI 23, CS 5 (INT 4 defined as `CIRCUIT_PIN_INT` but unused while `USE_INT_PIN 0`). Override with `-DCIRCUIT_PIN_...`. ESP32 #1 also drives **GPIO 25** high while an attack is active, for a logic-analyser trigger (confirm the pin is free). SPI clock defaults to 1 MHz (`CIRCUIT_SPI_HZ`); the CAN library may override it, check on the logic analyser.

## Bring-up with these sketches
- Bring-up steps 3 and 4 (loopback, one ESP32 and module alone): set `#define LOOPBACK_TEST 1` in the sketch. Frames stay inside the MCP2515; ESP32 #1 prints TX counts.
- If INT is not wired yet: `#define USE_INT_PIN 0` (polls over SPI).
- `FATAL,MCP2515 init failed` means: check ground, 5 V on VCC, the down-shifted MISO level, crystal setting, SPI mode and speed, and the chip-select wire.

## ESP32 #1 serial commands
```
help | status | stop | normal
attack <type> [key=value ...]
run <type> <reps> <on_ms> <off_ms> [key=value ...]      # scripted repeats, e.g. 20 runs
```
| Type | What it sends | Scenario |
|---|---|---|
| `wrong_sa` | EEC1 from SA 0x55 at 20 ms, rpm 3000 | spoof from wrong address |
| `correct_sa` | EEC1 from SA 0 at 20 ms, rpm 4500, interleaved with the real stream | spoof with the right address (the hard case) |
| `flood` | max-rate frames, default PGN 65280, SA 0x55, priority 6 (`prio=`, `pgn=`, `sa=` selectable) | flood; run at equal and higher priority than legitimate IDs |
| `claim_conflict` | legitimate claim (NAME A), then a claim for the same address with NAME B | address conflict (one physical node plays both) |
| `contextual variant=rpm_speed` / `speed_jump delta=100` / `gear_mismatch` | tampered values in the legitimate frames, same SA, same timing | contextual attack that passes the rules |
| `replay_rec` then `replay_play` | records own legitimate frames, plays them back with the same relative timing | replay |

Examples: `attack flood prio=0 dur_ms=3000`, `run correct_sa 20 3000 2000 rpm=4500`, `attack contextual variant=gear_mismatch gear=1 dur_ms=5000`.

Output lines (CSV-ish): `EVT,<t_us>,ATTACK_START,...`, `EVT,<t_us>,ATTACK_STOP,<type>,frames=N`, `TX,<ms>,<pgn>=<sent>,...,atk=,fail=` once per second. `<t_us>` is the ESP32's own clock; align with the gateway through the GPIO 25 trigger, not through the serial timestamps.

## ESP32 #2 output
`RXSTAT,<ms>,<pgn>=<count>/<timeouts>,...,unexpected=,malformed=,std=,eec1_gap_us=min/max` every second; `VAL,<ms>,rpm=,speed=,gear=,coolant=,pedal=` every 500 ms; `EVT,<t_us>,TIMEOUT|RECOVER|UNEXPECTED,...`. Commands: `v 1` (print every frame, only at low rates), `v 0`, `reset`, `status`.
- Timeout rule: no frame for max(3 x period, 100 ms).
- Counts are cumulative since boot or `reset`. **Legitimate delivery at Bus B** = frames received on ESP32 #2 divided by frames sent by ESP32 #1 over the same interval; take differences between `TX` and `RXSTAT` lines (reset both before a run). The attacker's own frames are not counted as legitimate.

## Run the host tests
```
./run_tests.sh              # ASan/UBSan tests + stub compile of both sketches
python3 tests/mutation_check.py
```

## Known limits
- Attacker and vehicle simulator share one node and one MCP2515, so there is no real contention between two senders, and the address-conflict test is one node sending two claims.
- Flood runs are limited by the MCP2515's own transmit path and the blocking send; measure the achieved rate with the logic analyser rather than assuming bus saturation.
- ESP32 #2 cannot see MCP2515 receive-buffer overflows with this library; verify no loss in bring-up step 8 by comparing counts with ESP32 #1.
- Drive cycle is a simple lab model (65 s loop), not validated against a real vehicle.
