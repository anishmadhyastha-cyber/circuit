#!/usr/bin/env python3
"""Inject single bugs into a COPY of circuit_common/src and confirm the host tests fail."""
import os, shutil, subprocess, sys, tempfile
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
MUT = [
 ("circuit_j1939.h", "s.rpm * 8.0f", "s.rpm * 4.0f", "rpm scale"),
 ("circuit_j1939.h", "(uint8_t)((pgn >> 8) & 0xFF);\n  uint8_t ps = (pf < 240)", "(uint8_t)((pgn >> 8) & 0xFF);\n  uint8_t ps = (pf < 241)", "PDU1/PDU2 boundary"),
 ("circuit_j1939.h", "(uint32_t)(prio & 7) << 26", "(uint32_t)(prio & 7) << 25", "priority shift"),
 ("circuit_j1939.h", "v |= (uint64_t)(n.manufacturer & 0x7FF) << 21;", "v |= (uint64_t)(n.manufacturer & 0x7FF) << 22;", "NAME manufacturer shift"),
 ("circuit_j1939.h", "if (raw >= 0xFB00) return false;\n  s.rpm", "s.rpm", "rpm not-available check"),
 ("circuit_sim.h", "if (now_us > next_[i] + 5ull * d.period_us) next_[i] = now_us + d.period_us;", "", "scheduler burst guard"),
 ("circuit_sim.h", "while (gear_ > 1 && speed_ < kUp[gear_ - 1] * 0.8f) gear_--;", "", "gear downshift"),
 ("circuit_attack.h", "if (now_us >= end_us_) { finish(now_us); return false; }", "", "attack duration end"),
 ("circuit_attack.h", "buildAddressClaim(nameAttacker(), cur_.sa, out);", "buildAddressClaim(nameEngine(), cur_.sa, out);", "conflict uses same NAME"),
 ("circuit_attack.h", "if (!active_ || cur_.type != AT_CONTEXTUAL) return;", "if (cur_.type != AT_CONTEXTUAL) return;", "override after stop"),
 ("circuit_attack.h", "rec_[rec_count_].rel_us = now_us - rec_t0_;", "rec_[rec_count_].rel_us = 0;", "replay timing"),
 ("circuit_cmd.h", "if (!parseUInt(val, 7, u)) return setError(c, \"bad prio (0..7)\");", "if (!parseUInt(val, 70, u)) return setError(c, \"bad prio (0..7)\");", "prio range"),
 ("circuit_cmd.h", "if (*end != 0 || !(v >= lo && v <= hi)) return false;", "if (*end != 0) return false;", "float range/NaN"),
 ("circuit_monitor.h", "if (limit < 100000ull) limit = 100000ull;", "", "timeout floor"),
 ("circuit_monitor.h", "if (f.len != 8) { malformed_++; return false; }", "", "short frame check"),
 ("circuit_monitor.h", "kStreams[i].pgn == id.pgn && kStreams[i].sa == id.sa", "kStreams[i].pgn == id.pgn", "SA not checked"),
 ("circuit_gateway.h", "if (!isGatewayAllowlisted(id.pgn, id.sa)) {", "if (false) {", "gateway allowlist"),
 ("circuit_gateway.h", "if (tokens_[idx] < unit) return false;", "if (false) return false;", "gateway rate limit"),
 ("circuit_gateway.h", "if (!checkAddressClaim(id.sa, f.data)) {", "if (false) {", "gateway addr claim"),
 ("circuit_gateway.h", "return s.rpm >= 0.0f && s.rpm <= 3500.0f;", "return true;", "gateway rpm range"),
 ("circuit_gateway.h", "return finish(res, GW_FLAG, RULE_R06_REPLAY, idx);", "return finish(res, GW_BLOCK, RULE_R06_REPLAY, idx);", "replay must flag not block"),
]
killed = 0
for fname, old, new, label in MUT:
    d = tempfile.mkdtemp()
    shutil.copytree(os.path.join(ROOT, "firmware", "circuit_common", "src"), os.path.join(d, "src"))
    p = os.path.join(d, "src", fname); s = open(p, encoding="utf-8").read()
    if s.count(old) != 1:
        print("MUTANT NOT APPLICABLE (%d matches): %s" % (s.count(old), label)); sys.exit(2)
    open(p, "w", encoding="utf-8").write(s.replace(old, new))
    exe = os.path.join(d, "t.exe" if os.name == "nt" else "t")
    r = subprocess.run(["g++", "-std=c++11", "-O1", "-I", os.path.join(d, "src"), os.path.join(ROOT, "tests", "test_common.cpp"), "-o", exe], capture_output=True, text=True)
    if r.returncode != 0: res = "killed (compile error)"; ok = True
    else:
        t = subprocess.run([exe], capture_output=True, text=True)
        ok = t.returncode != 0; res = "killed" if ok else "SURVIVED"
    killed += ok
    print("%-28s %s" % (label, res))
    shutil.rmtree(d)
print("%d/%d mutants killed" % (killed, len(MUT)))
sys.exit(0 if killed == len(MUT) else 1)
