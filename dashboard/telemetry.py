"""Telemetry parser, state store, and Simulator/USB-Serial source manager for CIRCUIT."""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass, asdict
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time
from typing import Any, Callable, Deque, Dict, List, Optional

try:
    import serial  # type: ignore
    import serial.tools.list_ports  # type: ignore
    HAS_PYSERIAL = True
except ImportError:
    serial = None
    HAS_PYSERIAL = False


ROOT_DIR = Path(__file__).resolve().parent.parent
SIM_CPP_PATH = Path(__file__).resolve().parent / "sim_bridge.cpp"
SIM_BIN_PATH = Path(__file__).resolve().parent / ("sim_bridge.exe" if os.name == "nt" else "sim_bridge")
CIRCUIT_INC_DIR = ROOT_DIR / "firmware" / "circuit_common" / "src"


# Single shared stream table mirroring kStreams in firmware/circuit_common/src/circuit_j1939.h.
STREAMS: List[Dict[str, Any]] = [
    {
        "pgn": 61444,
        "pgn_hex": "0xF004",
        "name": "EEC1",
        "signal": "Engine Speed / Torque",
        "sa": 0x00,
        "sa_hex": "0x00",
        "prio": 3,
        "period_ms": 20,
        "non_frozen": False,
    },
    {
        "pgn": 61443,
        "pgn_hex": "0xF003",
        "name": "EEC2",
        "signal": "Accel Pedal / Load",
        "sa": 0x00,
        "sa_hex": "0x00",
        "prio": 3,
        "period_ms": 50,
        "non_frozen": False,
    },
    {
        "pgn": 65265,
        "pgn_hex": "0xFEF1",
        "name": "CCVS",
        "signal": "Vehicle Speed",
        "sa": 0x17,
        "sa_hex": "0x17",
        "prio": 6,
        "period_ms": 100,
        "non_frozen": False,
    },
    {
        "pgn": 61445,
        "pgn_hex": "0xF005",
        "name": "ETC2",
        "signal": "Selected / Current Gear",
        "sa": 0x03,
        "sa_hex": "0x03",
        "prio": 6,
        "period_ms": 100,
        "non_frozen": True,
        "note": "Not in original frozen PGN list",
    },
    {
        "pgn": 65262,
        "pgn_hex": "0xFEEE",
        "name": "ET1",
        "signal": "Coolant Temp",
        "sa": 0x00,
        "sa_hex": "0x00",
        "prio": 6,
        "period_ms": 1000,
        "non_frozen": False,
    },
]

STREAM_BY_PGN = {s["pgn"]: s for s in STREAMS}


def _parse_kv_tokens(tokens: List[str]) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for tok in tokens:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def _safe_int(val: str, default: int = 0) -> int:
    try:
        return int(val, 0)
    except ValueError:
        return default


def _safe_float(val: str, default: float = 0.0) -> float:
    try:
        return float(val)
    except ValueError:
        return default


@dataclass
class TelemetryEvent:
    seq: int
    wall_ts: float
    board: str
    t_us: int
    kind: str
    severity: str
    pgn: Optional[int]
    sa: Optional[int]
    detail: str
    raw: str


class TelemetryStore:
    """Thread-safe parsed state for ESP32 #1 (Bus A) and ESP32 #2 (Bus B)."""

    def __init__(self, history_len: int = 180, log_len: int = 250) -> None:
        self._lock = threading.Lock()
        self._history_len = history_len
        self._log_len = log_len
        self._mode = "stopped"
        self._status_msg = "Idle"
        self._port_a = ""
        self._port_b = ""
        self._baud = 921600
        self._started_at = time.time()
        self.reset_data()

    def reset_data(self) -> None:
        with self._lock:
            self._seq = 0
            self._signals: Dict[str, Any] = {
                "ms": 0,
                "rpm": 0.0,
                "speed_kmh": 0.0,
                "gear": 0,
                "coolant_c": 0.0,
                "pedal_pct": 0.0,
                "updated_at": None,
            }
            self._history: Deque[Dict[str, Any]] = deque(maxlen=self._history_len)
            self._tx: Dict[int, int] = {s["pgn"]: 0 for s in STREAMS}
            self._prev_tx: Dict[int, int] = {s["pgn"]: 0 for s in STREAMS}
            self._rx: Dict[int, int] = {s["pgn"]: 0 for s in STREAMS}
            self._prev_rx: Dict[int, int] = {s["pgn"]: 0 for s in STREAMS}
            self._timeouts: Dict[int, int] = {s["pgn"]: 0 for s in STREAMS}
            self._interval_delivery: Dict[int, Optional[float]] = {s["pgn"]: None for s in STREAMS}
            self._counters: Dict[str, Any] = {
                "tx_ms": 0,
                "rx_ms": 0,
                "atk_sent": 0,
                "tx_fail": 0,
                "unexpected": 0,
                "malformed": 0,
                "std_frames": 0,
                "eec1_gap_min_us": 0,
                "eec1_gap_max_us": 0,
                "last_tx_at": None,
                "last_rx_at": None,
            }
            self._attack: Dict[str, Any] = {
                "active": False,
                "type": None,
                "params": {},
                "started_at": None,
                "last_frames": 0,
            }
            self._events: Deque[Dict[str, Any]] = deque(maxlen=self._log_len)
            self._raw_a: Deque[Dict[str, Any]] = deque(maxlen=self._log_len)
            self._raw_b: Deque[Dict[str, Any]] = deque(maxlen=self._log_len)
            self._board_a_ready = False
            self._board_b_ready = False

    def set_connection_state(
        self,
        mode: str,
        status_msg: str,
        port_a: str = "",
        port_b: str = "",
        baud: int = 921600,
    ) -> None:
        with self._lock:
            self._mode = mode
            self._status_msg = status_msg
            self._port_a = port_a
            self._port_b = port_b
            self._baud = baud
            if mode == "stopped":
                self._board_a_ready = False
                self._board_b_ready = False

    def _append_event(
        self,
        board: str,
        t_us: int,
        kind: str,
        severity: str,
        pgn: Optional[int],
        sa: Optional[int],
        detail: str,
        raw: str,
    ) -> None:
        self._seq += 1
        ev = TelemetryEvent(
            seq=self._seq,
            wall_ts=time.time(),
            board=board,
            t_us=t_us,
            kind=kind,
            severity=severity,
            pgn=pgn,
            sa=sa,
            detail=detail,
            raw=raw,
        )
        self._events.append(asdict(ev))

    def ingest_line(self, board: str, line: str) -> None:
        text = line.strip()
        if not text:
            return
        now = time.time()
        with self._lock:
            entry = {"ts": now, "line": text}
            if board == "A":
                self._raw_a.append(entry)
                self._parse_board_a(text, now)
            else:
                self._raw_b.append(entry)
                self._parse_board_b(text, now)

    def _parse_board_a(self, line: str, now: float) -> None:
        if "MCP2515 ready" in line:
            self._board_a_ready = True
            self._append_event("A", 0, "READY", "info", None, None, "ESP32 #1 MCP2515 ready (250 kbit/s)", line)
            return
        if line.startswith("FATAL,"):
            self._board_a_ready = False
            self._append_event("A", 0, "FATAL", "danger", None, None, line[6:], line)
            return
        if line.startswith("ERR,"):
            self._append_event("A", 0, "CMD_ERR", "warn", None, None, line[4:], line)
            return

        parts = line.split(",")
        tag = parts[0]

        if tag == "TX" and len(parts) >= 3:
            self._board_a_ready = True
            self._counters["tx_ms"] = _safe_int(parts[1])
            self._counters["last_tx_at"] = now
            kv = _parse_kv_tokens(parts[2:])
            for pgn in STREAM_BY_PGN:
                key = str(pgn)
                if key in kv:
                    cur = _safe_int(kv[key])
                    prev = self._tx[pgn]
                    if cur < prev:
                        self._prev_tx[pgn] = 0
                    else:
                        self._prev_tx[pgn] = prev
                    self._tx[pgn] = cur
            self._counters["atk_sent"] = _safe_int(kv.get("atk", "0"))
            self._counters["tx_fail"] = _safe_int(kv.get("fail", "0"))
            self._recompute_delivery()
            return

        if tag == "EVT" and len(parts) >= 4:
            t_us = _safe_int(parts[1])
            kind = parts[2]
            if kind == "ATTACK_START":
                atk_type = parts[3]
                kv = _parse_kv_tokens(parts[4:])
                pgn = _safe_int(kv["pgn"]) if "pgn" in kv else None
                sa = _safe_int(kv["sa"]) if "sa" in kv else None
                self._attack = {
                    "active": True,
                    "type": atk_type,
                    "params": kv,
                    "started_at": now,
                    "last_frames": 0,
                }
                detail = f"{atk_type} ({', '.join(parts[4:])})" if len(parts) > 4 else atk_type
                self._append_event("A", t_us, kind, "danger", pgn, sa, detail, line)
            elif kind == "ATTACK_STOP":
                atk_type = parts[3]
                kv = _parse_kv_tokens(parts[4:])
                frames = _safe_int(kv.get("frames", "0"))
                self._attack["active"] = False
                self._attack["last_frames"] = frames
                self._append_event("A", t_us, kind, "info", None, None, f"{atk_type} stopped ({frames} frames)", line)

    def _parse_board_b(self, line: str, now: float) -> None:
        if "MCP2515 ready" in line:
            self._board_b_ready = True
            self._append_event("B", 0, "READY", "info", None, None, "ESP32 #2 MCP2515 ready (250 kbit/s)", line)
            return
        if line.startswith("FATAL,"):
            self._board_b_ready = False
            self._append_event("B", 0, "FATAL", "danger", None, None, line[6:], line)
            return
        if line.startswith("ERR,"):
            self._append_event("B", 0, "CMD_ERR", "warn", None, None, line[4:], line)
            return

        parts = line.split(",")
        tag = parts[0]

        if tag == "VAL" and len(parts) >= 3:
            self._board_b_ready = True
            ms = _safe_int(parts[1])
            kv = _parse_kv_tokens(parts[2:])
            sample = {
                "ms": ms,
                "t": now,
                "rpm": _safe_float(kv.get("rpm", "0")),
                "speed_kmh": _safe_float(kv.get("speed", "0")),
                "gear": _safe_int(kv.get("gear", "0")),
                "coolant_c": _safe_float(kv.get("coolant", "0")),
                "pedal_pct": _safe_float(kv.get("pedal", "0")),
                "updated_at": now,
            }
            self._signals = sample
            self._history.append({
                "ms": ms,
                "t": now,
                "rpm": sample["rpm"],
                "speed": sample["speed_kmh"],
                "pedal": sample["pedal_pct"],
                "gear": sample["gear"],
                "coolant": sample["coolant_c"],
            })
            return

        if tag == "RXSTAT" and len(parts) >= 3:
            self._board_b_ready = True
            self._counters["rx_ms"] = _safe_int(parts[1])
            self._counters["last_rx_at"] = now
            kv = _parse_kv_tokens(parts[2:])
            for pgn in STREAM_BY_PGN:
                key = str(pgn)
                if key in kv and "/" in kv[key]:
                    cnt_s, to_s = kv[key].split("/", 1)
                    cur = _safe_int(cnt_s)
                    prev = self._rx[pgn]
                    if cur < prev:
                        self._prev_rx[pgn] = 0
                    else:
                        self._prev_rx[pgn] = prev
                    self._rx[pgn] = cur
                    self._timeouts[pgn] = _safe_int(to_s)
            self._counters["unexpected"] = _safe_int(kv.get("unexpected", "0"))
            self._counters["malformed"] = _safe_int(kv.get("malformed", "0"))
            self._counters["std_frames"] = _safe_int(kv.get("std", "0"))
            if "eec1_gap_us" in kv and "/" in kv["eec1_gap_us"]:
                gmin, gmax = kv["eec1_gap_us"].split("/", 1)
                self._counters["eec1_gap_min_us"] = _safe_int(gmin)
                self._counters["eec1_gap_max_us"] = _safe_int(gmax)
            self._recompute_delivery()
            return

        if tag == "EVT" and len(parts) >= 4:
            t_us = _safe_int(parts[1])
            kind = parts[2]
            kv = _parse_kv_tokens(parts[3:])
            pgn = _safe_int(kv["pgn"]) if "pgn" in kv else None
            sa = _safe_int(kv["sa"]) if "sa" in kv else None
            gap_us = _safe_int(kv["gap_us"]) if "gap_us" in kv else None
            sev = "warn" if kind == "TIMEOUT" else ("danger" if kind == "UNEXPECTED" else "info")
            stream_name = STREAM_BY_PGN[pgn]["name"] if pgn in STREAM_BY_PGN else f"PGN {pgn}"
            sa_str = f"0x{sa:02X}" if sa is not None else "?"
            gap_str = f" · gap {gap_us/1000.0:.1f} ms" if gap_us else ""
            detail = f"{stream_name} (SA {sa_str}){gap_str}"
            self._append_event("B", t_us, kind, sev, pgn, sa, detail, line)

    def _recompute_delivery(self) -> None:
        for pgn in STREAM_BY_PGN:
            d_tx = self._tx[pgn] - self._prev_tx[pgn]
            d_rx = self._rx[pgn] - self._prev_rx[pgn]
            if d_tx > 0:
                pct = min(100.0, max(0.0, (d_rx / float(d_tx)) * 100.0))
                self._interval_delivery[pgn] = round(pct, 1)
            elif self._tx[pgn] > 0:
                pct = min(100.0, max(0.0, (self._rx[pgn] / float(self._tx[pgn])) * 100.0))
                self._interval_delivery[pgn] = round(pct, 1)
            else:
                self._interval_delivery[pgn] = None

    def snapshot(self) -> Dict[str, Any]:
        with self._lock:
            stream_rows = []
            total_tx = 0
            total_rx = 0
            for s in STREAMS:
                pgn = s["pgn"]
                tx_c = self._tx[pgn]
                rx_c = self._rx[pgn]
                total_tx += tx_c
                total_rx += rx_c
                cum_pct = round(min(100.0, (rx_c / float(tx_c)) * 100.0), 1) if tx_c > 0 else None
                stream_rows.append({
                    **s,
                    "tx_count": tx_c,
                    "rx_count": rx_c,
                    "timeouts": self._timeouts[pgn],
                    "interval_delivery_pct": self._interval_delivery[pgn],
                    "cumulative_delivery_pct": cum_pct,
                })

            overall_pct = round(min(100.0, (total_rx / float(total_tx)) * 100.0), 1) if total_tx > 0 else None
            return {
                "connection": {
                    "mode": self._mode,
                    "status": self._status_msg,
                    "port_a": self._port_a,
                    "port_b": self._port_b,
                    "baud": self._baud,
                    "board_a_ready": self._board_a_ready,
                    "board_b_ready": self._board_b_ready,
                    "has_pyserial": HAS_PYSERIAL,
                    "uptime_s": round(time.time() - self._started_at, 1),
                },
                "signals": dict(self._signals),
                "history": list(self._history),
                "streams": stream_rows,
                "overall_delivery_pct": overall_pct,
                "counters": dict(self._counters),
                "attack": dict(self._attack),
                "events": list(reversed(self._events)),
                "raw_a": list(self._raw_a),
                "raw_b": list(self._raw_b),
            }


def ensure_sim_binary() -> Path:
    """Compile dashboard/sim_bridge.cpp if missing or older than sources."""
    need_build = not SIM_BIN_PATH.exists()
    if not need_build and SIM_CPP_PATH.exists():
        bin_mtime = SIM_BIN_PATH.stat().st_mtime
        if SIM_CPP_PATH.stat().st_mtime > bin_mtime:
            need_build = True
        elif any(p.stat().st_mtime > bin_mtime for p in CIRCUIT_INC_DIR.glob("*.h")):
            need_build = True

    if need_build:
        gpp = shutil.which("g++")
        if not gpp:
            raise RuntimeError("g++ not found on PATH; cannot build simulator bridge")
        cmd = [
            gpp,
            "-std=c++11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-I",
            str(CIRCUIT_INC_DIR),
            str(SIM_CPP_PATH),
            "-o",
            str(SIM_BIN_PATH),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"Failed to compile sim_bridge: {res.stderr.strip()}")
    return SIM_BIN_PATH


class SourceManager:
    """Owns the active telemetry source (C++ host simulator or live ESP32 USB Serial)."""

    def __init__(self, store: TelemetryStore) -> None:
        self._store = store
        self._lock = threading.Lock()
        self._stop_evt = threading.Event()
        self._proc: Optional[subprocess.Popen[str]] = None
        self._ser_a: Any = None
        self._ser_b: Any = None
        self._threads: List[threading.Thread] = []
        self._mode = "stopped"

    def list_ports(self) -> List[Dict[str, str]]:
        if not HAS_PYSERIAL:
            return []
        ports = []
        for p in serial.tools.list_ports.comports():
            ports.append({"device": p.device, "description": p.description or p.device})
        return ports

    def stop(self) -> None:
        with self._lock:
            self._stop_locked()

    def _stop_locked(self) -> None:
        self._stop_evt.set()
        if self._proc is not None:
            try:
                if self._proc.stdin:
                    self._proc.stdin.close()
            except Exception:
                pass
            try:
                self._proc.terminate()
                self._proc.wait(timeout=1.5)
            except Exception:
                try:
                    self._proc.kill()
                    self._proc.wait(timeout=1.0)
                except Exception:
                    pass
            try:
                if self._proc.stdout:
                    self._proc.stdout.close()
            except Exception:
                pass
            self._proc = None

        for ser in (self._ser_a, self._ser_b):
            if ser is not None:
                try:
                    ser.close()
                except Exception:
                    pass
        self._ser_a = None
        self._ser_b = None

        for th in self._threads:
            th.join(timeout=1.0)
        self._threads.clear()
        self._mode = "stopped"
        self._store.set_connection_state("stopped", "Disconnected")

    def start_simulator(self) -> None:
        with self._lock:
            self._stop_locked()
            self._store.reset_data()
            self._stop_evt.clear()
            bin_path = ensure_sim_binary()
            self._proc = subprocess.Popen(
                [str(bin_path)],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            self._mode = "simulator"
            self._store.set_connection_state("simulator", "C++ Host Simulator running")
            th = threading.Thread(target=self._read_sim_loop, daemon=True)
            th.start()
            self._threads.append(th)

    def _read_sim_loop(self) -> None:
        proc = self._proc
        if proc is None or proc.stdout is None:
            return
        while not self._stop_evt.is_set():
            line = proc.stdout.readline()
            if not line:
                break
            line = line.rstrip("\r\n")
            if line.startswith("A:"):
                self._store.ingest_line("A", line[2:])
            elif line.startswith("B:"):
                self._store.ingest_line("B", line[2:])

    def start_serial(self, port_a: str, port_b: str, baud: int = 921600) -> None:
        if not HAS_PYSERIAL:
            raise RuntimeError("pyserial is not installed (pip install pyserial)")
        if not port_a and not port_b:
            raise RuntimeError("Specify at least one COM port")
        if port_a and port_b and port_a == port_b:
            raise RuntimeError("ESP32 #1 and ESP32 #2 must use different COM ports")

        with self._lock:
            self._stop_locked()
            self._store.reset_data()
            self._stop_evt.clear()
            try:
                if port_a:
                    self._ser_a = serial.Serial(port_a, baudrate=baud, timeout=0.2)
                if port_b:
                    self._ser_b = serial.Serial(port_b, baudrate=baud, timeout=0.2)
            except Exception:
                self._stop_locked()
                raise

            self._mode = "serial"
            self._store.set_connection_state(
                "serial",
                f"USB Serial ({port_a or '-'} / {port_b or '-'} @ {baud})",
                port_a=port_a,
                port_b=port_b,
                baud=baud,
            )
            if self._ser_a is not None:
                t_a = threading.Thread(target=self._read_serial_loop, args=("A", self._ser_a), daemon=True)
                t_a.start()
                self._threads.append(t_a)
            if self._ser_b is not None:
                t_b = threading.Thread(target=self._read_serial_loop, args=("B", self._ser_b), daemon=True)
                t_b.start()
                self._threads.append(t_b)

    def _read_serial_loop(self, board: str, ser: Any) -> None:
        while not self._stop_evt.is_set():
            try:
                raw = ser.readline()
            except Exception as exc:
                self._store.ingest_line(board, f"ERR,serial read error: {exc}")
                break
            if raw:
                text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                self._store.ingest_line(board, text)

    def send_command(self, target: str, command: str) -> None:
        cmd = command.strip()
        if not cmd:
            return
        with self._lock:
            if self._mode == "simulator" and self._proc is not None and self._proc.stdin is not None:
                if target == "BOTH" and cmd == "reset":
                    self._proc.stdin.write("RESET_BOTH\n")
                    self._proc.stdin.flush()
                    self._store.reset_data()
                    return
                prefix = "A:" if target == "A" else "B:"
                self._proc.stdin.write(prefix + cmd + "\n")
                self._proc.stdin.flush()
                self._store.ingest_line(target, f"> {cmd}")
                return

            if self._mode == "serial":
                if target in ("A", "BOTH") and self._ser_a is not None:
                    self._ser_a.write((cmd + "\n").encode("utf-8"))
                    self._store.ingest_line("A", f"> {cmd}")
                if target in ("B", "BOTH") and self._ser_b is not None:
                    self._ser_b.write((cmd + "\n").encode("utf-8"))
                    self._store.ingest_line("B", f"> {cmd}")
                if target == "BOTH" and cmd == "reset":
                    self._store.reset_data()
                return

            raise RuntimeError("No active simulator or serial connection")
