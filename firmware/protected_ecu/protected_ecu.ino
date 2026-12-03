// CIRCUIT ESP32 #2: protected ECU (Bus B, through MCP2515 #4).
// Reports what actually reaches Bus B: per-stream counts and gaps, timeouts, unexpected frames,
// and the signal values this ECU would act on. It makes no security decision.
// Serial: 921600 baud. Commands: "v 0|1" (print every frame), "reset", "status".
// NOT tested on hardware by the author.
#include <Arduino.h>
#include <esp_timer.h>
#include <circuit_j1939.h>
#include <circuit_monitor.h>
#include <circuit_can_port.h>

using namespace circuit;

#define LOOPBACK_TEST 0
#define USE_INT_PIN 0         // 0: INT unwired (4-channel BSS138 shifters cover SCK/MOSI/MISO/CS)
#define MAX_UNEXPECTED_PRINTS_PER_SEC 5   // keeps the serial port usable during a flood

static CanPort canPort;
static StreamMonitor mon;
static bool verbose = false;
static uint32_t lastStatMs = 0, lastValMs = 0, unexpectedPrinted = 0;
static char lineBuf[32];
static size_t lineLen = 0;

static uint64_t nowUs() { return (uint64_t)esp_timer_get_time(); }

static void printEvent(uint64_t now, const MonEvent& ev) {
  Serial.print(F("EVT,")); Serial.print((uint32_t)now);
  switch (ev.kind) {
    case MonEvent::TIMEOUT: Serial.print(F(",TIMEOUT,")); break;
    case MonEvent::RECOVER: Serial.print(F(",RECOVER,")); break;
    case MonEvent::UNEXPECTED: Serial.print(F(",UNEXPECTED,")); break;
    default: Serial.print(F(",NONE,")); break;
  }
  Serial.print(F("pgn=")); Serial.print(ev.pgn);
  Serial.print(F(",sa=")); Serial.print(ev.sa);
  Serial.print(F(",prio=")); Serial.print(ev.prio);
  Serial.print(F(",gap_us=")); Serial.println((uint32_t)ev.gap_us);
}

static void handleLine() {
  lineBuf[lineLen] = 0;
  if (!strcmp(lineBuf, "v 1")) { verbose = true; Serial.println(F("OK verbose on")); }
  else if (!strcmp(lineBuf, "v 0")) { verbose = false; Serial.println(F("OK verbose off")); }
  else if (!strcmp(lineBuf, "reset")) { mon.reset(nowUs()); unexpectedPrinted = 0; Serial.println(F("OK reset")); }
  else if (!strcmp(lineBuf, "status")) { Serial.print(F("STATUS,total=")); Serial.println(mon.total()); }
  else if (lineLen) Serial.println(F("ERR,commands: v 0|1, reset, status"));
}

void setup() {
  Serial.begin(921600);
  delay(300);
  Serial.println(F("CIRCUIT ESP32#2 protected ECU, lab build"));
  if (!canPort.begin(LOOPBACK_TEST, USE_INT_PIN)) {
    Serial.println(F("FATAL,MCP2515 init failed: check wiring, 5 V on VCC, crystal setting, SPI speed"));
    while (true) delay(1000);
  }
  Serial.println(F("MCP2515 ready, 250 kbit/s"));
  mon.reset(nowUs());
  lastStatMs = lastValMs = millis();
}

void loop() {
  uint64_t now = nowUs();
  Frame f;
  int drained = 0;
  while (drained++ < 32 && canPort.recv(f)) {
    now = nowUs();
    MonEvent ev;
    if (verbose) {
      Serial.print(F("RX,")); Serial.print((uint32_t)now); Serial.print(','); Serial.print(f.id, HEX); Serial.print(',');
      for (int i = 0; i < f.len; i++) { if (f.data[i] < 16) Serial.print('0'); Serial.print(f.data[i], HEX); }
      Serial.println();
    }
    if (mon.onFrame(now, f, ev)) {
      if (ev.kind != MonEvent::UNEXPECTED || unexpectedPrinted < MAX_UNEXPECTED_PRINTS_PER_SEC) {
        printEvent(now, ev);
        if (ev.kind == MonEvent::UNEXPECTED) unexpectedPrinted++;
      }
    }
  }
  MonEvent ev;
  now = nowUs();
  while (mon.tick(now, ev)) printEvent(now, ev);

  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') { if (lineLen) handleLine(); lineLen = 0; }
    else if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = ch;
    else lineLen = 0;
  }

  uint32_t ms = millis();
  if ((uint32_t)(ms - lastValMs) >= 500) {
    lastValMs += 500;
    const Signals& s = mon.signals();
    Serial.print(F("VAL,")); Serial.print(ms);
    Serial.print(F(",rpm=")); Serial.print(s.rpm, 1);
    Serial.print(F(",speed=")); Serial.print(s.speed_kmh, 1);
    Serial.print(F(",gear=")); Serial.print(s.gear);
    Serial.print(F(",coolant=")); Serial.print(s.coolant_c, 0);
    Serial.print(F(",pedal=")); Serial.println(s.pedal_pct, 1);
  }
  if ((uint32_t)(ms - lastStatMs) >= 1000) {
    lastStatMs += 1000;
    unexpectedPrinted = 0;
    Serial.print(F("RXSTAT,")); Serial.print(ms);
    for (int i = 0; i < kNumStreams; i++) {
      Serial.print(',');  Serial.print(kStreams[i].pgn);
      Serial.print('=');  Serial.print(mon.count(i));
      Serial.print('/');  Serial.print(mon.timeouts(i));
    }
    Serial.print(F(",unexpected=")); Serial.print(mon.unexpected());
    Serial.print(F(",malformed=")); Serial.print(mon.malformed());
    Serial.print(F(",std=")); Serial.print(canPort.rxStandard());
    Serial.print(F(",eec1_gap_us=")); Serial.print(mon.minGapUs(0)); Serial.print('/'); Serial.println(mon.maxGapUs(0));
    mon.clearGapStats();
  }
}
