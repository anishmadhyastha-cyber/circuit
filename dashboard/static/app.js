"use strict";

const ATTACK_META = {
  wrong_sa: {
    desc: "Spoofs EEC1 from unauthorized source address 0x55 every 20 ms.",
    fields: ["dur", "sa", "prio", "pgn", "period", "rpm"],
    defaults: { dur: 4000, sa: "0x55", prio: 3, pgn: 61444, period: 20, rpm: 3000 },
  },
  correct_sa: {
    desc: "Injects EEC1 from legitimate SA 0x00 at 4500 rpm interleaved with real traffic.",
    fields: ["dur", "sa", "prio", "pgn", "period", "rpm"],
    defaults: { dur: 4000, sa: "0x00", prio: 3, pgn: 61444, period: 20, rpm: 4500 },
  },
  flood: {
    desc: "Bursts proprietary PGN 65280 frames at max rate (period 0 = fastest).",
    fields: ["dur", "sa", "prio", "pgn", "period"],
    defaults: { dur: 3000, sa: "0x55", prio: 6, pgn: 65280, period: 0 },
  },
  claim_conflict: {
    desc: "Sends engine Address Claim (60928) followed by conflicting NAME claiming SA 0x00.",
    fields: ["dur", "sa", "prio", "period"],
    defaults: { dur: 2000, sa: "0x00", prio: 6, period: 200 },
  },
  contextual: {
    desc: "Tampers legitimate stream values while keeping authentic SA and nominal timing.",
    fields: ["variant", "dur", "rpm", "speed", "delta", "gear"],
    defaults: { variant: "rpm_speed", dur: 5000, rpm: 3200, speed: 0, delta: 100, gear: 1 },
  },
  replay_rec: {
    desc: "Records ESP32 #1's own transmitted legitimate frames into replay buffer.",
    fields: ["dur"],
    defaults: { dur: 3000 },
  },
  replay_play: {
    desc: "Replays recorded legitimate frames with their original relative timing.",
    fields: ["dur"],
    defaults: { dur: 3000 },
  },
};

const state = {
  selectedAttack: "wrong_sa",
  selectedStreamPgn: 61444,
  eventFilter: "ALL",
  consoleBoard: "A",
  autoScroll: true,
  lastSnapshot: null,
  hoverIdx: -1,
};

const el = (id) => document.getElementById(id);

function showError(msg) {
  const banner = el("banner-err");
  if (!msg) {
    banner.classList.add("hidden");
    banner.textContent = "";
  } else {
    banner.textContent = msg;
    banner.classList.remove("hidden");
  }
}

async function postJson(url, body) {
  const res = await fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    throw new Error(data.detail || `HTTP ${res.status}`);
  }
  return data;
}

/* ---------------- Attack Deck ---------------- */

function updateContextualSubfields() {
  if (state.selectedAttack !== "contextual") return;
  const v = el("inp-variant").value;
  el("fld-rpm").classList.toggle("hidden", v !== "rpm_speed");
  el("fld-speed").classList.toggle("hidden", v !== "rpm_speed");
  el("fld-delta").classList.toggle("hidden", v !== "speed_jump");
  el("fld-gear").classList.toggle("hidden", v === "speed_jump");
}

function selectAttackType(type) {
  state.selectedAttack = type;
  const meta = ATTACK_META[type];
  document.querySelectorAll("#attack-type-tabs .type-btn").forEach((b) => {
    b.classList.toggle("active", b.dataset.type === type);
  });
  el("attack-desc").textContent = meta.desc;

  const allFields = ["variant", "dur", "sa", "prio", "pgn", "period", "rpm", "speed", "delta", "gear"];
  allFields.forEach((f) => {
    el(`fld-${f}`).classList.toggle("hidden", !meta.fields.includes(f));
  });

  Object.entries(meta.defaults).forEach(([k, val]) => {
    const input = el(`inp-${k}`);
    if (input) input.value = String(val);
  });

  updateContextualSubfields();
  updateCommandPreview();
}

function buildAttackCommand() {
  const type = state.selectedAttack;
  const meta = ATTACK_META[type];
  const scripted = el("chk-scripted-run").checked;
  const dur = Number(el("inp-dur").value) || 3000;

  const kvs = [];
  if (!scripted) kvs.push(`dur_ms=${dur}`);

  if (type === "contextual") {
    const v = el("inp-variant").value;
    kvs.push(`variant=${v}`);
    if (v === "rpm_speed") {
      kvs.push(`rpm=${el("inp-rpm").value}`);
      kvs.push(`speed=${el("inp-speed").value}`);
      kvs.push(`gear=${el("inp-gear").value}`);
    } else if (v === "speed_jump") {
      kvs.push(`delta=${el("inp-delta").value}`);
    } else if (v === "gear_mismatch") {
      kvs.push(`gear=${el("inp-gear").value}`);
    }
  } else {
    if (meta.fields.includes("sa")) kvs.push(`sa=${el("inp-sa").value.trim()}`);
    if (meta.fields.includes("prio")) kvs.push(`prio=${el("inp-prio").value}`);
    if (meta.fields.includes("pgn")) kvs.push(`pgn=${el("inp-pgn").value}`);
    if (meta.fields.includes("period")) kvs.push(`period_ms=${el("inp-period").value}`);
    if (meta.fields.includes("rpm")) kvs.push(`rpm=${el("inp-rpm").value}`);
  }

  if (scripted) {
    const reps = Number(el("inp-reps").value) || 1;
    const offMs = Number(el("inp-off-ms").value) || 0;
    return `run ${type} ${reps} ${dur} ${offMs} ${kvs.join(" ")}`.trim();
  }
  return `attack ${type} ${kvs.join(" ")}`.trim();
}

function updateCommandPreview() {
  el("cmd-preview").textContent = buildAttackCommand();
}

/* ---------------- Rendering ---------------- */

function renderStreamSelector(streams) {
  const strip = el("stream-selector-strip");
  strip.innerHTML = "";
  let activeStream = streams[0] || null;

  streams.forEach((s) => {
    const isActive = s.pgn === state.selectedStreamPgn;
    if (isActive) activeStream = s;
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = `stream-tab ${isActive ? "active" : ""}`;
    btn.innerHTML = `
      <span class="stream-tab-name">${s.name} · ${s.pgn}</span>
      <span class="stream-tab-sub">SA ${s.sa_hex} · ${s.period_ms} ms${s.non_frozen ? " · EXT" : ""}</span>
    `;
    btn.addEventListener("click", () => {
      state.selectedStreamPgn = s.pgn;
      if (state.lastSnapshot) renderStreamSelector(state.lastSnapshot.streams);
    });
    strip.appendChild(btn);
  });

  if (activeStream) {
    const pct = activeStream.interval_delivery_pct !== null
      ? `${activeStream.interval_delivery_pct.toFixed(1)}%`
      : "—";
    const note = activeStream.non_frozen ? " | FLAG: Not in original frozen PGN list" : "";
    el("stream-detail-bar").innerHTML = `
      <span><strong>${activeStream.name}</strong> (${activeStream.pgn_hex}) — ${activeStream.signal}${note}</span>
      <span>TX ${activeStream.tx_count} · RX ${activeStream.rx_count} · Delivery ${pct} · Timeouts ${activeStream.timeouts}</span>
    `;
  }
}

function renderSnapshot(snap) {
  state.lastSnapshot = snap;
  const conn = snap.connection;

  el("btn-mode-sim").classList.toggle("active", conn.mode === "simulator");
  el("btn-mode-serial").classList.toggle("active", conn.mode === "serial");
  el("serial-controls").classList.toggle(
    "hidden",
    conn.mode !== "serial" && !el("btn-mode-serial").classList.contains("pending-open")
  );

  el("pill-a").className = `node-pill ${conn.board_a_ready ? "ok" : ""}`;
  el("pill-b").className = `node-pill ${conn.board_b_ready ? "ok" : ""}`;

  const atk = snap.attack;
  el("pill-atk").className = `node-pill ${atk.active ? "alert" : ""}`;
  el("pill-atk-label").textContent = atk.active ? `ATK: ${atk.type}` : "IDLE";
  el("atk-status-meta").textContent = atk.active
    ? `GPIO 25 TRIGGER: HIGH (${atk.type})`
    : "GPIO 25 TRIGGER: LOW";

  // Signals
  const sig = snap.signals;
  el("val-timestamp").textContent = `VAL @ ${sig.ms} ms`;
  el("val-rpm").textContent = Number(sig.rpm).toFixed(1);
  el("val-speed").textContent = Number(sig.speed_kmh).toFixed(1);
  el("val-gear").textContent = sig.gear === 0 ? "N" : `G${sig.gear}`;
  el("val-gear-raw").textContent = `GEAR ${sig.gear}`;
  el("val-pedal").textContent = Number(sig.pedal_pct).toFixed(1);
  el("val-coolant").textContent = Number(sig.coolant_c).toFixed(0);
  el("overall-delivery").textContent =
    snap.overall_delivery_pct !== null ? `${snap.overall_delivery_pct.toFixed(1)}%` : "—";

  renderStreamSelector(snap.streams);

  // Diagnostic 4-up totals
  const totalTx = snap.streams.reduce((acc, s) => acc + s.tx_count, 0);
  const totalRx = snap.streams.reduce((acc, s) => acc + s.rx_count, 0);
  const totalTo = snap.streams.reduce((acc, s) => acc + s.timeouts, 0);
  const c = snap.counters;

  el("diag-tx-total").textContent = `${totalTx} FRAMES`;
  el("diag-rx-total").textContent = `${totalRx} FRAMES`;
  el("diag-anom-total").textContent = `${c.unexpected} UNEXPECTED`;
  el("diag-timeouts-total").textContent = String(totalTo);

  el("cnt-atk").textContent = c.atk_sent;
  el("cnt-fail").textContent = c.tx_fail;
  el("cnt-unexpected").textContent = c.unexpected;
  el("cnt-malformed").textContent = c.malformed;
  el("cnt-std").textContent = c.std_frames;
  el("cnt-gap").textContent = `${c.eec1_gap_min_us} / ${c.eec1_gap_max_us} µs`;

  // Streams Table
  const tbody = el("streams-tbody");
  tbody.innerHTML = "";
  snap.streams.forEach((s) => {
    const pct = s.interval_delivery_pct;
    const pctText = pct !== null ? `${pct.toFixed(1)}%` : "—";
    const pctBar = pct !== null ? pct : 0;
    const barColor = pct === null ? "#4b5563" : pct >= 95 ? "#e5e7eb" : pct >= 75 ? "var(--warn)" : "var(--danger)";
    const nonFrozen = s.non_frozen ? `<span class="tag-warn" title="${s.note}">NON-FROZEN</span>` : "";
    const tr = document.createElement("tr");
    tr.innerHTML = `
      <td class="mono">${s.pgn} <span style="color:var(--text-dim)">${s.pgn_hex}</span></td>
      <td><strong>${s.name}</strong> ${nonFrozen}</td>
      <td class="mono">${s.sa_hex}</td>
      <td class="mono">${s.period_ms} ms</td>
      <td class="num">${s.tx_count}</td>
      <td class="num">${s.rx_count}</td>
      <td class="num">
        <span class="deliv-cell">
          <span>${pctText}</span>
          <span class="deliv-bar"><span style="width:${pctBar}%;background:${barColor}"></span></span>
        </span>
      </td>
      <td class="num" style="color:${s.timeouts > 0 ? "var(--warn)" : "var(--text-muted)"}">${s.timeouts}</td>
    `;
    tbody.appendChild(tr);
  });

  renderEvents(snap.events);
  renderConsole(snap);
  drawTrace(snap.history);
}

function renderEvents(events) {
  const f = state.eventFilter;
  const filtered = events.filter((ev) => {
    if (f === "ALL") return true;
    if (f === "ATTACK") return ev.kind.startsWith("ATTACK");
    if (f === "TIMEOUT") return ev.kind === "TIMEOUT" || ev.kind === "RECOVER";
    return ev.kind === f;
  });

  const tbody = el("events-tbody");
  tbody.innerHTML = "";
  if (filtered.length === 0) {
    const tr = document.createElement("tr");
    tr.innerHTML = `<td colspan="4" style="color:var(--text-dim);text-align:center;padding:18px">No matching events yet</td>`;
    tbody.appendChild(tr);
    return;
  }

  filtered.slice(0, 80).forEach((ev) => {
    const cls = ev.severity === "danger" ? "badge-danger" : ev.severity === "warn" ? "badge-warn" : "badge-info";
    const tr = document.createElement("tr");
    tr.innerHTML = `
      <td class="mono">ESP32#${ev.board === "A" ? "1" : "2"}</td>
      <td class="mono">${ev.t_us}</td>
      <td><span class="badge ${cls}">${ev.kind}</span></td>
      <td>${ev.detail}</td>
    `;
    tbody.appendChild(tr);
  });
}

function renderConsole(snap) {
  const lines = state.consoleBoard === "A" ? snap.raw_a : snap.raw_b;
  const pre = el("console-output");
  const text = lines.map((x) => x.line).join("\n");
  if (pre.textContent !== text) {
    pre.textContent = text;
    if (state.autoScroll) {
      pre.scrollTop = pre.scrollHeight;
    }
  }
}

/* ---------------- Trace Canvas ---------------- */

function drawTrace(history) {
  const canvas = el("trace-canvas");
  const rect = canvas.parentElement.getBoundingClientRect();
  const dpr = window.devicePixelRatio || 1;
  const w = Math.max(300, Math.floor(rect.width));
  const h = Math.max(240, Math.floor(rect.height));

  if (canvas.width !== w * dpr || canvas.height !== h * dpr) {
    canvas.width = w * dpr;
    canvas.height = h * dpr;
  }

  const ctx = canvas.getContext("2d");
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);

  const padL = 44;
  const padR = 40;
  const padT = 16;
  const padB = 22;
  const pw = w - padL - padR;
  const ph = h - padT - padB;

  ctx.strokeStyle = "rgba(255, 255, 255, 0.08)";
  ctx.lineWidth = 1;
  ctx.font = "10px Consolas, monospace";
  for (let i = 0; i <= 5; i++) {
    const y = Math.round(padT + (ph * i) / 5) + 0.5;
    ctx.beginPath();
    ctx.moveTo(padL, y);
    ctx.lineTo(w - padR, y);
    ctx.stroke();

    const rpmVal = Math.round(3500 * (1 - i / 5));
    const spdVal = Math.round(120 * (1 - i / 5));
    ctx.fillStyle = "#666f7d";
    ctx.textAlign = "right";
    ctx.fillText(String(rpmVal), padL - 6, y + 3);
    ctx.textAlign = "left";
    ctx.fillText(String(spdVal), w - padR + 6, y + 3);
  }

  if (!history || history.length < 2) {
    ctx.fillStyle = "#666f7d";
    ctx.textAlign = "center";
    ctx.fillText("Waiting for VAL samples...", padL + pw / 2, padT + ph / 2);
    return;
  }

  const plotSeries = (getter, maxVal, color) => {
    ctx.strokeStyle = color;
    ctx.lineWidth = 1.6;
    ctx.beginPath();
    history.forEach((pt, idx) => {
      const x = padL + (idx / Math.max(1, history.length - 1)) * pw;
      const norm = Math.max(0, Math.min(1, getter(pt) / maxVal));
      const y = padT + ph * (1 - norm);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.stroke();
  };

  if (el("chk-rpm").checked) plotSeries((p) => p.rpm, 3500, "#e2e8f0");
  if (el("chk-speed").checked) plotSeries((p) => p.speed, 120, "#7aa2f7");
  if (el("chk-pedal").checked) plotSeries((p) => p.pedal, 100, "#68b89b");

  if (state.hoverIdx >= 0 && state.hoverIdx < history.length) {
    const pt = history[state.hoverIdx];
    const x = padL + (state.hoverIdx / Math.max(1, history.length - 1)) * pw;
    ctx.strokeStyle = "rgba(255, 255, 255, 0.35)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(x, padT);
    ctx.lineTo(x, padT + ph);
    ctx.stroke();

    const tip = el("trace-tooltip");
    tip.textContent = `${pt.ms} ms | ${pt.rpm.toFixed(0)} rpm | ${pt.speed.toFixed(1)} km/h | G${pt.gear} | ${pt.pedal.toFixed(0)}%`;
    tip.classList.remove("hidden");
    const tipX = Math.min(w - tip.offsetWidth - 8, Math.max(padL, x + 8));
    tip.style.left = `${tipX}px`;
    tip.style.top = `${padT + 6}px`;
  } else {
    el("trace-tooltip").classList.add("hidden");
  }
}

/* ---------------- Polling & Wiring ---------------- */

async function refreshPorts() {
  try {
    const res = await fetch("/api/ports");
    const data = await res.json();
    const selA = el("sel-port-a");
    const selB = el("sel-port-b");
    const prevA = selA.value;
    const prevB = selB.value;
    selA.innerHTML = "";
    selB.innerHTML = "";

    if (!data.has_pyserial) {
      selA.innerHTML = `<option value="">pyserial missing</option>`;
      selB.innerHTML = `<option value="">pyserial missing</option>`;
      return;
    }

    const emptyOpt = `<option value="">— port —</option>`;
    selA.insertAdjacentHTML("beforeend", emptyOpt);
    selB.insertAdjacentHTML("beforeend", emptyOpt);
    data.ports.forEach((p) => {
      const opt = `<option value="${p.device}">${p.device}</option>`;
      selA.insertAdjacentHTML("beforeend", opt);
      selB.insertAdjacentHTML("beforeend", opt);
    });
    if (prevA) selA.value = prevA;
    if (prevB) selB.value = prevB;
  } catch (err) {
    showError(err.message);
  }
}

async function pollState() {
  try {
    const res = await fetch("/api/state");
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const snap = await res.json();
    renderSnapshot(snap);
  } catch (err) {
    showError(`Telemetry poll failed: ${err.message}`);
  }
}

function initEvents() {
  el("btn-mode-sim").addEventListener("click", async () => {
    showError("");
    el("btn-mode-serial").classList.remove("pending-open");
    el("serial-controls").classList.add("hidden");
    try {
      await postJson("/api/mode", { mode: "simulator" });
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  el("btn-mode-serial").addEventListener("click", async () => {
    el("btn-mode-serial").classList.add("pending-open");
    el("serial-controls").classList.remove("hidden");
    await refreshPorts();
  });

  el("btn-refresh-ports").addEventListener("click", refreshPorts);

  el("btn-connect-serial").addEventListener("click", async () => {
    showError("");
    try {
      await postJson("/api/mode", {
        mode: "serial",
        port_a: el("sel-port-a").value,
        port_b: el("sel-port-b").value,
        baud: 921600,
      });
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  el("btn-reset-all").addEventListener("click", async () => {
    showError("");
    try {
      await postJson("/api/command", { target: "BOTH", command: "reset" });
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  document.querySelectorAll("#attack-type-tabs .type-btn").forEach((btn) => {
    btn.addEventListener("click", () => selectAttackType(btn.dataset.type));
  });

  el("inp-variant").addEventListener("change", () => {
    updateContextualSubfields();
    updateCommandPreview();
  });

  el("chk-scripted-run").addEventListener("change", () => {
    el("run-fields").classList.toggle("hidden", !el("chk-scripted-run").checked);
    updateCommandPreview();
  });

  document.querySelectorAll("#attack-params-grid input, #run-fields input").forEach((inp) => {
    inp.addEventListener("input", updateCommandPreview);
  });

  el("btn-launch-atk").addEventListener("click", async () => {
    showError("");
    try {
      await postJson("/api/command", { target: "A", command: buildAttackCommand() });
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  el("btn-stop-atk").addEventListener("click", async () => {
    showError("");
    try {
      await postJson("/api/command", { target: "A", command: "stop" });
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  document.querySelectorAll("#evt-filters .seg-d").forEach((btn) => {
    btn.addEventListener("click", () => {
      state.eventFilter = btn.dataset.filter;
      document.querySelectorAll("#evt-filters .seg-d").forEach((b) => b.classList.toggle("active", b === btn));
      if (state.lastSnapshot) renderEvents(state.lastSnapshot.events);
    });
  });

  document.querySelectorAll("#console-tabs .seg-d").forEach((btn) => {
    btn.addEventListener("click", () => {
      state.consoleBoard = btn.dataset.board;
      el("console-prompt").textContent = `${state.consoleBoard} >`;
      document.querySelectorAll("#console-tabs .seg-d").forEach((b) => b.classList.toggle("active", b === btn));
      if (state.lastSnapshot) renderConsole(state.lastSnapshot);
    });
  });

  el("btn-autoscroll").addEventListener("click", () => {
    state.autoScroll = !state.autoScroll;
    el("btn-autoscroll").classList.toggle("active-toggle", state.autoScroll);
  });

  el("chk-verbose-b").addEventListener("change", async () => {
    const cmd = el("chk-verbose-b").checked ? "v 1" : "v 0";
    try {
      await postJson("/api/command", { target: "B", command: cmd });
    } catch (err) {
      showError(err.message);
    }
  });

  el("console-form").addEventListener("submit", async (e) => {
    e.preventDefault();
    const inp = el("console-input");
    const cmd = inp.value.trim();
    if (!cmd) return;
    showError("");
    try {
      await postJson("/api/command", { target: state.consoleBoard, command: cmd });
      inp.value = "";
      await pollState();
    } catch (err) {
      showError(err.message);
    }
  });

  const canvas = el("trace-canvas");
  canvas.addEventListener("mousemove", (e) => {
    const hist = state.lastSnapshot ? state.lastSnapshot.history : [];
    if (hist.length < 2) return;
    const rect = canvas.getBoundingClientRect();
    const padL = 44;
    const padR = 40;
    const pw = rect.width - padL - padR;
    const rel = (e.clientX - rect.left - padL) / Math.max(1, pw);
    if (rel < 0 || rel > 1) {
      state.hoverIdx = -1;
    } else {
      state.hoverIdx = Math.round(rel * (hist.length - 1));
    }
    drawTrace(hist);
  });

  canvas.addEventListener("mouseleave", () => {
    state.hoverIdx = -1;
    if (state.lastSnapshot) drawTrace(state.lastSnapshot.history);
  });

  ["chk-rpm", "chk-speed", "chk-pedal"].forEach((id) => {
    el(id).addEventListener("change", () => {
      if (state.lastSnapshot) drawTrace(state.lastSnapshot.history);
    });
  });
}

selectAttackType("wrong_sa");
initEvents();
pollState();
setInterval(pollState, 400);
