# CIRCUIT Bench Telemetry Dashboard

100% offline FastAPI dashboard for the 2-ESP32 J1939 bench (`vehicle_attacker` + `protected_ecu`).

## Run on Windows

From the repository root:

```powershell
python -m dashboard.app
```

Then open: `http://127.0.0.1:8000`

## Modes

1. **Host Simulator (default on startup):**
   Runs `dashboard/sim_bridge.exe` compiled from `dashboard/sim_bridge.cpp` + `firmware/circuit_common/src/` (`DriveCycle`, `LegitScheduler`, `AttackEngine`, `parseCommand`, `StreamMonitor`). No ESP32 hardware required.
2. **USB Serial (`921600` baud):**
   Connects directly to ESP32 #1 (Bus A) and ESP32 #2 (Bus B) COM ports. Requires `pyserial`:

   ```powershell
   pip install pyserial
   ```

## Shared Stream Table

Uses `kStreams` from `firmware/circuit_common/src/circuit_j1939.h`:

- `61444` (`EEC1`, SA `0x00`, 20 ms)
- `61443` (`EEC2`, SA `0x00`, 50 ms)
- `65265` (`CCVS`, SA `0x17`, 100 ms)
- `61445` (`ETC2`, SA `0x03`, 100 ms) — **flagged as `NON-FROZEN`** (not in the original frozen PGN list)
- `65262` (`ET1`, SA `0x00`, 1000 ms)
