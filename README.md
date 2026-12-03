# CIRCUIT — ESP32 Vehicle & Attacker Firmware

Bench-scale prototype firmware for two ESP32 boards (Arduino framework) simulating Bus A J1939 traffic for the **CIRCUIT** cybersecurity gateway demo.

> **Important:** All J1939-71 signal layouts, periods, scalings, offsets, and simulation bounds in `shared/j1939_config.json` and `shared/j1939_defs.h` are **PROPOSED** values. Verify them against SAE J1939-71 or a confirmed DBC before hardware integration.
> Physical CAN bus communication has **not** been tested; by default `CAN_ENABLED` is `0` (Serial output only).

---

## Repository Files

- `shared/j1939_config.json` — Single source of truth for protocol constants, addresses, PGNs, periods, signal layouts, and simulation bounds.
- `shared/j1939_defs.h` — C/C++ header with constants, 29-bit J1939 ID build/parse helpers, bounds checks, and signal encoders/decoders.
- `shared/test_vectors.json` — Known ID and payload byte-array test vectors.
- `firmware/vehicle_ecu/vehicle_ecu.ino` — ESP32 #1 Vehicle ECU simulator (60 s drive cycle + compromised mode).
- `firmware/attacker/attacker.ino` — ESP32 #2 Attacker / fault-injection simulator (5 controlled tests).
- `tools/sync_shared.py` — Copies `shared/j1939_defs.h` into both sketch folders (`--check` verifies sync).
- `tests/test_encoding.py` — Verifies `shared/test_vectors.json` against a Python re-implementation of the encoders/decoders.

---

## Prerequisites & Assumed Toolchain

- **Arduino IDE 2.x** (or `arduino-cli`) with **ESP32 Arduino Core 3.0.x** (ESP-IDF v5.x), which provides `driver/twai.h`.
- **Python 3.10+** (standard library only) for `tools/sync_shared.py` and `tests/test_encoding.py`.

---

## Sync, Build, and Flash

1. **Sync the shared header** whenever `shared/j1939_defs.h` changes (Arduino IDE only includes headers inside each sketch folder):

   ```bash
   python tools/sync_shared.py
   ```

2. **Verify encoding test vectors**:

   ```bash
   python -m unittest discover -s tests -v
   ```

3. **Build & flash in Arduino IDE**:
   - Open `firmware/vehicle_ecu/vehicle_ecu.ino` for **ESP32 #1** (and `firmware/attacker/attacker.ino` for **ESP32 #2**).
   - Select your ESP32 board and COM port.
   - Leave `#define CAN_ENABLED 0` to test over USB Serial without CAN transceivers.
   - When external 3.3 V CAN transceivers (e.g., SN65HVD230 / TJA1051T/3) are wired, set `#define CAN_ENABLED 1` and verify `CAN_TX_PIN` (`GPIO_NUM_5`) and `CAN_RX_PIN` (`GPIO_NUM_4`) match your wiring.
   - Click **Upload**.

---

## Serial Commands (`115200` baud)

### ESP32 #1 — `vehicle_ecu.ino`

Runs a deterministic 60-second looping drive cycle (`IDLE` 0–10 s -> `ACCEL` 10–25 s -> `CRUISE` 25–45 s -> `BRAKE` 45–60 s) with gradual coolant warm-up (`25 C` -> `88 C`), emitting:

- `EEC1` (`0x0CF00400`, 20 ms) — Engine speed (SPN 190)
- `EEC2` (`0x0CF00300`, 50 ms) — Accelerator pedal position 1 (SPN 91)
- `CCVS1` (`0x18FEF100`, 100 ms) — Vehicle speed (SPN 84)
- `ET1` (`0x18FEEE00`, 1000 ms) — Engine coolant temperature (SPN 110)

| Command | Action |
| --- | --- |
| `n` | Switch to **NORMAL** mode (consistent drive cycle). |
| `c` | Switch to **COMPROMISED** mode (Test T5: SA `0x00`, normal periods, in-bounds values, but `RPM = 2200` with `speed = 0 km/h` and `pedal = 0 %`). |

### ESP32 #2 — `attacker.ino`

Send commands terminated with newline (`\n` or `\r\n`). Every test prints `#MARK START <test>` and `#MARK STOP <test>` and auto-stops after `<sec>`.

| Command | Action |
| --- | --- |
| `1 <sec>` | **Wrong-identity spoof**: sends `EEC1` from `SA 0x31` (`0x0CF00431`) every 20 ms. |
| `2 <sec>` | **Right-identity injection**: sends extra `EEC1` from `SA 0x00` (`0x0CF00400`) every 10 ms (100 fps). |
| `3 <sec> [fps]` | **Flood**: sends `EEC1` from `SA 0x31` at `[fps]` (default `300`, hard-capped at `1000` fps). |
| `4 <sec>` | **Out-of-bounds value**: sends `EEC1` from `SA 0x00` with `4500.0 rpm` (> `3500 rpm` bound) every 50 ms. |
| `5 <sec>` | **Replay-like**: repeats one byte-identical `EEC1` frame (`SA 0x00`, `1800.0 rpm`) every 20 ms. |
| `r <fps>` | Sets default flood rate (`1..1000` fps) without starting a test. |
| `0` | Immediately stops any active test and prints `#MARK STOP <test>`. |

> Note: With `CAN_ENABLED 0` at `115200` baud, Test 3 flood at >= `300` fps can exceed UART Serial throughput (~11.5 KB/s) and throttle the print rate; raise `SERIAL_BAUD` to `921600` if full-rate Serial logging is required.
