// CIRCUIT Arduino UNO Q Gateway (STM32U585 fast path: Bus A -> Rules/Quarantine -> Bus B).
// Uses ONE shared stream table (`kStreams` in circuit_j1939.h) plus PGN 60928 (Address Claim).
// Policy:
//   - BLOCK: allowlist violations, rate excess, out-of-range values, address-claim conflicts, quarantined sources.
//   - FLAG (forwarded & logged, NEVER blocked): replay suspicion (R06).
//
// Hardware status:
//   - NOT compiled against arduino:zephyr core and NOT hardware-tested.
//   - Proposed pins: D13 SCK, D11 MOSI, D12 MISO, D10 CS_A, D9 CS_B, D2 INT_A, D3 INT_B.
//   - Avoid 1.8 V JCTL / MEDIA pins.
//
// Linux Bridge protocol:
//   - Default: Serial/UART JSONL + structured CSV lines at 921600 baud (also works on PC test).
//   - Set UNOQ_USE_ROUTER_BRIDGE 1 after verifying Arduino_RouterBridge on arduino:zephyr.
#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include <circuit_j1939.h>
#include <circuit_gateway.h>
#include "unoq_can_port.h"

#ifndef UNOQ_USE_ROUTER_BRIDGE
#define UNOQ_USE_ROUTER_BRIDGE 0
#endif

#if UNOQ_USE_ROUTER_BRIDGE
#include <Arduino_RouterBridge.h>
#endif

#ifndef GW_LOOPBACK_TEST
#define GW_LOOPBACK_TEST 0
#endif

#ifndef GW_WINDOW_MS
#define GW_WINDOW_MS 500UL
#endif

using namespace circuit;

static UnoQDualCanPort canPort;
static GatewayEngine gw;
static bool emitJsonlTap = false;   // toggle with "TAP 1" / "TAP 0" for C3 R2 raw capture

static uint64_t monoUsBase = 0;
static uint32_t lastMicros32 = 0;
static char cmdBuf[96];
static size_t cmdLen = 0;

static uint64_t nowUs() {
  uint32_t cur = (uint32_t)micros();
  uint32_t dt = cur - lastMicros32;
  lastMicros32 = cur;
  monoUsBase += (uint64_t)dt;
  return monoUsBase;
}

static void printHexBytes(const uint8_t* data, uint8_t len) {
  for (uint8_t i = 0; i < len; i++) {
    if (data[i] < 16) Serial.print('0');
    Serial.print(data[i], HEX);
  }
}

static void emitJsonlFrame(uint64_t ts_us, bool is_ext, const Frame& f) {
  Serial.print(F("JSONL,{\"ts_us\":"));
  Serial.print((unsigned long)ts_us);
  Serial.print(F(",\"can_id\":"));
  Serial.print((unsigned long)(f.id & 0x1FFFFFFFUL));
  Serial.print(F(",\"extended\":"));
  Serial.print(is_ext ? F("true") : F("false"));
  Serial.print(F(",\"dlc\":"));
  Serial.print((unsigned int)f.len);
  Serial.print(F(",\"data\":["));
  for (uint8_t i = 0; i < f.len; i++) {
    if (i > 0) Serial.print(',');
    Serial.print((unsigned int)f.data[i]);
  }
  Serial.println(F("],\"bus\":\"A\",\"rtr\":false,\"error_frame\":false}"));
}

static void emitEvent(uint64_t ts_us, const GwResult& r, const Frame& f) {
  Serial.print(F("EVT,"));
  Serial.print((unsigned long)ts_us);
  Serial.print(',');
  Serial.print(decisionName(r.decision));
  Serial.print(',');
  Serial.print(ruleName(r.rule));
  Serial.print(F(",pgn="));
  Serial.print((unsigned long)r.pgn);
  Serial.print(F(",sa="));
  Serial.print((unsigned int)r.sa);
  Serial.print(F(",id=0x"));
  Serial.print((unsigned long)f.id, HEX);
  Serial.print(F(",dlc="));
  Serial.print((unsigned int)f.len);
  Serial.print(F(",data="));
  printHexBytes(f.data, f.len);
  Serial.println();
}

static void emitWindow(const GwWindowSummary& w) {
  float rpmMean = w.eec1_n ? (w.rpm_sum / (float)w.eec1_n) : 0.0f;
  float rpmDelta = w.eec1_n ? (w.rpm_last - w.rpm_first) : 0.0f;
  float spdMean = w.ccvs_n ? (w.speed_sum / (float)w.ccvs_n) : 0.0f;
  float spdDelta = w.ccvs_n ? (w.speed_last - w.speed_first) : 0.0f;
  float pedMean = w.eec2_n ? (w.pedal_sum / (float)w.eec2_n) : 0.0f;
  float gearMean = w.etc2_n ? (w.gear_sum / (float)w.etc2_n) : 0.0f;
  float coolMean = w.et1_n ? (w.coolant_sum / (float)w.et1_n) : 0.0f;

  Serial.print(F("WIN,seq=")); Serial.print((unsigned long)w.seq);
  Serial.print(F(",t_us=")); Serial.print((unsigned long)w.end_us);
  Serial.print(F(",rx=")); Serial.print((unsigned long)w.rx_total);
  Serial.print(F(",allow=")); Serial.print((unsigned long)w.allowed);
  Serial.print(F(",flag=")); Serial.print((unsigned long)w.flagged);
  Serial.print(F(",block=")); Serial.print((unsigned long)w.blocked);
  Serial.print(F(",r01=")); Serial.print((unsigned long)w.rule_counts[RULE_R01_MALFORMED]);
  Serial.print(F(",r02=")); Serial.print((unsigned long)w.rule_counts[RULE_R02_ALLOWLIST]);
  Serial.print(F(",r03=")); Serial.print((unsigned long)w.rule_counts[RULE_R03_RATE]);
  Serial.print(F(",r04=")); Serial.print((unsigned long)w.rule_counts[RULE_R04_ADDR_CLAIM]);
  Serial.print(F(",r05=")); Serial.print((unsigned long)w.rule_counts[RULE_R05_RANGE]);
  Serial.print(F(",r06=")); Serial.print((unsigned long)w.rule_counts[RULE_R06_REPLAY]);
  Serial.print(F(",r07=")); Serial.print((unsigned long)w.rule_counts[RULE_R07_QUARANTINE]);
  Serial.print(F(",eec1_n=")); Serial.print((unsigned long)w.eec1_n);
  Serial.print(F(",eec2_n=")); Serial.print((unsigned long)w.eec2_n);
  Serial.print(F(",ccvs_n=")); Serial.print((unsigned long)w.ccvs_n);
  Serial.print(F(",etc2_n=")); Serial.print((unsigned long)w.etc2_n);
  Serial.print(F(",et1_n=")); Serial.print((unsigned long)w.et1_n);
  Serial.print(F(",rpm_mean=")); Serial.print(rpmMean, 2);
  Serial.print(F(",rpm_delta=")); Serial.print(rpmDelta, 2);
  Serial.print(F(",spd_mean=")); Serial.print(spdMean, 2);
  Serial.print(F(",spd_delta=")); Serial.print(spdDelta, 2);
  Serial.print(F(",ped_mean=")); Serial.print(pedMean, 2);
  Serial.print(F(",gear_mean=")); Serial.print(gearMean, 2);
  Serial.print(F(",gear_last=")); Serial.print(w.gear_last);
  Serial.print(F(",cool_mean=")); Serial.print(coolMean, 2);
  Serial.print(F(",q_cnt=")); Serial.println(gw.activeQuarantineCount(w.end_us));
}

static void handleCommandLine(char* line) {
  char* tok[6];
  int nt = 0;
  for (char* p = strtok(line, " \t\r\n"); p && nt < 6; p = strtok(NULL, " \t\r\n")) {
    tok[nt++] = p;
  }
  if (nt == 0) return;

  uint64_t now = nowUs();
  if (strcmp(tok[0], "QUARANTINE") == 0 || strcmp(tok[0], "Q") == 0) {
    if (nt < 3) { Serial.println(F("ERR,usage: QUARANTINE <pgn> <sa> [dur_ms]")); return; }
    uint32_t pgn = (uint32_t)strtoul(tok[1], NULL, 0);
    uint8_t sa = (uint8_t)strtoul(tok[2], NULL, 0);
    uint32_t dur_ms = (nt >= 4) ? (uint32_t)strtoul(tok[3], NULL, 0) : 10000UL;
    if (gw.addQuarantine(pgn, sa, dur_ms, now)) {
      Serial.print(F("OK,QUARANTINE,pgn=")); Serial.print((unsigned long)pgn);
      Serial.print(F(",sa=")); Serial.print((unsigned int)sa);
      Serial.print(F(",dur_ms=")); Serial.println((unsigned long)dur_ms);
    } else {
      Serial.println(F("ERR,quarantine table full"));
    }
  } else if (strcmp(tok[0], "RELEASE") == 0 || strcmp(tok[0], "R") == 0) {
    if (nt < 3) { Serial.println(F("ERR,usage: RELEASE <pgn> <sa>")); return; }
    uint32_t pgn = (uint32_t)strtoul(tok[1], NULL, 0);
    uint8_t sa = (uint8_t)strtoul(tok[2], NULL, 0);
    gw.releaseQuarantine(pgn, sa);
    Serial.print(F("OK,RELEASE,pgn=")); Serial.print((unsigned long)pgn);
    Serial.print(F(",sa=")); Serial.println((unsigned int)sa);
  } else if (strcmp(tok[0], "TAP") == 0 && nt >= 2) {
    emitJsonlTap = (atoi(tok[1]) != 0);
    Serial.print(F("OK,TAP=")); Serial.println(emitJsonlTap ? 1 : 0);
  } else if (strcmp(tok[0], "STATUS") == 0) {
    Serial.print(F("STATUS,rx=")); Serial.print((unsigned long)gw.totalRx());
    Serial.print(F(",allow=")); Serial.print((unsigned long)gw.totalAllow());
    Serial.print(F(",flag=")); Serial.print((unsigned long)gw.totalFlag());
    Serial.print(F(",block=")); Serial.print((unsigned long)gw.totalBlock());
    Serial.print(F(",tx_fail_b=")); Serial.print((unsigned long)canPort.txFailB());
    Serial.print(F(",q_cnt=")); Serial.println(gw.activeQuarantineCount(now));
  } else if (strcmp(tok[0], "RESET") == 0) {
    gw.reset(now);
    Serial.println(F("OK,RESET"));
  } else {
    Serial.println(F("ERR,unknown command"));
  }
}

void setup() {
  Serial.begin(921600);
  delay(300);
  Serial.println(F("CIRCUIT UNO Q gateway (STM32 fast path), lab build"));
  if (!canPort.begin(GW_LOOPBACK_TEST, GW_LOOPBACK_TEST)) {
    Serial.println(F("FATAL,UNO Q dual MCP2515 init failed: check 3.3V/5V shifters, 8MHz crystal, SPI pins"));
    while (true) delay(1000);
  }
  Serial.println(F("MCP2515 Bus A & Bus B ready, 250 kbit/s"));
  gw.reset(nowUs());
}

void loop() {
  Frame f;
  bool isExt = false;
  int drained = 0;

  while (drained++ < 32 && canPort.recvA(f, isExt)) {
    uint64_t now = nowUs();
    if (emitJsonlTap) {
      emitJsonlFrame(now, isExt, f);
    }
    GwResult r = gw.processFrame(now, isExt, f);
    if (r.decision == GW_ALLOW || r.decision == GW_FLAG) {
      canPort.sendB(f);
    }
    if (r.decision != GW_ALLOW) {
      emitEvent(now, r, f);
    }
  }

  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (cmdLen > 0) {
        cmdBuf[cmdLen] = '\0';
        handleCommandLine(cmdBuf);
      }
      cmdLen = 0;
    } else if (cmdLen < sizeof(cmdBuf) - 1) {
      cmdBuf[cmdLen++] = ch;
    } else {
      cmdLen = 0;
    }
  }

  GwWindowSummary win;
  if (gw.pollWindow(nowUs(), GW_WINDOW_MS, win)) {
    emitWindow(win);
  }
}
