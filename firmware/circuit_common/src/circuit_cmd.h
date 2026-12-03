// Serial command parser for ESP32 #1 (C++11, no Arduino dependency).
//   help | status | stop | normal | v 0|1
//   attack <type> [key=value ...]
//   run <type> <reps> <on_ms> <off_ms> [key=value ...]
// types: wrong_sa correct_sa flood claim_conflict contextual replay_rec replay_play
// keys : sa prio pgn period_ms period_us dur_ms rpm speed delta gear variant(rpm_speed|speed_jump|gear_mismatch)
#pragma once
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "circuit_attack.h"

namespace circuit {

enum CmdKind { CMD_NONE = 0, CMD_HELP, CMD_STATUS, CMD_STOP, CMD_ATTACK, CMD_RUN, CMD_VERBOSE, CMD_ERROR };

struct Command {
  CmdKind kind;
  AttackParams params;
  uint16_t reps;
  uint32_t off_ms;
  int verbose;
  char err[48];
};

inline bool parseAttackType(const char* s, AttackType& t) {
  static const AttackType kAll[7] = {AT_WRONG_SA, AT_CORRECT_SA, AT_FLOOD, AT_CLAIM_CONFLICT,
                                     AT_CONTEXTUAL, AT_REPLAY_REC, AT_REPLAY_PLAY};
  for (int i = 0; i < 7; i++) if (strcmp(s, attackName(kAll[i])) == 0) { t = kAll[i]; return true; }
  return false;
}

inline bool parseUInt(const char* s, uint32_t maxv, uint32_t& out) {
  if (!*s) return false;
  char* end = 0;
  unsigned long v = strtoul(s, &end, 0);   // base 0: accepts 0x.. hex
  if (*end != 0 || v > maxv) return false;
  out = (uint32_t)v;
  return true;
}
inline bool parseFloatStrict(const char* s, float lo, float hi, float& out) {
  if (!*s) return false;
  char* end = 0;
  double v = strtod(s, &end);
  if (*end != 0 || !(v >= lo && v <= hi)) return false;   // also rejects NaN
  out = (float)v;
  return true;
}

inline bool setError(Command& c, const char* msg) {
  c.kind = CMD_ERROR;
  size_t i = 0;
  while (msg[i] && i < sizeof(c.err) - 1) { c.err[i] = msg[i]; i++; }
  c.err[i] = 0;
  return false;
}

inline bool applyKeyValue(AttackParams& p, const char* key, const char* val, Command& c) {
  uint32_t u; float f;
  if (!strcmp(key, "sa"))        { if (!parseUInt(val, 253, u)) return setError(c, "bad sa (0..253)"); p.sa = (uint8_t)u; }
  else if (!strcmp(key, "prio")) { if (!parseUInt(val, 7, u)) return setError(c, "bad prio (0..7)"); p.prio = (uint8_t)u; }
  else if (!strcmp(key, "pgn"))  { if (!parseUInt(val, 0x3FFFF, u)) return setError(c, "bad pgn"); p.pgn = u; }
  else if (!strcmp(key, "period_ms")) { if (!parseUInt(val, 60000, u)) return setError(c, "bad period_ms"); p.period_us = u * 1000u; }
  else if (!strcmp(key, "period_us")) { if (!parseUInt(val, 60000000u, u)) return setError(c, "bad period_us"); p.period_us = u; }
  else if (!strcmp(key, "dur_ms"))    { if (!parseUInt(val, 600000, u) || u == 0) return setError(c, "bad dur_ms (1..600000)"); p.dur_ms = u; }
  else if (!strcmp(key, "rpm"))   { if (!parseFloatStrict(val, 0, 8031, f)) return setError(c, "bad rpm (0..8031)"); p.rpm = f; }
  else if (!strcmp(key, "speed")) { if (!parseFloatStrict(val, 0, 250, f)) return setError(c, "bad speed (0..250)"); p.speed = f; }
  else if (!strcmp(key, "delta")) { if (!parseFloatStrict(val, 0, 250, f)) return setError(c, "bad delta (0..250)"); p.delta = f; }
  else if (!strcmp(key, "gear"))  { if (!parseUInt(val, 8, u)) return setError(c, "bad gear (0..8)"); p.gear = (int)u; }
  else if (!strcmp(key, "variant")) {
    if (!strcmp(val, "rpm_speed")) p.variant = CV_RPM_SPEED;
    else if (!strcmp(val, "speed_jump")) p.variant = CV_SPEED_JUMP;
    else if (!strcmp(val, "gear_mismatch")) p.variant = CV_GEAR_MISMATCH;
    else return setError(c, "bad variant");
  } else return setError(c, "unknown key");
  return true;
}

// Returns true when `cmd` holds a valid command; false with cmd.kind == CMD_ERROR otherwise.
// An empty line yields CMD_NONE and returns true.
inline bool parseCommand(const char* line, Command& cmd) {
  memset(&cmd, 0, sizeof(cmd));
  cmd.kind = CMD_NONE;
  cmd.params = defaultParams(AT_NONE);
  char buf[96];
  size_t n = strlen(line);
  if (n >= sizeof(buf)) return setError(cmd, "line too long");
  memcpy(buf, line, n + 1);
  char* tok[14]; int nt = 0;
  for (char* p = strtok(buf, " \t\r\n"); p; p = strtok(0, " \t\r\n")) {
    if (nt >= 14) return setError(cmd, "too many tokens");
    for (char* q = p; *q; q++) if (!strchr("=", *q)) *q = (char)tolower((unsigned char)*q);
    tok[nt++] = p;
  }
  if (nt == 0) return true;
  const char* verb = tok[0];
  if (!strcmp(verb, "help")) { cmd.kind = CMD_HELP; return true; }
  if (!strcmp(verb, "status")) { cmd.kind = CMD_STATUS; return true; }
  if (!strcmp(verb, "stop") || !strcmp(verb, "normal")) { cmd.kind = CMD_STOP; return true; }
  if (!strcmp(verb, "v")) {
    if (nt != 2 || (strcmp(tok[1], "0") && strcmp(tok[1], "1"))) return setError(cmd, "usage: v 0|1");
    cmd.kind = CMD_VERBOSE; cmd.verbose = tok[1][0] - '0'; return true;
  }
  int first_kv;
  AttackType t;
  if (!strcmp(verb, "attack")) {
    if (nt < 2) return setError(cmd, "usage: attack <type> [k=v]");
    if (!parseAttackType(tok[1], t)) return setError(cmd, "unknown attack type");
    cmd.kind = CMD_ATTACK; cmd.reps = 1; first_kv = 2;
  } else if (!strcmp(verb, "run")) {
    if (nt < 5) return setError(cmd, "usage: run <type> <reps> <on_ms> <off_ms>");
    if (!parseAttackType(tok[1], t)) return setError(cmd, "unknown attack type");
    uint32_t reps, on, off;
    if (!parseUInt(tok[2], 1000, reps) || reps == 0) return setError(cmd, "bad reps (1..1000)");
    if (!parseUInt(tok[3], 600000, on) || on == 0) return setError(cmd, "bad on_ms");
    if (!parseUInt(tok[4], 600000, off)) return setError(cmd, "bad off_ms");
    cmd.kind = CMD_RUN; cmd.reps = (uint16_t)reps; cmd.off_ms = off; first_kv = 5;
    cmd.params = defaultParams(t); cmd.params.dur_ms = on;
  } else {
    return setError(cmd, "unknown command (try: help)");
  }
  if (cmd.kind == CMD_ATTACK) cmd.params = defaultParams(t);
  for (int i = first_kv; i < nt; i++) {
    char* eq = strchr(tok[i], '=');
    if (!eq || eq == tok[i]) return setError(cmd, "expected key=value");
    *eq = 0;
    if (!applyKeyValue(cmd.params, tok[i], eq + 1, cmd)) return false;
  }
  return true;
}

}  // namespace circuit
