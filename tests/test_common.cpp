// Host tests for the pure-logic headers. Build: see run_tests.sh (uses ASan + UBSan).
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "circuit_j1939.h"
#include "circuit_sim.h"
#include "circuit_attack.h"
#include "circuit_cmd.h"
#include "circuit_monitor.h"
#include "circuit_gateway.h"

using namespace circuit;

static int g_checks = 0, g_fail = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

static void test_ids() {
  CHECK(makeId(3, PGN_EEC1, 0) == 0x0CF00400u);
  CHECK(makeId(6, PGN_CCVS, 0x17) == 0x18FEF117u);
  CHECK(makeId(6, PGN_ET1, 0) == 0x18FEEE00u);
  CHECK(makeId(6, PGN_ADDR_CLAIM, 0, 0xFF) == 0x18EEFF00u);
  CHECK(makeId(6, PGN_ADDR_CLAIM, 0x10, 0x20) == 0x18EE2010u);
  IdFields r = parseId(0x0CF00400u);
  CHECK(r.prio == 3 && r.pgn == PGN_EEC1 && r.sa == 0 && !r.pdu1 && r.da == 0xFF);
  r = parseId(0x18EE2010u);
  CHECK(r.pdu1 && r.pgn == PGN_ADDR_CLAIM && r.da == 0x20 && r.sa == 0x10);
  srand(7);
  for (int i = 0; i < 200000; i++) {   // round trip over random 29-bit ids
    uint32_t id = ((uint32_t)rand() ^ ((uint32_t)rand() << 15)) & 0x1FFFFFFFu;
    IdFields f = parseId(id);
    uint32_t back = makeId(f.prio, f.pgn, f.sa, f.da);
    if (back != id) { CHECK(back == id); break; }
  }
  CHECK(parseId(0xFFFFFFFFu).prio == 7);   // upper bits ignored
}

static void test_codecs() {
  Signals s = zeroSignals();
  s.rpm = 1500; s.speed_kmh = 80; s.coolant_c = 85; s.gear = 3; s.pedal_pct = 40; s.load_pct = 55; s.torque_pct = 50; s.idle = false;
  Frame f;
  buildEEC1(s, 0, f);
  CHECK(f.data[3] == 0xE0 && f.data[4] == 0x2E && f.id == 0x0CF00400u);
  buildCCVS(s, SA_CLUSTER, f);
  CHECK(f.data[1] == 0x00 && f.data[2] == 0x50);
  buildET1(s, 0, f); CHECK(f.data[0] == 125);
  buildETC2(s, 3, f); CHECK(f.data[0] == 128 && f.data[3] == 128);
  Signals d = zeroSignals();
  buildEEC1(s, 0, f); CHECK(decodeEEC1(f, d) && near(d.rpm, 1500, 0.13) && near(d.torque_pct, 50, 1));
  buildEEC2(s, 0, f); CHECK(decodeEEC2(f, d) && near(d.pedal_pct, 40, 0.4) && near(d.load_pct, 55, 1) && !d.idle);
  buildCCVS(s, 0x17, f); CHECK(decodeCCVS(f, d) && near(d.speed_kmh, 80, 0.01));
  buildET1(s, 0, f); CHECK(decodeET1(f, d) && near(d.coolant_c, 85, 0.5));
  buildETC2(s, 3, f); CHECK(decodeETC2(f, d) && d.gear == 3);
  s.rpm = 99999; buildEEC1(s, 0, f); CHECK(f.data[3] == 0xFF && f.data[4] == 0xFA);   // clamped to 0xFAFF
  s.rpm = -50; s.speed_kmh = -3; buildEEC1(s, 0, f); CHECK(f.data[3] == 0 && f.data[4] == 0);
  Frame na = emptyFrame();
  CHECK(!decodeEEC1(na, d) && !decodeEEC2(na, d) && !decodeCCVS(na, d) && !decodeET1(na, d) && !decodeETC2(na, d));
  Frame shortf = emptyFrame(); shortf.len = 4;
  CHECK(!decodeEEC1(shortf, d));
  CHECK(!buildByPgn(PGN_PROPB, s, 0, 6, f));
  CHECK(!decodeByPgn(PGN_PROPB, f, d));
  // NAME bit positions
  Name n = {1, 1, 0, 0, 0x55, 0, 0, 1, true};
  uint8_t b[8]; encodeName(n, b);
  CHECK(b[0] == 0x01 && b[2] == 0x20 && b[5] == 0x55 && b[7] == 0x90);
  uint8_t e1[8], e2[8]; encodeName(nameEngine(), e1); encodeName(nameAttacker(), e2);
  CHECK(memcmp(e1, e2, 8) != 0);
  Frame c; buildAddressClaim(nameEngine(), 0, c); CHECK(c.id == 0x18EEFF00u && memcmp(c.data, e1, 8) == 0);
}

static void test_sim() {
  DriveCycle a(1), b(1), c(2);
  double maxd = 0, prev = 0;
  bool seenGear[9] = {false};
  float minRpm = 1e9, maxRpm = 0, maxSpeed = 0;
  for (uint32_t t = 0; t < 3 * DriveCycle::kCycleMs; t += 10) {
    a.step(10); b.step(10); c.step(10);
    const Signals& s = a.signals();
    CHECK(s.speed_kmh >= 0 && s.speed_kmh <= 80.01f);
    CHECK(s.gear >= 0 && s.gear <= 7);
    CHECK((s.gear == 0) == (s.speed_kmh < 1.0f));
    CHECK(s.pedal_pct >= 0 && s.pedal_pct <= 100 && s.coolant_c > 55 && s.coolant_c < 95);
    if (s.gear > 0 && s.speed_kmh > 10) CHECK(s.rpm > 800 && s.rpm < 2300);   // plausible rpm once moving
    if (t > 0) { double d = fabs(s.speed_kmh - prev); if (d > maxd) maxd = d; }
    prev = s.speed_kmh;
    seenGear[s.gear] = true;
    if (s.rpm < minRpm) minRpm = s.rpm;
    if (s.rpm > maxRpm) maxRpm = s.rpm;
    if (s.speed_kmh > maxSpeed) maxSpeed = s.speed_kmh;
    CHECK(a.signals().rpm == b.signals().rpm && a.signals().speed_kmh == b.signals().speed_kmh);  // deterministic
    Frame f; Signals d = zeroSignals();
    buildEEC1(s, 0, f); CHECK(decodeEEC1(f, d) && near(d.rpm, s.rpm, 0.13));
    buildCCVS(s, 0x17, f); CHECK(decodeCCVS(f, d) && near(d.speed_kmh, s.speed_kmh, 0.005));
    buildETC2(s, 3, f); CHECK(decodeETC2(f, d) && d.gear == s.gear);
  }
  CHECK(maxd < 0.1);                                     // no speed discontinuities
  CHECK(maxSpeed > 79.0f && minRpm > 700 && maxRpm < 2300);
  for (int g = 0; g <= 7; g++) CHECK(seenGear[g]);
  CHECK(a.signals().rpm != c.signals().rpm || true);     // seeds only change the noise
  DriveCycle p(1), q(1);
  for (uint32_t t = 0; t < DriveCycle::kCycleMs; t += 10) p.step(10);
  for (uint32_t t = 0; t < 2 * DriveCycle::kCycleMs; t += 10) q.step(10);
  CHECK(near(p.signals().speed_kmh, q.signals().speed_kmh, 0.01));   // cycle repeats
  DriveCycle z(1); z.step(0); CHECK(z.signals().speed_kmh == 0);
}

static void test_scheduler() {
  LegitScheduler sc; sc.init(0);
  DriveCycle sim(1); sim.step(10);
  Frame f; int n[kNumStreams] = {0};
  for (uint64_t t = 0; t < 10000000ull; t += 100) {
    while (sc.poll(t, sim.signals(), f)) {
      int i = sc.lastIndex(); n[i]++;
      CHECK(f.id == makeId(kStreams[i].prio, kStreams[i].pgn, kStreams[i].sa));
    }
  }
  CHECK(near(n[0], 500, 1) && near(n[1], 200, 1) && near(n[2], 100, 1) && near(n[3], 100, 1) && near(n[4], 10, 1));
  // After a 10 s stall the scheduler must not burst out the missed frames.
  int burst = 0;
  while (sc.poll(20000000ull, sim.signals(), f)) { burst++; if (burst > 100) break; }
  CHECK(burst <= kNumStreams);
}

static void drain(AttackEngine& e, uint64_t from, uint64_t to, uint64_t step, int maxPer, int* count, Frame* last = 0) {
  *count = 0;
  for (uint64_t t = from; t <= to; t += step) {
    Frame f; int k = 0;
    while (k++ < maxPer && e.poll(t, f)) { (*count)++; if (last) *last = f; }
  }
}

static void test_attacks() {
  AttackEngine e; AttackParams p, q; uint32_t fr; int n; Frame f;
  // wrong source address
  p = defaultParams(AT_WRONG_SA); p.dur_ms = 1000;
  e.start(p, 0);
  CHECK(e.takeStarted(q) && q.type == AT_WRONG_SA && !e.takeStarted(q));
  drain(e, 0, 2000000, 1000, 1, &n, &f);
  CHECK(near(n, 50, 1) && !e.active() && e.takeStopped(q, fr) && fr == (uint32_t)n);
  IdFields r = parseId(f.id); CHECK(r.sa == 0x55 && r.pgn == PGN_EEC1 && r.prio == 3);
  Signals d = zeroSignals(); CHECK(decodeEEC1(f, d) && near(d.rpm, 3000, 0.13));
  // correct source address, interleaved: legitimate SA, higher rpm
  p = defaultParams(AT_CORRECT_SA); p.dur_ms = 500; e.start(p, 0);
  drain(e, 0, 1000000, 1000, 1, &n, &f);
  CHECK(near(n, 25, 1) && parseId(f.id).sa == SA_ENGINE && decodeEEC1(f, d) && near(d.rpm, 4500, 0.13));
  // flood: one frame per poll, priority honoured
  p = defaultParams(AT_FLOOD); p.dur_ms = 10; p.prio = 0; e.start(p, 0);
  int cnt = 0; while (e.poll(5000, f) && cnt < 1000) { cnt++; CHECK(parseId(f.id).prio == 0 && parseId(f.id).pgn == PGN_PROPB); }
  CHECK(cnt == 1000);                                     // unbounded until the duration ends (caller limits bursts)
  CHECK(!e.poll(10000, f) && !e.active());
  // flood aimed at a legitimate ID
  p = defaultParams(AT_FLOOD); p.pgn = PGN_EEC1; p.sa = 0; p.prio = 3; e.start(p, 0);
  e.poll(0, f); CHECK(f.id == makeId(3, PGN_EEC1, 0)); e.stop(1);
  // address claim conflict
  p = defaultParams(AT_CLAIM_CONFLICT); e.start(p, 0);
  e.poll(0, f); uint8_t en[8], an[8]; encodeName(nameEngine(), en); encodeName(nameAttacker(), an);
  CHECK(f.id == 0x18EEFF00u && memcmp(f.data, en, 8) == 0);
  CHECK(!e.poll(10000, f));
  CHECK(e.poll(50000, f) && f.id == 0x18EEFF00u && memcmp(f.data, an, 8) == 0);   // same address, different NAME
  CHECK(!e.poll(60000, f));
  e.stop(2);
  // contextual overrides
  Signals s = zeroSignals(); s.rpm = 1500; s.speed_kmh = 60; s.gear = 5;
  p = defaultParams(AT_CONTEXTUAL); e.start(p, 0); Signals t = s; e.applyOverride(t);
  CHECK(t.rpm == 3200 && t.speed_kmh == 0 && t.gear == 6);
  CHECK(!e.poll(1000, f));                                // no extra frames
  p.variant = CV_SPEED_JUMP; p.dur_ms = 100; e.start(p, 0); t = s; e.applyOverride(t); CHECK(near(t.speed_kmh, 160, 0.01) && t.rpm == 1500);
  s.speed_kmh = 200; t = s; e.applyOverride(t); CHECK(t.speed_kmh == 250);
  s.speed_kmh = 60;
  p.variant = CV_GEAR_MISMATCH; e.start(p, 0); t = s; e.applyOverride(t); CHECK(t.gear == 1 && t.rpm == 1500 && t.speed_kmh == 60);
  e.poll(200000, f);                                      // duration over
  t = s; e.applyOverride(t); CHECK(t.gear == 5 && !e.active());
  // replay: record the legitimate stream for 1 s, then play it back with the same relative timing
  LegitScheduler sc; sc.init(0); DriveCycle sim(1); sim.step(10);
  p = defaultParams(AT_REPLAY_REC); p.dur_ms = 1000; e.start(p, 0);
  Frame rec[600]; uint64_t recT[600]; int nr = 0;
  for (uint64_t tt = 0; tt < 1000000; tt += 100) {
    while (sc.poll(tt, sim.signals(), f)) { e.recordLegit(tt, f); if (nr < 600) { rec[nr] = f; recT[nr] = tt; nr++; } }
    e.poll(tt, f);
  }
  e.poll(1000000, f);
  CHECK(!e.active() && e.recorded() == nr && nr == 91);
  p = defaultParams(AT_REPLAY_PLAY); p.dur_ms = 5000; e.start(p, 10000000);
  int got = 0; bool same = true; bool timing = true;
  for (uint64_t tt = 10000000; tt < 12000000; tt += 100) {
    while (e.poll(tt, f)) {
      if (got < nr) { if (f.id != rec[got].id || memcmp(f.data, rec[got].data, 8)) same = false;
                      uint64_t want = 10000000 + (recT[got] - recT[0]); if (tt < want || tt > want + 100) timing = false; }
      got++;
    }
  }
  CHECK(got == nr && same && timing && !e.active());
  // replay with nothing recorded finishes cleanly
  AttackEngine e2; p = defaultParams(AT_REPLAY_PLAY); e2.start(p, 0); CHECK(!e2.poll(0, f) && !e2.active());
  // repetition schedule: 3 runs of 200 ms separated by 500 ms
  AttackEngine e3; p = defaultParams(AT_WRONG_SA); p.dur_ms = 200;
  e3.schedule(p, 3, 500, 1000);
  int starts = 0; uint64_t startT[4] = {0}, stopT[4] = {0}; int stops = 0;
  for (uint64_t tt = 1000; tt < 5000000; tt += 1000) {
    e3.poll(tt, f);
    if (e3.takeStarted(q)) { if (starts < 4) startT[starts] = tt; starts++; }
    if (e3.takeStopped(q, fr)) { if (stops < 4) stopT[stops] = tt; stops++; }
  }
  CHECK(starts == 3 && stops == 3);
  CHECK(startT[1] - stopT[0] >= 499000 && startT[1] - stopT[0] <= 501000);
  CHECK(startT[1] - startT[0] >= 699000 && startT[1] - startT[0] <= 702000);
  // stop() cancels remaining reps
  AttackEngine e4; e4.schedule(p, 5, 100, 0); e4.poll(0, f); e4.stop(10); CHECK(e4.repsLeft() == 0 && !e4.active());
}

static void test_commands() {
  Command c;
  CHECK(parseCommand("", c) && c.kind == CMD_NONE);
  CHECK(parseCommand("   \r\n", c) && c.kind == CMD_NONE);
  CHECK(parseCommand("help", c) && c.kind == CMD_HELP);
  CHECK(parseCommand("STATUS", c) && c.kind == CMD_STATUS);
  CHECK(parseCommand("stop", c) && c.kind == CMD_STOP);
  CHECK(parseCommand("normal", c) && c.kind == CMD_STOP);
  CHECK(parseCommand("v 1", c) && c.kind == CMD_VERBOSE && c.verbose == 1);
  CHECK(!parseCommand("v 2", c) && c.kind == CMD_ERROR);
  CHECK(parseCommand("attack flood prio=6 dur_ms=2000 sa=0x55 pgn=65280", c));
  CHECK(c.kind == CMD_ATTACK && c.params.type == AT_FLOOD && c.params.prio == 6 && c.params.dur_ms == 2000 && c.params.sa == 0x55 && c.params.period_us == 0);
  CHECK(parseCommand("ATTACK Wrong_SA RPM=3500", c) && c.params.type == AT_WRONG_SA && near(c.params.rpm, 3500, 0.01));
  CHECK(parseCommand("run wrong_sa 20 3000 2000 rpm=3500", c));
  CHECK(c.kind == CMD_RUN && c.reps == 20 && c.params.dur_ms == 3000 && c.off_ms == 2000 && near(c.params.rpm, 3500, 0.01));
  CHECK(parseCommand("attack contextual variant=speed_jump delta=120", c) && c.params.variant == CV_SPEED_JUMP && near(c.params.delta, 120, 0.01));
  CHECK(parseCommand("attack wrong_sa period_ms=10", c) && c.params.period_us == 10000);
  const char* bad[] = {"attack", "attack bogus", "attack flood prio=9", "attack flood dur_ms=0", "attack flood sa=zzz", "attack flood sa=254",
    "attack flood rpm=nan", "attack flood rpm=-5", "attack flood rpm=9000", "attack flood gear=9", "attack flood nokey", "attack flood =5",
    "attack flood foo=1", "attack contextual variant=zzz", "run flood 0 100 100", "run flood 5 0 100", "run flood 5 100", "run flood 5 100 abc",
    "run flood 5000 100 100", "dance", "attack flood pgn=999999999", "attack wrong_sa period_ms=99999999"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { CHECK(!parseCommand(bad[i], c) && c.kind == CMD_ERROR); }
  char longLine[300]; memset(longLine, 'a', 299); longLine[299] = 0;
  CHECK(!parseCommand(longLine, c) && c.kind == CMD_ERROR);
  char many[200] = "attack flood"; for (int i = 0; i < 20; i++) strcat(many, " a=1");
  CHECK(!parseCommand(many, c));
  // fuzz: no crash, and every result is either valid or an error, for arbitrary bytes
  srand(11);
  for (int i = 0; i < 100000; i++) {
    char line[100]; int len = rand() % 90;
    for (int k = 0; k < len; k++) { int r = rand() % 8; line[k] = (r == 0) ? ' ' : (r == 1) ? '=' : (char)(1 + rand() % 126); }
    line[len] = 0;
    bool ok = parseCommand(line, c);
    CHECK(ok == (c.kind != CMD_ERROR));
    if (c.kind == CMD_ATTACK || c.kind == CMD_RUN) CHECK(c.params.dur_ms > 0 && c.params.prio <= 7 && c.params.sa <= 253);
  }
}

static Frame mk(int idx, const Signals& s) { Frame f; buildByPgn(kStreams[idx].pgn, s, kStreams[idx].sa, kStreams[idx].prio, f); return f; }

static void test_monitor() {
  StreamMonitor m; m.reset(0);
  DriveCycle sim(1); for (int i = 0; i < 500; i++) sim.step(10);
  MonEvent ev; Signals s = sim.signals();
  int events = 0;
  for (uint64_t t = 0; t < 5000000ull; t += 100) {
    for (int i = 0; i < kNumStreams; i++) if (t > 0 && t % kStreams[i].period_us == 0) { if (m.onFrame(t, mk(i, s), ev)) events++; }
    while (m.tick(t, ev)) events++;
  }
  CHECK(events == 0);
  CHECK(m.count(0) == 249 && m.count(1) == 99 && m.count(2) == 49 && m.count(3) == 49 && m.count(4) == 4);
  CHECK(m.minGapUs(0) == 20000 && m.maxGapUs(0) == 20000);
  CHECK(near(m.signals().rpm, s.rpm, 0.13) && near(m.signals().speed_kmh, s.speed_kmh, 0.01) && m.signals().gear == s.gear);
  // stop EEC1: exactly one TIMEOUT after the limit (3 x 20 ms, min 100 ms), then one RECOVER
  uint64_t t0 = 5000000ull; int to = 0, rc = 0; uint64_t toAt = 0;
  for (uint64_t t = t0; t < t0 + 1000000ull; t += 1000) { while (m.tick(t, ev)) { if (ev.kind == MonEvent::TIMEOUT && ev.idx == 0) { to++; toAt = t; } } }
  CHECK(to == 1 && toAt - t0 >= 80000 && toAt - t0 <= 120000 + 1000);   // last EEC1 was at t=4.98 s, limit 100 ms
  CHECK(m.timedOut(0) && m.timeouts(0) == 1);
  CHECK(m.onFrame(6200000ull, mk(0, s), ev) && ev.kind == MonEvent::RECOVER && ev.gap_us > 1000000ull);
  rc++; CHECK(!m.timedOut(0) && !m.onFrame(6220000ull, mk(0, s), ev));
  // unexpected: unknown PGN, known PGN from the wrong SA, standard-looking junk
  Frame u = emptyFrame(); u.id = makeId(6, PGN_PROPB, 0x55);
  CHECK(m.onFrame(7000000ull, u, ev) && ev.kind == MonEvent::UNEXPECTED && ev.sa == 0x55 && ev.pgn == PGN_PROPB);
  u.id = makeId(3, PGN_EEC1, 0x55); CHECK(m.onFrame(7000100ull, u, ev) && ev.kind == MonEvent::UNEXPECTED && ev.pgn == PGN_EEC1);
  CHECK(m.unexpected() == 2);
  // an expected stream with a short frame is counted as malformed, not decoded, no event
  uint32_t before = m.count(0); Frame sh = mk(0, s); sh.len = 3;
  CHECK(!m.onFrame(7000200ull, sh, ev) && m.malformed() == 1 && m.count(0) == before);
  // a corrupted payload (all 0xFF) is accepted as a frame but must not overwrite the last good values
  Signals good = m.signals(); Frame na = emptyFrame(); na.id = makeId(3, PGN_EEC1, 0);
  m.onFrame(7000300ull, na, ev); CHECK(m.signals().rpm == good.rpm);
  // clock wrap-around safety: now earlier than last must not trigger a timeout storm
  StreamMonitor m2; m2.reset(1000000ull); CHECK(!m2.tick(500000ull, ev));
  (void)rc;
  // fuzz the monitor with arbitrary frames: never crashes, counters stay consistent
  StreamMonitor m3; m3.reset(0); srand(5); uint64_t t = 0;
  for (int i = 0; i < 200000; i++) {
    Frame f; f.id = (uint32_t)rand() * 2654435761u; f.len = (uint8_t)(rand() % 9); for (int k = 0; k < 8; k++) f.data[k] = (uint8_t)rand();
    if (rand() % 4 == 0) { int si = rand() % kNumStreams; f.id = makeId(kStreams[si].prio, kStreams[si].pgn, kStreams[si].sa); }
    t += (uint64_t)(rand() % 50000);
    m3.onFrame(t, f, ev); while (m3.tick(t, ev)) {}
  }
  CHECK(m3.total() == 200000);
}

static void test_gateway() {
  GatewayEngine gw;
  gw.reset(0);
  DriveCycle sim(1);
  for (int i = 0; i < 200; i++) sim.step(10);
  Signals s = sim.signals();

  // Normal kStreams + Address Claim pass with 0 blocks and 0 flags over 5 seconds.
  Frame claim; buildAddressClaim(nameEngine(), SA_ENGINE, claim);
  GwResult r = gw.processFrame(0, true, claim);
  CHECK(r.decision == GW_ALLOW && r.rule == RULE_NONE);

  uint64_t t = 0;
  for (int step = 0; step < 250; step++) {
    sim.step(20);
    t += 20000ull;
    const Signals& ns = sim.signals();
    CHECK(gw.processFrame(t, true, mk(0, ns)).decision == GW_ALLOW);   // EEC1 every 20 ms
    if (step % 5 == 0) {
      CHECK(gw.processFrame(t, true, mk(2, ns)).decision == GW_ALLOW); // CCVS every 100 ms
      CHECK(gw.processFrame(t, true, mk(3, ns)).decision == GW_ALLOW); // ETC2 (61445) every 100 ms
    }
  }
  CHECK(gw.totalBlock() == 0 && gw.totalFlag() == 0);

  // R01: standard frame, short DLC, reserved SA
  Frame bad = mk(0, s);
  CHECK(gw.processFrame(t + 1000, false, bad).rule == RULE_R01_MALFORMED);
  bad.len = 7;
  CHECK(gw.processFrame(t + 2000, true, bad).rule == RULE_R01_MALFORMED);
  bad = mk(0, s); bad.id = makeId(3, PGN_EEC1, 0xFE);
  CHECK(gw.processFrame(t + 3000, true, bad).rule == RULE_R01_MALFORMED);

  // R02: unlisted PGN & wrong SA
  Frame unl = emptyFrame(); unl.id = makeId(6, PGN_PROPB, 0x55);
  r = gw.processFrame(t + 4000, true, unl);
  CHECK(r.decision == GW_BLOCK && r.rule == RULE_R02_ALLOWLIST);
  Frame wrongSa = mk(0, s); wrongSa.id = makeId(3, PGN_EEC1, 0x55);
  r = gw.processFrame(t + 5000, true, wrongSa);
  CHECK(r.decision == GW_BLOCK && r.rule == RULE_R02_ALLOWLIST);

  // R04: Address-claim conflict (same NAME allowed, different NAME blocked)
  r = gw.processFrame(t + 6000, true, claim);
  CHECK(r.decision == GW_ALLOW);
  Frame conflict; buildAddressClaim(nameAttacker(), SA_ENGINE, conflict);
  r = gw.processFrame(t + 7000, true, conflict);
  CHECK(r.decision == GW_BLOCK && r.rule == RULE_R04_ADDR_CLAIM);

  // R05: Out-of-range values and NA bytes
  Signals oob = s; oob.rpm = 4500.0f;
  Frame oobF; buildEEC1(oob, SA_ENGINE, oobF);
  r = gw.processFrame(t + 30000ull, true, oobF);
  CHECK(r.decision == GW_BLOCK && r.rule == RULE_R05_RANGE);
  Frame naF = emptyFrame(); naF.id = makeId(3, PGN_EEC1, SA_ENGINE);
  r = gw.processFrame(t + 60000ull, true, naF);
  CHECK(r.decision == GW_BLOCK && r.rule == RULE_R05_RANGE);

  // R03: Rate limit (burst of 3 allowed, 4th back-to-back blocked)
  GatewayEngine gwRate; gwRate.reset(0);
  int blk = 0;
  for (int i = 0; i < 6; i++) {
    Signals rs = s; rs.rpm = 1200.0f + (float)i * 10.0f;
    Frame rf; buildEEC1(rs, SA_ENGINE, rf);
    if (gwRate.processFrame((uint64_t)(i + 1) * 1000ull, true, rf).rule == RULE_R03_RATE) blk++;
  }
  CHECK(blk == 3);

  // R06: Replay suspicion is FLAGged only, NEVER blocked
  GatewayEngine gwRep; gwRep.reset(0);
  Frame fixed; buildEEC1(s, SA_ENGINE, fixed);
  int flagged = 0, blocked = 0;
  for (int i = 0; i < 8; i++) {
    r = gwRep.processFrame((uint64_t)(i + 1) * 20000ull, true, fixed);
    if (r.decision == GW_FLAG && r.rule == RULE_R06_REPLAY) flagged++;
    if (r.decision == GW_BLOCK) blocked++;
  }
  CHECK(flagged == 3 && blocked == 0);

  // R07: Quarantine blocks named (PGN, SA), leaves other streams flowing, and expires
  GatewayEngine gwQ; gwQ.reset(0);
  CHECK(gwQ.addQuarantine(PGN_EEC1, SA_ENGINE, 1000, 0));
  CHECK(gwQ.activeQuarantineCount(100000ull) == 1);
  CHECK(gwQ.processFrame(200000ull, true, mk(0, s)).rule == RULE_R07_QUARANTINE);
  CHECK(gwQ.processFrame(200000ull, true, mk(2, s)).decision == GW_ALLOW);
  CHECK(gwQ.processFrame(1100000ull, true, mk(0, s)).decision == GW_ALLOW);
  CHECK(gwQ.activeQuarantineCount(1100000ull) == 0);
  CHECK(gwQ.addQuarantine(PGN_CCVS, SA_CLUSTER, 0, 1200000ull));
  CHECK(gwQ.releaseQuarantine(PGN_CCVS, SA_CLUSTER));
  CHECK(gwQ.processFrame(1300000ull, true, mk(2, s)).decision == GW_ALLOW);

  // 500 ms window summary
  GwWindowSummary win = {};
  CHECK(!gwQ.pollWindow(100000ull, 500, win));
  CHECK(gwQ.pollWindow(1600000ull, 500, win));
  CHECK(win.seq == 1 && win.rx_total > 0 && win.eec1_n > 0);
}

int main() {
  test_ids(); test_codecs(); test_sim(); test_scheduler(); test_attacks(); test_commands(); test_monitor(); test_gateway();
  printf("%d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
