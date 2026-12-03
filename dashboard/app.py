"""CIRCUIT Bench Telemetry Dashboard (FastAPI, 100% offline)."""

from __future__ import annotations

from contextlib import asynccontextmanager
import csv
import io
import os
from pathlib import Path
from typing import Literal

from fastapi import FastAPI, HTTPException, Query
from fastapi.responses import FileResponse, JSONResponse, PlainTextResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

from dashboard.telemetry import SourceManager, TelemetryStore


STATIC_DIR = Path(__file__).resolve().parent / "static"

store = TelemetryStore()
manager = SourceManager(store)


@asynccontextmanager
async def lifespan(_: FastAPI):
    if os.environ.get("CIRCUIT_DASHBOARD_AUTOSTART", "1") == "1":
        try:
            manager.start_simulator()
        except Exception as exc:
            store.set_connection_state("stopped", f"Autostart failed: {exc}")
    yield
    manager.stop()


app = FastAPI(title="CIRCUIT Bench Telemetry", version="0.1.0", lifespan=lifespan)
app.mount("/static", StaticFiles(directory=str(STATIC_DIR)), name="static")


class ModeRequest(BaseModel):
    mode: Literal["simulator", "serial", "stop"]
    port_a: str = ""
    port_b: str = ""
    baud: int = Field(default=921600, ge=9600, le=2000000)


class CommandRequest(BaseModel):
    target: Literal["A", "B", "BOTH"] = "A"
    command: str = Field(min_length=1, max_length=120)


@app.get("/")
def index() -> FileResponse:
    return FileResponse(str(STATIC_DIR / "index.html"))


@app.get("/api/state")
def get_state() -> JSONResponse:
    return JSONResponse(store.snapshot())


@app.get("/api/ports")
def get_ports() -> JSONResponse:
    return JSONResponse({
        "has_pyserial": store.snapshot()["connection"]["has_pyserial"],
        "ports": manager.list_ports(),
    })


@app.post("/api/mode")
def set_mode(req: ModeRequest) -> JSONResponse:
    try:
        if req.mode == "simulator":
            manager.start_simulator()
        elif req.mode == "serial":
            manager.start_serial(req.port_a.strip(), req.port_b.strip(), req.baud)
        else:
            manager.stop()
    except Exception as exc:
        raise HTTPException(status_code=400, detail=str(exc)) from exc
    return JSONResponse({"ok": True, "connection": store.snapshot()["connection"]})


@app.post("/api/command")
def send_command(req: CommandRequest) -> JSONResponse:
    try:
        manager.send_command(req.target, req.command)
    except Exception as exc:
        raise HTTPException(status_code=400, detail=str(exc)) from exc
    return JSONResponse({"ok": True})


@app.get("/api/events/export")
def export_events(fmt: Literal["json", "csv"] = Query(default="csv")):
    events = store.snapshot()["events"]
    if fmt == "json":
        return JSONResponse(events)
    buf = io.StringIO()
    writer = csv.writer(buf)
    writer.writerow(["seq", "wall_ts", "board", "t_us", "kind", "severity", "pgn", "sa", "detail", "raw"])
    for ev in events:
        writer.writerow([
            ev["seq"],
            ev["wall_ts"],
            ev["board"],
            ev["t_us"],
            ev["kind"],
            ev["severity"],
            ev["pgn"] if ev["pgn"] is not None else "",
            f"0x{ev['sa']:02X}" if ev["sa"] is not None else "",
            ev["detail"],
            ev["raw"],
        ])
    return PlainTextResponse(
        buf.getvalue(),
        media_type="text/csv",
        headers={"Content-Disposition": "attachment; filename=circuit_events.csv"},
    )


if __name__ == "__main__":
    import uvicorn

    uvicorn.run("dashboard.app:app", host="127.0.0.1", port=8000, reload=False)
