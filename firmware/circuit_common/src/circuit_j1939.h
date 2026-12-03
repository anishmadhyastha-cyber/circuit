// CIRCUIT shared J1939 helpers (C++11, no Arduino dependency).
// All signal layouts and stream periods are LAB values. Verify against the
// J1939-71 tables or a DBC file before quoting them anywhere.
#pragma once
#include <stdint.h>
#include <string.h>

namespace circuit {

// PGNs (PDU1 PGNs carry a zero low byte).
static const uint32_t PGN_EEC2 = 61443;        // 0x00F003
static const uint32_t PGN_EEC1 = 61444;        // 0x00F004
// NOTE: 61445 (ETC2, gear) is NOT in the original frozen PGN list. Flagged here explicitly:
// keep it in kStreams if the gateway forwards gear, or remove it if reverting to the original frozen list.
static const uint32_t PGN_ETC2 = 61445;        // 0x00F005  (gear) - NOT in original frozen PGN list
static const uint32_t PGN_ET1 = 65262;         // 0x00FEEE
static const uint32_t PGN_CCVS = 65265;        // 0x00FEF1
static const uint32_t PGN_ADDR_CLAIM = 60928;  // 0x00EE00 (PDU1)
static const uint32_t PGN_PROPB = 65280;       // 0x00FF00 proprietary B, used as flood payload

// Lab source-address assignment.
static const uint8_t SA_ENGINE = 0x00;
static const uint8_t SA_TRANSMISSION = 0x03;
static const uint8_t SA_CLUSTER = 0x17;
static const uint8_t DA_GLOBAL = 0xFF;

struct Frame {
  uint32_t id;      // 29-bit identifier
  uint8_t len;
  uint8_t data[8];
};

inline Frame emptyFrame() {
  Frame f;
  f.id = 0;
  f.len = 8;
  memset(f.data, 0xFF, 8);
  return f;
}

struct IdFields {
  uint8_t prio;
  uint32_t pgn;  // for PDU1 the low byte is 0 and `da` holds the destination
  uint8_t sa;
  uint8_t da;    // DA_GLOBAL for PDU2
  bool pdu1;
};

inline uint32_t makeId(uint8_t prio, uint32_t pgn, uint8_t sa, uint8_t da = DA_GLOBAL) {
  uint8_t pf = (uint8_t)((pgn >> 8) & 0xFF);
  uint8_t ps = (pf < 240) ? da : (uint8_t)(pgn & 0xFF);
  uint32_t dp = (pgn >> 16) & 0x3;
  return ((uint32_t)(prio & 7) << 26) | (dp << 24) | ((uint32_t)pf << 16) | ((uint32_t)ps << 8) | sa;
}

inline IdFields parseId(uint32_t id) {
  IdFields r;
  id &= 0x1FFFFFFFu;
  r.prio = (uint8_t)((id >> 26) & 7);
  uint32_t dp = (id >> 24) & 3;
  uint8_t pf = (uint8_t)((id >> 16) & 0xFF);
  uint8_t ps = (uint8_t)((id >> 8) & 0xFF);
  r.sa = (uint8_t)(id & 0xFF);
  r.pdu1 = pf < 240;
  r.pgn = (dp << 16) | ((uint32_t)pf << 8) | (r.pdu1 ? 0 : ps);
  r.da = r.pdu1 ? ps : DA_GLOBAL;
  return r;
}

// Vehicle signals shared by the simulator, the encoders and the receiver.
struct Signals {
  float rpm;
  float speed_kmh;
  float coolant_c;
  float pedal_pct;
  float load_pct;
  float torque_pct;
  int gear;      // 0 = neutral, 1..8 forward
  bool idle;
};

inline Signals zeroSignals() {
  Signals s;
  s.rpm = 0; s.speed_kmh = 0; s.coolant_c = 20; s.pedal_pct = 0;
  s.load_pct = 0; s.torque_pct = 0; s.gear = 0; s.idle = true;
  return s;
}

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint16_t roundU16(float v, float maxv) { return (uint16_t)(clampf(v, 0.0f, maxv) + 0.5f); }

// ---- encoders ------------------------------------------------------------
// EEC1 (61444): engine speed SPN 190 = bytes 4-5, 0.125 rpm/bit; torque SPN 513 byte 3, offset -125 %.
inline void buildEEC1(const Signals& s, uint8_t sa, Frame& f, uint8_t prio = 3) {
  f = emptyFrame();
  f.id = makeId(prio, PGN_EEC1, sa);
  f.data[0] = 0xF0;
  f.data[1] = (uint8_t)roundU16(s.pedal_pct + 125.0f, 250);
  f.data[2] = (uint8_t)roundU16(s.torque_pct + 125.0f, 250);
  uint16_t raw = roundU16(s.rpm * 8.0f, 64255);
  f.data[3] = (uint8_t)(raw & 0xFF);
  f.data[4] = (uint8_t)(raw >> 8);
  f.data[5] = sa;
}
// EEC2 (61443): accelerator pedal SPN 91 byte 2, 0.4 %/bit; load SPN 92 byte 3, 1 %/bit.
inline void buildEEC2(const Signals& s, uint8_t sa, Frame& f, uint8_t prio = 3) {
  f = emptyFrame();
  f.id = makeId(prio, PGN_EEC2, sa);
  f.data[0] = (uint8_t)(0xFC | (s.idle ? 1 : 0));
  f.data[1] = (uint8_t)roundU16(s.pedal_pct / 0.4f, 250);
  f.data[2] = (uint8_t)roundU16(s.load_pct, 250);
}
// CCVS (65265): wheel-based speed SPN 84 bytes 2-3, 1/256 km/h per bit.
inline void buildCCVS(const Signals& s, uint8_t sa, Frame& f, uint8_t prio = 6) {
  f = emptyFrame();
  f.id = makeId(prio, PGN_CCVS, sa);
  uint16_t raw = roundU16(s.speed_kmh * 256.0f, 64255);
  f.data[1] = (uint8_t)(raw & 0xFF);
  f.data[2] = (uint8_t)(raw >> 8);
}
// ET1 (65262): engine coolant temperature SPN 110 byte 1, 1 C/bit, offset -40 C.
inline void buildET1(const Signals& s, uint8_t sa, Frame& f, uint8_t prio = 6) {
  f = emptyFrame();
  f.id = makeId(prio, PGN_ET1, sa);
  f.data[0] = (uint8_t)roundU16(s.coolant_c + 40.0f, 250);
}
// ETC2 (61445): selected gear SPN 524 byte 1, current gear SPN 523 byte 4, offset -125.
inline void buildETC2(const Signals& s, uint8_t sa, Frame& f, uint8_t prio = 6) {
  f = emptyFrame();
  f.id = makeId(prio, PGN_ETC2, sa);
  uint8_t g = (uint8_t)roundU16((float)s.gear + 125.0f, 250);
  f.data[0] = g;
  f.data[3] = g;
}
inline bool buildByPgn(uint32_t pgn, const Signals& s, uint8_t sa, uint8_t prio, Frame& f) {
  switch (pgn) {
    case PGN_EEC1: buildEEC1(s, sa, f, prio); return true;
    case PGN_EEC2: buildEEC2(s, sa, f, prio); return true;
    case PGN_CCVS: buildCCVS(s, sa, f, prio); return true;
    case PGN_ET1:  buildET1(s, sa, f, prio); return true;
    case PGN_ETC2: buildETC2(s, sa, f, prio); return true;
    default: return false;
  }
}

// ---- decoders (return false for short frames or "not available"/error codes) ----
inline bool decodeEEC1(const Frame& f, Signals& s) {
  if (f.len < 8) return false;
  uint16_t raw = (uint16_t)(f.data[3] | (f.data[4] << 8));
  if (raw >= 0xFB00) return false;
  s.rpm = raw * 0.125f;
  if (f.data[2] < 0xFB) s.torque_pct = (float)f.data[2] - 125.0f;
  return true;
}
inline bool decodeEEC2(const Frame& f, Signals& s) {
  if (f.len < 8 || f.data[1] >= 0xFB) return false;
  s.pedal_pct = f.data[1] * 0.4f;
  if (f.data[2] < 0xFB) s.load_pct = (float)f.data[2];
  s.idle = (f.data[0] & 3) == 1;
  return true;
}
inline bool decodeCCVS(const Frame& f, Signals& s) {
  if (f.len < 8) return false;
  uint16_t raw = (uint16_t)(f.data[1] | (f.data[2] << 8));
  if (raw >= 0xFB00) return false;
  s.speed_kmh = raw / 256.0f;
  return true;
}
inline bool decodeET1(const Frame& f, Signals& s) {
  if (f.len < 8 || f.data[0] >= 0xFB) return false;
  s.coolant_c = (float)f.data[0] - 40.0f;
  return true;
}
inline bool decodeETC2(const Frame& f, Signals& s) {
  if (f.len < 8 || f.data[3] >= 0xFB) return false;
  s.gear = (int)f.data[3] - 125;
  return true;
}
inline bool decodeByPgn(uint32_t pgn, const Frame& f, Signals& s) {
  switch (pgn) {
    case PGN_EEC1: return decodeEEC1(f, s);
    case PGN_EEC2: return decodeEEC2(f, s);
    case PGN_CCVS: return decodeCCVS(f, s);
    case PGN_ET1:  return decodeET1(f, s);
    case PGN_ETC2: return decodeETC2(f, s);
    default: return false;
  }
}

// ---- address claim NAME (64 bit, little-endian on the wire) ----
struct Name {
  uint32_t identity;          // 21 bits
  uint16_t manufacturer;      // 11 bits
  uint8_t ecuInstance;        // 3
  uint8_t functionInstance;   // 5
  uint8_t function;           // 8
  uint8_t vehicleSystem;      // 7
  uint8_t vehicleSystemInst;  // 4
  uint8_t industryGroup;      // 3
  bool arbitraryAddress;      // 1
};
inline void encodeName(const Name& n, uint8_t out[8]) {
  uint64_t v = 0;
  v |= (uint64_t)(n.identity & 0x1FFFFF);
  v |= (uint64_t)(n.manufacturer & 0x7FF) << 21;
  v |= (uint64_t)(n.ecuInstance & 0x7) << 32;
  v |= (uint64_t)(n.functionInstance & 0x1F) << 35;
  v |= (uint64_t)n.function << 40;
  v |= (uint64_t)(n.vehicleSystem & 0x7F) << 49;
  v |= (uint64_t)(n.vehicleSystemInst & 0xF) << 56;
  v |= (uint64_t)(n.industryGroup & 0x7) << 60;
  v |= (uint64_t)(n.arbitraryAddress ? 1 : 0) << 63;
  for (int i = 0; i < 8; i++) out[i] = (uint8_t)(v >> (8 * i));
}
inline Name nameEngine() {
  Name n = {0x01001, 0x123, 0, 0, 0, 0, 0, 1, true};   // lab values
  return n;
}
inline Name nameAttacker() {
  Name n = {0x0AAAA, 0x456, 0, 0, 0, 0, 0, 1, true};   // lab values, differs from nameEngine
  return n;
}
inline void buildAddressClaim(const Name& n, uint8_t sa, Frame& f) {
  f = emptyFrame();
  f.id = makeId(6, PGN_ADDR_CLAIM, sa, DA_GLOBAL);
  encodeName(n, f.data);
}

// ---- the five (plus gear) streams the legitimate sender produces ----
// Shared stream table used by BOTH the ESP32 sketches and the UNO Q gateway.
// NOTE: PGN 61445 (ETC2, gear) is NOT in the original frozen PGN list (see header note).
struct StreamDef {
  uint32_t pgn;
  uint8_t sa;
  uint8_t prio;
  uint32_t period_us;  // LAB value
};
static const int kNumStreams = 5;
static const StreamDef kStreams[kNumStreams] = {
  {PGN_EEC1, SA_ENGINE,       3,   20000},
  {PGN_EEC2, SA_ENGINE,       3,   50000},
  {PGN_CCVS, SA_CLUSTER,      6,  100000},
  {PGN_ETC2, SA_TRANSMISSION, 6,  100000},
  {PGN_ET1,  SA_ENGINE,       6, 1000000},
};

// Gateway allowlist: the 5 streams in kStreams plus PGN 60928 (Address Claim, any valid SA 0..253).
inline bool isGatewayAllowlisted(uint32_t pgn, uint8_t sa) {
  if (pgn == PGN_ADDR_CLAIM) return sa <= 253;
  for (int i = 0; i < kNumStreams; i++) {
    if (kStreams[i].pgn == pgn && kStreams[i].sa == sa) return true;
  }
  return false;
}

}  // namespace circuit
