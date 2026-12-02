# CIRCUIT: System Specification v0.2

**Date:** 2 December 2026  
**Status:** Prototype specification (Team working specification)  
Values marked *(proposed)* are filled in so the team can start building, but must be verified against hardware or the J1939 reference before integration.

## What changed from v0.1

- Threat model and gateway placement added (Section 2).
- Rules now have a decided action each. The old source-address-conflict rule, which cannot be detected from the CAN ID alone, is replaced by an allowlist plus rate rule, with address-claim monitoring as a stretch goal.
- ML anomaly scoring is no longer optional. It triggers asynchronous quarantine, with a deterministic fallback. Contextual attack added.
- STM32-to-Linux interface contract added (Section 10).
- Log is a keyed HMAC chain with an anchored head hash.
- Evaluation plan, attack labelling and a 24-hour schedule with gates added.
- Source addresses, periods, signal layouts and bounds filled in as proposed values.

---

## 1. Purpose

CIRCUIT is a bench-scale prototype of an offline, J1939-aware cybersecurity gateway for a simulated heavy-vehicle network. It demonstrates how a gateway can:

1. Receive J1939 messages from an untrusted CAN segment.
2. Apply deterministic rules and block messages that violate policy.
3. Detect cross-signal inconsistencies that rules miss, using an on-device model, and quarantine the offending signal.
4. Forward permitted messages to a separate protected CAN segment.
5. Record every security decision in a tamper-evident log.
6. Show all of this on a local dashboard with no internet connection.

This is a controlled laboratory demonstration. It is not certified for installation in a real vehicle and must not be connected to safety-critical vehicle systems.

---

## 2. Threat model and boundary

- **Where the gateway sits (target deployment):** In-line between the diagnostic / add-on segment of a vehicle network (untrusted) and the protected powertrain network.
- **Realistic threats it addresses:**
  - A device plugged into the diagnostic or maintenance port.
  - A counterfeit or compromised replacement ECU (supply chain).
  - A faulty or malicious add-on device.
  - Tampering during servicing.
- **Bench simplification:** ESP32 #1 (legitimate traffic) and ESP32 #2 (attacker) both sit on Bus A. In a real vehicle the legitimate ECUs would mostly be on the protected side. The bench puts legitimate traffic on Bus A so that there is something to forward.
- **Protection boundary:** The gateway controls only traffic crossing from Bus A to Bus B. A compromised node already on Bus B is outside its protection.
- **Fail-safe behaviour (bench):** If the gateway stops, Bus B goes silent (fail-closed) and the protected ECU shows a timeout. A production unit would need a hardware bypass and certified fail-safe design, which this prototype does not attempt.

---

## 3. Scope and limitations

- **Included:** Classical CAN with 29-bit identifiers; J1939-style parsing and simulated signals; two physically separate CAN buses joined only through the gateway; three ESP32 simulated nodes; an Arduino UNO Q gateway; deterministic rules; Isolation Forest scoring with quarantine; local log and dashboard.
- **Not included:** Connection to a real vehicle; safety certification; cryptographic authentication of ECUs; any claim that an anomalous message is necessarily malicious; any claim of protecting traffic that does not cross the gateway.
- **Known technical limits (state these in the pitch):**
  - J1939 has no sender authentication. A frame with a valid (PGN, source address) pair sent by an attacker looks identical at the ID level to a legitimate one. The gateway can catch it only through rate, timing, payload plausibility, or cross-signal context.
  - Replay of a well-timed frame carrying a currently plausible value cannot be reliably detected.
  - Where the attacker and the legitimate sender share one (PGN, SA) identity, the gateway cannot tell their frames apart. Its response is to deny that signal (quarantine), which also blocks legitimate frames of that signal. This is a deliberate fail-safe trade-off.
  - Where ECUs can be changed, message authentication is the stronger fix. CIRCUIT targets vehicles where they cannot.

---

## 4. System architecture

```text
            BUS A (untrusted / diagnostic + add-on side)
   +------------------+      +------------------+
   | ESP32 #1         |      | ESP32 #2         |
   | Vehicle ECU sim  |      | Attack sim       |
   +--------+---------+      +---------+--------+
            +------------+-------------+
                         |  CAN interface A
              +----------v-----------+
              |     ARDUINO UNO Q    |
              | STM32: parse, rules, |
              |  allow/block, forward|
              |  quarantine, counters|
              | Linux: ML scoring,   |
              |  log, dashboard      |
              +----------+-----------+
                         |  CAN interface B
            BUS B (protected side)
               +---------v----------+
               | ESP32 #3           |
               | Protected ECU sim  |
               +--------------------+
```

The two buses must stay electrically separate. Never connect the two CAN-H wires, or the two CAN-L wires, directly together. The gateway is the only bridge.

---

## 5. Hardware roles

- **ESP32 #1 — Vehicle ECU simulator:** Generates repeatable drive-cycle signals (idle, accelerate, cruise, brake) from a CSV profile, encodes them as J1939 frames with extended 29-bit IDs, and transmits at the agreed periods. It has a labelled compromised mode, switched by serial command, in which it keeps the correct identity, period and in-range values but sends cross-signal-inconsistent data (test T5).
- **ESP32 #2 — Attack simulator:** Runs the controlled test cases in Section 13. It prints each test label to Serial and emits start and stop markers so runs can be labelled for evaluation.
- **ESP32 #3 — Protected ECU simulator:** Receives frames from Bus B only, decodes the agreed PGNs, counts frames per PGN, and displays RPM, speed and temperature. It also shows the time since the last valid message per PGN, so a silent bus under fail-closed is visible and looks deliberate.
- **Arduino UNO Q — Gateway:**
  - **STM32 side (fast path, per frame):** Receive, validate, parse J1939, apply rules, forward or drop, maintain the quarantine list, keep counters and timestamps, and send compact windows and events to Linux. It never waits on Linux.
  - **Linux side (slow path):** Score windows with the model, send quarantine commands, write the log, serve the dashboard.
  - The exact division and the STM32-to-Linux transport must be validated against the board's supported peripherals and the Arduino Bridge API.

---

## 6. CAN hardware and wiring

- Every ESP32 on a physical bus needs an external CAN transceiver (the ESP32's TWAI controller alone is not enough), with logic-level compatibility and a common ground.
- The gateway needs two independent CAN interfaces. Interface A and Interface B are each connected to one bus only. If an external MCP2515 is used, confirm its crystal frequency (commonly 8 or 16 MHz, which the driver's bit timing must match), its logic voltage against the STM32's 3.3 V, its SPI wiring and its achievable throughput.
- Terminate each bus independently with two 120 ohm resistors at the physical ends. Measure about 60 ohm between CAN-H and CAN-L with power off. Check whether breakout boards already include a terminator.
- **Bitrate:** 250 kbit/s on both buses *(proposed)*. All nodes on a bus must match. Verify that every controller and transceiver supports it.

---

## 7. J1939 message specification

**Frame format:** Classical CAN, 29-bit extended identifier, up to 8 data bytes. The J1939 identifier is priority (3 bits), PGN (18 bits) and source address (8 bits).

### 7.1 Configuration values *(proposed)*

| Setting | Value |
| --- | --- |
| Bitrate | 250 kbit/s |
| Vehicle ECU source address | `0x00` for all four PGNs |
| Attacker wrong-identity source address | `0x31` (arbitrary simulation value) |
| Protected ECU source address | `0x10` (receive-only in this prototype) |
| Reserved, do not use | `0xFE` (null) and `0xFF` (global) |
| Default priority | `3` for EEC1 and EEC2, `6` for CCVS and ET1 |

| PGN | Name | Period (simulation) | Allowed (PGN, SA) |
| --- | --- | --- | --- |
| 61444 | EEC1, engine speed | 20 ms | `(61444, 0x00)` |
| 61443 | EEC2, accelerator pedal | 50 ms | `(61443, 0x00)` |
| 65265 | CCVS1, vehicle speed | 100 ms | `(65265, 0x00)` |
| 65262 | ET1, engine coolant temperature | 1000 ms | `(65262, 0x00)` |

Periods are simulation values, not universal vehicle specifications. Real J1939 repetition rates are defined in J1939-71 and some are engine-speed dependent. Verify before presenting.

### 7.2 Signal layouts *(proposed, verify against J1939-71 or a DBC file before coding)*

Bytes are numbered from 1. Unused bytes are filled with `0xFF`. Multi-byte values are little-endian.

| PGN | Signal (SPN) | Bytes | Scaling |
| --- | --- | --- | --- |
| 61444 | Engine speed (190) | 4-5 | 0.125 rpm per bit |
| 61443 | Accelerator pedal position 1 (91) | 2 | 0.4 percent per bit |
| 65265 | Wheel-based vehicle speed (84) | 2-3 | 1/256 km/h per bit |
| 65262 | Engine coolant temperature (110) | 1 | 1 degree C per bit, offset -40 |

The team must record the confirmed layouts, offsets and not-available values in `j1939_config.json` and use shared test vectors in all code. A PGN number alone does not define the payload.

### 7.3 Simulation signal bounds *(proposed)*

| Signal | Bound |
| --- | --- |
| Engine speed | 0 to 3500 rpm |
| Vehicle speed | 0 to 120 km/h |
| Coolant temperature | 20 to 110 degrees C |
| Accelerator position | 0 to 100 percent |

These are simulation bounds, not vehicle specifications.

---

## 8. Gateway processing flow

For each frame received on Bus A:

1. **Receive:** Capture identifier, extended flag, DLC, payload and a monotonic receive timestamp.
2. **Validate frame:** Supported format, DLC, parsable identifier.
3. **Parse J1939:** Extract priority, PGN and source address.
4. **Apply rules (Section 9)** in order. The first `BLOCK` decision ends processing.
5. **Decide:** `ALLOW` (forward), `FLAG` (forward and log an anomaly), or `BLOCK` (drop and log).
6. **Forward:** Transmit allowed and flagged frames on Bus B, unchanged.
7. **Record:** Send the event and decision to the Linux side without waiting.
8. **Analyse:** The Linux side scores 500 ms windows and may issue a quarantine command (Section 10).

**Policy requirement:** Every rule states its action. `FLAG` means forward and log. It never silently means block. The gateway must keep forwarding and filtering even if Linux and the dashboard are down.

---

## 9. Deterministic rules

| Rule | Condition | Action |
| --- | --- | --- |
| R01 | Unsupported or malformed frame (not extended, DLC not 8, unparsable) | `BLOCK` |
| R02 | `(PGN, SA)` pair not on the allowlist | `BLOCK` |
| R03 | Per-`(PGN, SA)` rate exceeds 1.5 times the nominal rate (token bucket, burst of 3) | `BLOCK` the excess frames |
| R04 | Address-claim conflict (PGN 60928: a claimed SA claimed again with a different NAME). *Stretch goal* | `BLOCK` and log |
| R05 | Decoded signal outside simulation bounds | `BLOCK` |
| R06 | Byte-identical payload repeated more than N times in a row for a signal expected to vary | `FLAG` |
| R07 | `(PGN, SA)` on the quarantine list set by Linux | `BLOCK` |

Thresholds are configurable and documented in `j1939_config.json`.

**Honest notes:**

- R03 on a shared identity drops frames in excess of the allowed rate. It cannot tell which frames were legitimate, so some legitimate frames may be dropped and some injected ones forwarded. Report the measured delivery rate rather than claiming perfect separation.
- A source address is not proof of ECU identity. Repeated frames alone do not prove replay. An out-of-bounds value is an anomaly, not proof of an attack.

---

## 10. Anomaly detection, quarantine and the STM32-to-Linux contract

### 10.1 Model

- Isolation Forest (`scikit-learn`), trained only on normal drive-cycle windows from the simulator.
- Window length: 500 ms.
- Features per window: message count per PGN, mean RPM, mean speed, mean coolant temperature, mean accelerator position, RPM-to-speed relationship, deltas of RPM and speed, count of rule violations, missing or stale expected messages.
- Output: an anomaly score. The model does not identify an attacker.

### 10.2 Quarantine

- **Trigger:** A `(PGN, SA)` identity whose window score stays beyond the threshold for N consecutive windows *(proposed N = 3, so 1.5 s)*. Tune the threshold on the false-positive rate first.
- **Action:** Linux sends a quarantine command for that `(PGN, SA)`. The STM32 adds it to the quarantine list and applies R07.
- **Scope:** Only the named signal is quarantined. Other signals continue to flow.
- **Release:** Automatic expiry after a configurable time *(proposed 10 s)*, or manual release from the dashboard.
- **Effect on the protected side:** The quarantined signal times out, which the protected ECU displays.
- **Fallback:** If Linux or the model is unavailable, the STM32 keeps applying rules R01 to R07 with the last quarantine list, and the dashboard shows ML unavailable.

### 10.3 Interface contract *(transport TBD pending the Arduino Bridge API check)*

All messages are small, structured and versioned. Proposed fields:

| Message | Direction | Fields |
| --- | --- | --- |
| `window` | STM32 to Linux | `seq`, `t_ms`, `window_ms`, per-`(PGN, SA)` counts, allowed and blocked counts by rule, mean signal values, signal deltas |
| `event` | STM32 to Linux | `event_id`, `t_ms`, `bus`, `can_id`, `pgn`, `sa`, `dlc`, `payload` hex, `rule_id`, `decision` |
| `quarantine` | Linux to STM32 | `pgn`, `sa`, `duration_s`, `reason` |
| `release` | Linux to STM32 | `pgn`, `sa` |
| `status` | both | `uptime`, `counters`, `quarantine_list`, `ml_available` flag |

The STM32 sends windows and events, never every raw frame, so the link cannot become the bottleneck.

---

## 11. Forensic log

Each record contains: event ID, monotonic time, bus, CAN ID, PGN, source address, DLC and payload, rule ID or anomaly reason, decision (`ALLOW`, `FLAG` or `BLOCK`), optional anomaly score, previous-record hash and current-record hash.

**Integrity design:**

- Each record hash is HMAC-SHA-256 over the record plus the previous hash, using a key stored outside the log database.
- The latest head hash and record count are shown on the dashboard and exported at the end of each session (printed or as a QR code). This is the anchor.
- Verification recomputes the chain and compares the head hash and count with the anchor.

**What this proves:** Changes to, or deletion of, past records are detectable by anyone holding the anchor. It does not prove an event was recorded correctly, and it does not protect a compromised gateway.

**Demo (T8):** Edit one stored row and run verification. It fails at that exact record. Truncating the log also fails against the anchored count.

---

## 12. Local dashboard

Accessible locally with no internet connection. Proposed stack: FastAPI with a simple HTML page.

**Minimum display, in this build order:**

1. Forensic report view: attack type, timestamp, PGN and source address, rule or anomaly reason, decision, anomaly score, log verification status.
2. Counters: Bus A received, Bus B forwarded, allowed, flagged, blocked, quarantined signals.
3. Recent events with timestamp, PGN, SA, reason and decision.
4. Current decoded vehicle values and anomaly score or status.
5. Gateway status and head hash.

The gateway's forwarding must never depend on the dashboard being open.

---

## 13. Test cases *(controlled bench tests, not instructions for attacking a real vehicle)*

| ID | Test | Expected result |
| --- | --- | --- |
| T0 | Normal drive cycle | All frames forwarded, no flags |
| T1 | Wrong-identity spoof: EEC1 sent from SA `0x31` | R02 blocks |
| T2 | Right-identity injection: extra EEC1 from SA `0x00` | R03 drops excess frames; report measured delivery of legitimate frames |
| T3 | Flood at high rate (unlisted identity or allowed identity) | R02 or R03 blocks; legitimate delivery stays near baseline |
| T4 | Out-of-bounds value | R05 blocks |
| T5 | Contextual anomaly: ESP32 #1 in compromised mode sends in-range, correctly timed values that are inconsistent (for example, high RPM with zero speed and zero accelerator) | Rules pass it; model scores it; quarantine of the EEC1 identity; protected ECU shows the signal timing out |
| T6 | Address-claim conflict *(stretch)* | R04 blocks and logs |
| T7 | Replay-like repeated identical frames | R06 flags; R03 acts if the rate is exceeded |
| T8 | Log tampering | Verification fails at the altered record |

T5 models a compromised or counterfeit ECU. It has the right identity and period, so it is the case that only cross-signal analysis can catch, and quarantining that identity does not harm any legitimate sender.

---

## 14. Evaluation plan

- Run each of T1 to T7 at least 20 times by script (10 if time is short), plus several minutes of T0.
- **Labels:** The attack simulator prints start and stop markers over Serial. The laptop records these with host timestamps, which gives tens-of-milliseconds resolution. That is enough for rates and detection latency at the 100 ms scale.
- **Metrics:**
  - Detection rate per test
  - False-positive rate (flagged or blocked windows in normal-only runs divided by total windows)
  - Detection latency (first attack frame to first drop or quarantine, from STM32 timestamps)
  - Gateway forwarding latency (receive to transmit-complete, from STM32 internal timestamps or a GPIO toggle on a logic analyser)
  - Legitimate-frame delivery percentage
  - Dropped-frame counts
- Do not invent or estimate performance figures. Record test conditions with every number.
- **Caveat to state:** The attacks are generated by the team, so measured detection rates are optimistic relative to a real adversary.

---

## 15. Team roles and 24-hour plan

| Role | Owns |
| --- | --- |
| A | Vehicle and attacker ESP32 firmware, evaluation scripts, demo script. Also keeps the shared configuration and approves changes to message definitions |
| B | STM32 gateway firmware: dual CAN, parser, rules, forwarding, quarantine, counters |
| C | Linux side: Bridge receiver, Isolation Forest, quarantine commands, HMAC log, tamper demo |
| D | Protected ECU, dashboard, slides and pitch |

All members use the same configuration files.

### Before the event

- Order any missing transceivers (plus a spare) now.
- Run one forwarding test with both UNO Q CAN interfaces, one ESP32 on each bus, passing one frame through.
- Confirm ESP32 model and TWAI pins, UNO Q CAN and SPI pins, MCP2515 crystal and logic voltage.
- Agree the contents of `j1939_config.json`, `j1939_defs.h` and the interface contract (check the hackathon rules on what may be prepared in advance).

### During the 24 hours

| Hours | Work | Gate |
| --- | --- | --- |
| 0-1 | Freeze configuration and interface contract; wire both buses; check termination | Files agreed |
| 1-5 | A: vehicle simulator and drive-cycle CSV. B: pass-through. C: model and log on CSV data (no hardware). D: protected ECU, dashboard skeleton | **H5:** ESP32 #1 to gateway to ESP32 #3, at least 99 percent of frames delivered |
| 5-10 | B: allowlist and rate rules. A: attacker (T1 to T4, T7, markers). Bridge link live. Dashboard shows real counters | **H10:** T1 and T3 blocked on hardware |
| 10-15 | C: window scoring and quarantine. A: compromised mode (T5). Events flow into log and dashboard | **H15:** T5 quarantined with no false triggers on normal driving |
| 15-18 | Tamper demo, forensic report, evaluation runs, latency measurement | **H18:** feature freeze |
| 18-20 | Backup demo video; sleep in shifts | Video saved |
| 20-23 | Rehearse the demo 5 or more times; finish slides | Demo under 4 minutes |
| 23-24 | Buffer and reset | Ready |

### Fallbacks

- **H5 not met by H8:** Run the gateway logic on virtual buses (Linux SocketCAN `vcan`) with ESP32s as serial traffic sources, and say so plainly.
- **H10 not met:** Merge the vehicle and attacker onto one ESP32 with a mode switch.
- **H15 not met:** Show the model as alert-only with the live anomaly score, and state that quarantine is not yet wired in.

### Cut list *(in this order)*

1. R04 and T6 (address-claim).
2. T7 (replay-like).
3. Dashboard polish beyond the forensic report and counters.
4. Evaluation runs reduced to 10 per test.

**Never cut:** pass-through, R02 and R03 blocking, the HMAC log with the tamper demo, and one ML-caught attack (T5).

---

## 16. Acceptance criteria

- [ ] All three ESP32 firmware projects compile.
- [ ] Vehicle simulator emits the agreed extended CAN frames.
- [ ] Protected ECU decodes the agreed messages.
- [ ] Gateway receives on Bus A and forwards permitted frames to Bus B.
- [ ] A blocked frame (T1) does not reach the protected ECU.
- [ ] T5 is detected by the model and the signal is quarantined.
- [ ] Flagged and blocked events appear in the log and dashboard.
- [ ] Verification detects an altered record and a truncated log.
- [ ] Metrics from Section 14 recorded with test conditions.
- [ ] The demonstration works offline and can be repeated.

Do not claim a test passed until the team has observed and recorded it. Software tests do not establish that physical CAN communication works, and a single connected bus does not prove two-bus forwarding.

---

## 17. Repository structure

```text
CIRCUIT/
  README.md
  SPEC.md
  docs/            architecture, wiring, pin map, latency method, test plan
  shared/          j1939_config.json, j1939_defs.h, test vectors
  sim/             vehicle.py, attacks.py, reference_gateway.py (virtual CAN)
  firmware/
    vehicle_ecu/  attacker/  protected_ecu/
    gateway/       gateway.ino, can_interface, j1939_parser, rule_engine,
                   forwarder, quarantine, stats, bridge_link
  linux/
    gateway_service.py
    ml/            features.py, train.py, predict.py
    forensics/     database.py, integrity.py, tamper_demo.py
    dashboard/     app.py, templates/
  eval/            run_attacks.py, metrics.py, results/
  data/            drive-cycle CSVs, trained model
  tests/
```

Each Arduino sketch must sit in a folder of the same name. Check how UNO Q App Lab expects the sketch and Python sides to be laid out before committing to this structure.

---

## 18. Open decisions that still need hardware or reference checks

- Exact ESP32 board model and TWAI pins.
- UNO Q CAN controller and SPI pin availability for both buses.
- MCP2515 crystal frequency and logic voltage; transceiver model and voltage compatibility.
- Whether the second CAN interface sustains the frame rate (about 80 frames per second nominal in this design, which should be comfortable).
- Confirmed J1939-71 layouts, scaling, offsets, not-available values and real repetition rates.
- Transport for the STM32-to-Linux link (Arduino Bridge API).
- Model threshold and N, tuned on the false-positive rate.
- Storage and display of the anchored head hash.

Do not treat an open decision as implemented. Update this document when a decision is made and tested.
