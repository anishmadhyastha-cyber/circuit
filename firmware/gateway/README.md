# CIRCUIT Arduino UNO Q Gateway Firmware (STM32U585 Fast Path)

## Status (Read First)
- **Not compiled against `arduino:zephyr` (UNO Q core) and not tested on UNO Q hardware.** Only syntax-checked against host stub headers (`tests/stubs/`).
- Uses a **dedicated dual-MCP2515 port layer** (`unoq_can_port.h`), completely separate from ESP32's `circuit_can_port.h`.
- Uses the **single shared stream table** (`kStreams` in `firmware/circuit_common/src/circuit_j1939.h`) plus PGN `60928` (Address Claim).
  - **Flagged PGN (`61445` / ETC2, gear):** Included in `kStreams` for gear/RPM/speed consistency, but **not** in the original frozen PGN list.

## Proposed Pinout (Unverified — Confirm on UNO Q Hardware)
All header pins on the UNO Q are strictly **3.3 V logic**. **Avoid 1.8 V `JCTL` / `MEDIA` pins.**
Connect through 4-channel BSS138 level shifters to 5 V HW-184 MCP2515 modules (`8 MHz` crystal = `MCP_8MHZ`):

| UNO Q Pin | Signal | Target |
|---|---|---|
| `D13` | `SCK` | Shared `MCP2515 #1` & `#2` (via shifters) |
| `D11` | `MOSI` | Shared `MCP2515 #1` & `#2` (via shifters) |
| `D12` | `MISO` | Shared `MCP2515 #1` & `#2` (via shifters) |
| `D10` | `CS_A` | `MCP2515 #1` (Bus A — Untrusted) |
| `D9` | `CS_B` | `MCP2515 #2` (Bus B — Protected) |
| `D2` | `INT_A` | `MCP2515 #1` active-low interrupt |
| `D3` | `INT_B` | `MCP2515 #2` active-low interrupt |

## Frame Policy
- **Blocked (`GW_BLOCK`):**
  - `R01`: Non-extended, `DLC != 8`, or reserved SA (`0xFE`, `0xFF`)
  - `R02`: `(PGN, SA)` not in `kStreams` + `60928`
  - `R03`: Rate > `1.5x` nominal (token bucket, burst of 3)
  - `R04`: Address-claim (`60928`) SA claimed with a different 64-bit `NAME`
  - `R05`: Decoded signal out of bounds (or NA primary signal)
  - `R07`: Active quarantine entry set by UNO Q Linux ML service
- **Flagged & Forwarded (`GW_FLAG` — NEVER blocked):**
  - `R06`: Replay suspicion (> 5 consecutive byte-identical `EEC1` payloads)
