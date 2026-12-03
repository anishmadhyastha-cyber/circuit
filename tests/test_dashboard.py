"""Unit and integration tests for the CIRCUIT offline bench dashboard."""

from __future__ import annotations

import json
import os
from pathlib import Path
import time
import unittest

from fastapi import HTTPException

from dashboard.telemetry import SourceManager, TelemetryStore


class TestTelemetryParser(unittest.TestCase):
    def test_parses_tx_rxstat_val_and_events(self) -> None:
        store = TelemetryStore()
        store.ingest_line("A", "MCP2515 ready, 250 kbit/s")
        store.ingest_line("B", "MCP2515 ready, 250 kbit/s")
        store.ingest_line("A", "TX,1000,61444=50,61443=20,65265=10,61445=10,65262=1,atk=0,fail=0")
        store.ingest_line(
            "B",
            "RXSTAT,1000,61444=49/0,61443=20/0,65265=10/0,61445=10/0,65262=1/0,"
            "unexpected=0,malformed=0,std=0,eec1_gap_us=19850/20150",
        )
        store.ingest_line("B", "VAL,1000,rpm=1450.5,speed=42.3,gear=4,coolant=65,pedal=31.2")
        store.ingest_line("A", "EVT,1200000,ATTACK_START,wrong_sa,sa=0x55,prio=3,pgn=61444,period_us=20000,dur_ms=2000")
        store.ingest_line("B", "EVT,1200500,UNEXPECTED,pgn=61444,sa=85,prio=3,gap_us=0")

        snap = store.snapshot()
        self.assertTrue(snap["connection"]["board_a_ready"])
        self.assertTrue(snap["connection"]["board_b_ready"])
        self.assertAlmostEqual(snap["signals"]["rpm"], 1450.5, places=1)
        self.assertEqual(snap["signals"]["gear"], 4)
        self.assertTrue(snap["attack"]["active"])
        self.assertEqual(snap["attack"]["type"], "wrong_sa")
        self.assertEqual(snap["counters"]["eec1_gap_min_us"], 19850)
        self.assertEqual(snap["counters"]["eec1_gap_max_us"], 20150)

        eec1 = next(s for s in snap["streams"] if s["pgn"] == 61444)
        self.assertEqual(eec1["tx_count"], 50)
        self.assertEqual(eec1["rx_count"], 49)
        self.assertEqual(eec1["interval_delivery_pct"], 98.0)

        etc2 = next(s for s in snap["streams"] if s["pgn"] == 61445)
        self.assertTrue(etc2["non_frozen"])

    def test_host_simulator_end_to_end(self) -> None:
        store = TelemetryStore()
        mgr = SourceManager(store)
        try:
            mgr.start_simulator()
            deadline = time.time() + 4.0
            while time.time() < deadline:
                snap = store.snapshot()
                if snap["counters"]["tx_ms"] >= 1000 and snap["counters"]["rx_ms"] >= 1000:
                    break
                time.sleep(0.1)

            snap = store.snapshot()
            self.assertGreaterEqual(snap["counters"]["tx_ms"], 1000)
            self.assertGreaterEqual(snap["counters"]["rx_ms"], 1000)
            self.assertEqual(snap["overall_delivery_pct"], 100.0)

            mgr.send_command("A", "attack wrong_sa dur_ms=800")
            deadline = time.time() + 3.0
            seen_atk = False
            seen_unexp = False
            while time.time() < deadline:
                snap = store.snapshot()
                kinds = {e["kind"] for e in snap["events"]}
                seen_atk = "ATTACK_START" in kinds
                seen_unexp = "UNEXPECTED" in kinds
                if seen_atk and seen_unexp:
                    break
                time.sleep(0.1)

            self.assertTrue(seen_atk, "Expected ATTACK_START event from C++ simulator")
            self.assertTrue(seen_unexp, "Expected UNEXPECTED event on Bus B during wrong_sa")
        finally:
            mgr.stop()


class TestDashboardAPI(unittest.TestCase):
    def test_endpoints_and_static_assets(self) -> None:
        os.environ["CIRCUIT_DASHBOARD_AUTOSTART"] = "0"
        from dashboard import app as dash_app

        try:
            index_resp = dash_app.index()
            self.assertTrue(os.path.isfile(index_resp.path))
            html = Path(index_resp.path).read_text(encoding="utf-8")
            self.assertIn("CIRCUIT", html)
            self.assertIn("/static/styles.css", html)
            self.assertIn("/static/app.js", html)
            self.assertTrue((dash_app.STATIC_DIR / "styles.css").is_file())
            self.assertTrue((dash_app.STATIC_DIR / "app.js").is_file())

            mode_resp = dash_app.set_mode(dash_app.ModeRequest(mode="simulator"))
            mode_data = json.loads(mode_resp.body.decode("utf-8"))
            self.assertTrue(mode_data["ok"])
            self.assertEqual(mode_data["connection"]["mode"], "simulator")

            time.sleep(1.2)
            state_data = json.loads(dash_app.get_state().body.decode("utf-8"))
            self.assertEqual(state_data["connection"]["mode"], "simulator")
            self.assertEqual(len(state_data["streams"]), 5)

            cmd_resp = dash_app.send_command(dash_app.CommandRequest(target="A", command="attack wrong_sa dur_ms=500"))
            self.assertTrue(json.loads(cmd_resp.body.decode("utf-8"))["ok"])

            time.sleep(0.2)
            ports_data = json.loads(dash_app.get_ports().body.decode("utf-8"))
            self.assertIn("ports", ports_data)

            csv_resp = dash_app.export_events(fmt="csv")
            self.assertIn("seq,wall_ts,board", csv_resp.body.decode("utf-8"))

            json_resp = dash_app.export_events(fmt="json")
            self.assertIsInstance(json.loads(json_resp.body.decode("utf-8")), list)

            with self.assertRaises(HTTPException):
                dash_app.set_mode(dash_app.ModeRequest(mode="serial", port_a="", port_b=""))
        finally:
            dash_app.manager.stop()


if __name__ == "__main__":
    unittest.main()
