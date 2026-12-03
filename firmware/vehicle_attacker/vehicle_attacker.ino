// CIRCUIT ESP32 #1: vehicle simulator + scripted attacker (Bus A, through MCP2515 #3).
// Serial: 921600 baud, newline-terminated commands. Type "help".
// NOT tested on hardware by the author. Pins and SPI speed: see circuit_can_port.h.
#include <Arduino.h>
#include <esp_timer.h>
#include <circuit_j1939.h>
#include <circuit_sim.h>
#include <circuit_attack.h>
#include <circuit_cmd.h>
#include <circuit_can_port.h>

using namespace circuit;

#define PIN_TRIGGER 25        // goes HIGH while an attack is active; probe with the logic analyser (verify the pin is free)
#define LOOPBACK_TEST 0       // 1 = bring-up steps 3/4: frames stay inside the MCP2515
#define USE_INT_PIN 0         // 0: INT unwired (4-channel BSS138 shifters cover SCK/MOSI/MISO/CS)

static CanPort canPort;
static DriveCycle sim(1);
static LegitScheduler sched;
static AttackEngine atk;
static uint32_t lastSimMs = 0;
static uint32_t txFail = 0, atkSent = 0;
static uint32_t lastStatMs = 0;
static char lineBuf[96];
static size_t lineLen = 0;

static uint64_t nowUs() { return (uint64_t)esp_timer_get_time(); }

static void printHelp() {
  Serial.println(F("commands:"));
  Serial.println(F("  status | stop | normal | v 0|1 | help"));
  Serial.println(F("  attack <type> [key=value ...]"));
  Serial.println(F("  run <type> <reps> <on_ms> <off_ms> [key=value ...]"));
  Serial.println(F("types: wrong_sa correct_sa flood claim_conflict contextual replay_rec replay_play"));
  Serial.println(F("keys : sa prio pgn period_ms period_us dur_ms rpm speed delta gear variant"));
  Serial.println(F("       variant = rpm_speed | speed_jump | gear_mismatch (contextual)"));
}

static void printParams(const AttackParams& p) {
  Serial.print(attackName(p.type));
  Serial.print(",sa=0x"); Serial.print(p.sa, HEX);
  Serial.print(",prio="); Serial.print(p.prio);
  Serial.print(",pgn="); Serial.print(p.pgn);
  Serial.print(",period_us="); Serial.print(p.period_us);
  Serial.print(",dur_ms="); Serial.print(p.dur_ms);
}

static void sendFrame(const Frame& f, bool legit, int streamIdx) {
  bool ok = canPort.send(f);
  if (!ok) txFail++;
  else if (!legit) atkSent++;
  (void)streamIdx;
}

static void handleCommand(const Command& c) {
  uint64_t now = nowUs();
  switch (c.kind) {
    case CMD_NONE: break;
    case CMD_HELP: printHelp(); break;
    case CMD_STOP: atk.stop(now); Serial.println(F("OK stop")); break;
    case CMD_VERBOSE: Serial.println(F("OK (v is used by the receiver only)")); break;
    case CMD_STATUS:
      Serial.print(F("STATUS,active=")); Serial.print(atk.active() ? 1 : 0);
      Serial.print(F(",reps_left=")); Serial.print(atk.repsLeft());
      Serial.print(F(",recorded=")); Serial.print(atk.recorded());
      Serial.print(F(",tx_fail=")); Serial.println(txFail);
      break;
    case CMD_ATTACK:
      atk.stop(now);
      atk.schedule(c.params, 1, 0, now);
      Serial.println(F("OK attack scheduled"));
      break;
    case CMD_RUN:
      atk.stop(now);
      atk.schedule(c.params, c.reps, c.off_ms, now);
      Serial.println(F("OK run scheduled"));
      break;
    case CMD_ERROR:
      Serial.print(F("ERR,")); Serial.println(c.err);
      break;
  }
}

static void readSerial() {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (lineLen > 0) {
        lineBuf[lineLen] = 0;
        Command c;
        parseCommand(lineBuf, c);
        handleCommand(c);
      }
      lineLen = 0;
    } else if (lineLen < sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = ch;
    } else {
      lineLen = 0;                 // overlong line: drop it
      Serial.println(F("ERR,line too long"));
    }
  }
}

void setup() {
  Serial.begin(921600);
  delay(300);
  pinMode(PIN_TRIGGER, OUTPUT);
  digitalWrite(PIN_TRIGGER, LOW);
  Serial.println(F("CIRCUIT ESP32#1 vehicle+attacker, lab build"));
  if (!canPort.begin(LOOPBACK_TEST, USE_INT_PIN)) {
    Serial.println(F("FATAL,MCP2515 init failed: check wiring, 5 V on VCC, crystal setting, SPI speed"));
    while (true) delay(1000);
  }
  Serial.println(F("MCP2515 ready, 250 kbit/s"));
  Frame claim;
  buildAddressClaim(nameEngine(), SA_ENGINE, claim);
  canPort.send(claim);
  uint64_t now = nowUs();
  sched.init(now);
  lastSimMs = millis();
  lastStatMs = lastSimMs;
  printHelp();
}

void loop() {
  uint64_t now = nowUs();
  uint32_t ms = millis();
  int steps = 0;
  while ((uint32_t)(ms - lastSimMs) >= 10 && steps < 20) { sim.step(10); lastSimMs += 10; steps++; }

  Signals sig = sim.signals();
  atk.applyOverride(sig);

  Frame f;
  int guard = 0;
  while (guard++ < 4 && sched.poll(now, sig, f)) {
    sendFrame(f, true, sched.lastIndex());
    atk.recordLegit(now, f);
  }

  // Attack frames: at most 4 per loop pass so the legitimate stream keeps its schedule.
  AttackParams sp; uint32_t fr;
  bool more = true;
  for (int burst = 0; burst < 4 && more; burst++) {
    more = atk.poll(now, f);
    if (atk.takeStarted(sp)) {
      digitalWrite(PIN_TRIGGER, HIGH);
      Serial.print(F("EVT,")); Serial.print((uint32_t)now); Serial.print(F(",ATTACK_START,"));
      printParams(sp); Serial.println();
    }
    if (more) sendFrame(f, false, -1);
  }
  if (atk.takeStopped(sp, fr)) {
    digitalWrite(PIN_TRIGGER, LOW);
    Serial.print(F("EVT,")); Serial.print((uint32_t)nowUs()); Serial.print(F(",ATTACK_STOP,"));
    Serial.print(attackName(sp.type)); Serial.print(F(",frames=")); Serial.println(fr);
  }

  readSerial();

  if ((uint32_t)(ms - lastStatMs) >= 1000) {
    lastStatMs += 1000;
    Serial.print(F("TX,")); Serial.print(ms);
    for (int i = 0; i < kNumStreams; i++) { Serial.print(','); Serial.print(kStreams[i].pgn); Serial.print('='); Serial.print(sched.sent(i)); }
    Serial.print(F(",atk=")); Serial.print(atkSent);
    Serial.print(F(",fail=")); Serial.println(txFail);
  }
}
