// CIRCUIT gateway rule engine, quarantine table, and 500 ms window aggregator (C++11, no Arduino dependency).
// Uses the single shared stream table `kStreams` and `isGatewayAllowlisted()` from circuit_j1939.h.
// Policy:
//   - BLOCK: R01 malformed, R02 allowlist violations, R03 rate excess, R04 address-claim conflicts,
//            R05 out-of-range values, R07 quarantined (PGN, SA).
//   - FLAG (forward + log, NEVER block): R06 replay suspicion (byte-identical EEC1 repetitions).
#pragma once
#include "circuit_j1939.h"

namespace circuit {

enum GwDecision {
  GW_ALLOW = 0,
  GW_FLAG  = 1,
  GW_BLOCK = 2
};

enum GwRule {
  RULE_NONE           = 0,
  RULE_R01_MALFORMED  = 1,
  RULE_R02_ALLOWLIST  = 2,
  RULE_R03_RATE       = 3,
  RULE_R04_ADDR_CLAIM = 4,
  RULE_R05_RANGE      = 5,
  RULE_R06_REPLAY     = 6,
  RULE_R07_QUARANTINE = 7
};

inline const char* decisionName(GwDecision d) {
  switch (d) {
    case GW_ALLOW: return "ALLOW";
    case GW_FLAG:  return "FLAG";
    case GW_BLOCK: return "BLOCK";
    default:       return "UNKNOWN";
  }
}

inline const char* ruleName(GwRule r) {
  switch (r) {
    case RULE_NONE:           return "NONE";
    case RULE_R01_MALFORMED:  return "R01";
    case RULE_R02_ALLOWLIST:  return "R02";
    case RULE_R03_RATE:       return "R03";
    case RULE_R04_ADDR_CLAIM: return "R04";
    case RULE_R05_RANGE:      return "R05";
    case RULE_R06_REPLAY:     return "R06";
    case RULE_R07_QUARANTINE: return "R07";
    default:                  return "R00";
  }
}

struct GwResult {
  GwDecision decision;
  GwRule rule;
  uint32_t pgn;
  uint8_t sa;
  uint8_t prio;
  int stream_idx;   // 0..kNumStreams-1, or -1 for non-stream (e.g. 60928 / unlisted)
  float value;      // decoded primary signal when applicable
  bool has_value;
};

struct GwWindowSummary {
  uint32_t seq;
  uint64_t start_us;
  uint64_t end_us;
  uint32_t rx_total;
  uint32_t allowed;
  uint32_t flagged;
  uint32_t blocked;
  uint32_t rule_counts[8];         // indexed by GwRule (0..7)
  uint32_t stream_rx[kNumStreams];
  uint32_t stream_fwd[kNumStreams];
  uint32_t stream_blk[kNumStreams];

  // Signal aggregates for ML feature extraction
  uint32_t eec1_n, eec2_n, ccvs_n, etc2_n, et1_n;
  float rpm_sum, rpm_min, rpm_max, rpm_first, rpm_last;
  float speed_sum, speed_min, speed_max, speed_first, speed_last;
  float pedal_sum, pedal_last;
  float coolant_sum, coolant_last;
  float gear_sum;
  int gear_last;
};

class GatewayEngine {
 public:
  static const int kMaxQuarantine = 16;
  static const int kMaxClaims = 16;
  static const uint32_t kReplayRepeatThreshold = 5;   // > 5 identical consecutive EEC1 payloads => FLAG

  GatewayEngine() { reset(0); }

  void reset(uint64_t now_us) {
    win_start_us_ = now_us;
    win_seq_ = 0;
    for (int i = 0; i < kNumStreams; i++) {
      // Token bucket: 1 token = 2*period_us, refill = 3*dt_us (1.5x nominal rate), burst cap = 3 tokens.
      uint64_t unit = 2ull * (uint64_t)kStreams[i].period_us;
      tokens_[i] = 3ull * unit;
      last_refill_us_[i] = now_us;
    }
    for (int i = 0; i < kMaxQuarantine; i++) quar_[i].active = false;
    for (int i = 0; i < kMaxClaims; i++) claims_[i].active = false;
    eec1_repeat_ = 0;
    have_last_eec1_ = false;
    memset(last_eec1_data_, 0, sizeof(last_eec1_data_));
    clearWindow();
    total_rx_ = total_allow_ = total_flag_ = total_block_ = 0;
  }

  // Quarantine a (pgn, sa) pair for `duration_ms` (0 = indefinite until manual release).
  bool addQuarantine(uint32_t pgn, uint8_t sa, uint32_t duration_ms, uint64_t now_us) {
    expireQuarantines(now_us);
    int free_idx = -1;
    for (int i = 0; i < kMaxQuarantine; i++) {
      if (quar_[i].active && quar_[i].pgn == pgn && quar_[i].sa == sa) {
        quar_[i].expires_us = duration_ms ? (now_us + (uint64_t)duration_ms * 1000ull) : 0ull;
        return true;
      }
      if (!quar_[i].active && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) return false;
    quar_[free_idx].active = true;
    quar_[free_idx].pgn = pgn;
    quar_[free_idx].sa = sa;
    quar_[free_idx].expires_us = duration_ms ? (now_us + (uint64_t)duration_ms * 1000ull) : 0ull;
    return true;
  }

  bool releaseQuarantine(uint32_t pgn, uint8_t sa) {
    bool found = false;
    for (int i = 0; i < kMaxQuarantine; i++) {
      if (quar_[i].active && quar_[i].pgn == pgn && quar_[i].sa == sa) {
        quar_[i].active = false;
        found = true;
      }
    }
    return found;
  }

  bool isQuarantined(uint32_t pgn, uint8_t sa, uint64_t now_us) {
    expireQuarantines(now_us);
    for (int i = 0; i < kMaxQuarantine; i++) {
      if (quar_[i].active && quar_[i].pgn == pgn && quar_[i].sa == sa) return true;
    }
    return false;
  }

  int activeQuarantineCount(uint64_t now_us) {
    expireQuarantines(now_us);
    int c = 0;
    for (int i = 0; i < kMaxQuarantine; i++) if (quar_[i].active) c++;
    return c;
  }

  // Evaluate one frame received from Bus A.
  GwResult processFrame(uint64_t now_us, bool is_extended, const Frame& f) {
    GwResult res;
    res.decision = GW_BLOCK;
    res.rule = RULE_R01_MALFORMED;
    res.pgn = 0;
    res.sa = 0;
    res.prio = 0;
    res.stream_idx = -1;
    res.value = 0.0f;
    res.has_value = false;

    total_rx_++;
    win_.rx_total++;

    // R01: Malformed or unsupported frame (standard 11-bit, DLC != 8, or reserved SA 0xFE/0xFF).
    if (!is_extended || f.len != 8) {
      return finish(res, GW_BLOCK, RULE_R01_MALFORMED, -1);
    }

    IdFields id = parseId(f.id);
    res.pgn = id.pgn;
    res.sa = id.sa;
    res.prio = id.prio;

    if (!isValidSourceAddress(id.sa)) {
      return finish(res, GW_BLOCK, RULE_R01_MALFORMED, -1);
    }

    // R02: (PGN, SA) allowlist (shared kStreams + PGN 60928 Address Claim).
    if (!isGatewayAllowlisted(id.pgn, id.sa)) {
      return finish(res, GW_BLOCK, RULE_R02_ALLOWLIST, -1);
    }

    int idx = findStreamIndex(id.pgn, id.sa);
    res.stream_idx = idx;
    if (idx >= 0) win_.stream_rx[idx]++;

    // R07: Active quarantine list.
    if (isQuarantined(id.pgn, id.sa, now_us)) {
      return finish(res, GW_BLOCK, RULE_R07_QUARANTINE, idx);
    }

    // R04: Address-claim conflict (PGN 60928: same SA claimed with a different 64-bit NAME).
    if (id.pgn == PGN_ADDR_CLAIM) {
      if (!checkAddressClaim(id.sa, f.data)) {
        return finish(res, GW_BLOCK, RULE_R04_ADDR_CLAIM, idx);
      }
      return finish(res, GW_ALLOW, RULE_NONE, idx);
    }

    // R03: Per-stream rate limit (1.5x nominal rate, burst of 3).
    if (idx >= 0 && !consumeRateToken(idx, now_us)) {
      return finish(res, GW_BLOCK, RULE_R03_RATE, idx);
    }

    // R05: Decoded signal plausibility bounds.
    Signals decoded = zeroSignals();
    if (!decodeByPgn(id.pgn, f, decoded) || !checkBounds(id.pgn, decoded, res.value)) {
      return finish(res, GW_BLOCK, RULE_R05_RANGE, idx);
    }
    res.has_value = true;
    recordSignalSample(id.pgn, decoded);

    // R06: Replay suspicion on fast-varying EEC1 stream (FLAG ONLY — never blocked).
    if (id.pgn == PGN_EEC1) {
      if (have_last_eec1_ && memcmp(f.data, last_eec1_data_, 8) == 0) {
        eec1_repeat_++;
      } else {
        memcpy(last_eec1_data_, f.data, 8);
        have_last_eec1_ = true;
        eec1_repeat_ = 1;
      }
      if (eec1_repeat_ > kReplayRepeatThreshold) {
        return finish(res, GW_FLAG, RULE_R06_REPLAY, idx);
      }
    }

    return finish(res, GW_ALLOW, RULE_NONE, idx);
  }

  // Returns true and fills `out` once `window_ms` has elapsed since the current window started.
  bool pollWindow(uint64_t now_us, uint32_t window_ms, GwWindowSummary& out) {
    uint64_t dur_us = (uint64_t)window_ms * 1000ull;
    if (now_us < win_start_us_ || (now_us - win_start_us_) < dur_us) return false;
    win_.seq = ++win_seq_;
    win_.start_us = win_start_us_;
    win_.end_us = now_us;
    out = win_;
    win_start_us_ = now_us;
    clearWindow();
    return true;
  }

  uint32_t totalRx() const { return total_rx_; }
  uint32_t totalAllow() const { return total_allow_; }
  uint32_t totalFlag() const { return total_flag_; }
  uint32_t totalBlock() const { return total_block_; }

 private:
  struct QuarantineEntry {
    bool active;
    uint32_t pgn;
    uint8_t sa;
    uint64_t expires_us;  // 0 = no auto-expiry
  };

  struct ClaimEntry {
    bool active;
    uint8_t sa;
    uint8_t name[8];
  };

  static bool isValidSourceAddress(uint8_t sa) {
    return sa != 0xFEu && sa != 0xFFu;
  }

  static int findStreamIndex(uint32_t pgn, uint8_t sa) {
    for (int i = 0; i < kNumStreams; i++) {
      if (kStreams[i].pgn == pgn && kStreams[i].sa == sa) return i;
    }
    return -1;
  }

  void expireQuarantines(uint64_t now_us) {
    for (int i = 0; i < kMaxQuarantine; i++) {
      if (quar_[i].active && quar_[i].expires_us != 0ull && now_us >= quar_[i].expires_us) {
        quar_[i].active = false;
      }
    }
  }

  bool checkAddressClaim(uint8_t sa, const uint8_t name[8]) {
    int free_idx = -1;
    for (int i = 0; i < kMaxClaims; i++) {
      if (claims_[i].active && claims_[i].sa == sa) {
        return memcmp(claims_[i].name, name, 8) == 0;
      }
      if (!claims_[i].active && free_idx < 0) free_idx = i;
    }
    if (free_idx >= 0) {
      claims_[free_idx].active = true;
      claims_[free_idx].sa = sa;
      memcpy(claims_[free_idx].name, name, 8);
    }
    return true;
  }

  bool consumeRateToken(int idx, uint64_t now_us) {
    uint64_t unit = 2ull * (uint64_t)kStreams[idx].period_us;
    uint64_t cap = 3ull * unit;
    if (now_us > last_refill_us_[idx]) {
      uint64_t dt = now_us - last_refill_us_[idx];
      // Prevent uint64 overflow on very large idle gaps.
      uint64_t add = (dt > (cap / 3ull)) ? cap : (3ull * dt);
      tokens_[idx] += add;
      if (tokens_[idx] > cap) tokens_[idx] = cap;
      last_refill_us_[idx] = now_us;
    }
    if (tokens_[idx] < unit) return false;
    tokens_[idx] -= unit;
    return true;
  }

  static bool checkBounds(uint32_t pgn, const Signals& s, float& out_val) {
    switch (pgn) {
      case PGN_EEC1:
        out_val = s.rpm;
        return s.rpm >= 0.0f && s.rpm <= 3500.0f;
      case PGN_EEC2:
        out_val = s.pedal_pct;
        return s.pedal_pct >= 0.0f && s.pedal_pct <= 100.0f;
      case PGN_CCVS:
        out_val = s.speed_kmh;
        return s.speed_kmh >= 0.0f && s.speed_kmh <= 120.0f;
      case PGN_ETC2:
        out_val = (float)s.gear;
        return s.gear >= 0 && s.gear <= 8;
      case PGN_ET1:
        out_val = s.coolant_c;
        return s.coolant_c >= 20.0f && s.coolant_c <= 110.0f;
      default:
        out_val = 0.0f;
        return false;
    }
  }

  void recordSignalSample(uint32_t pgn, const Signals& s) {
    switch (pgn) {
      case PGN_EEC1:
        if (win_.eec1_n == 0) {
          win_.rpm_min = win_.rpm_max = win_.rpm_first = s.rpm;
        } else {
          if (s.rpm < win_.rpm_min) win_.rpm_min = s.rpm;
          if (s.rpm > win_.rpm_max) win_.rpm_max = s.rpm;
        }
        win_.rpm_sum += s.rpm;
        win_.rpm_last = s.rpm;
        win_.eec1_n++;
        break;
      case PGN_EEC2:
        win_.pedal_sum += s.pedal_pct;
        win_.pedal_last = s.pedal_pct;
        win_.eec2_n++;
        break;
      case PGN_CCVS:
        if (win_.ccvs_n == 0) {
          win_.speed_min = win_.speed_max = win_.speed_first = s.speed_kmh;
        } else {
          if (s.speed_kmh < win_.speed_min) win_.speed_min = s.speed_kmh;
          if (s.speed_kmh > win_.speed_max) win_.speed_max = s.speed_kmh;
        }
        win_.speed_sum += s.speed_kmh;
        win_.speed_last = s.speed_kmh;
        win_.ccvs_n++;
        break;
      case PGN_ETC2:
        win_.gear_sum += (float)s.gear;
        win_.gear_last = s.gear;
        win_.etc2_n++;
        break;
      case PGN_ET1:
        win_.coolant_sum += s.coolant_c;
        win_.coolant_last = s.coolant_c;
        win_.et1_n++;
        break;
      default:
        break;
    }
  }

  GwResult finish(GwResult& res, GwDecision d, GwRule r, int idx) {
    res.decision = d;
    res.rule = r;
    if (d == GW_ALLOW) {
      total_allow_++;
      win_.allowed++;
      if (idx >= 0) win_.stream_fwd[idx]++;
    } else if (d == GW_FLAG) {
      total_flag_++;
      win_.flagged++;
      win_.rule_counts[(int)r]++;
      if (idx >= 0) win_.stream_fwd[idx]++;
    } else {
      total_block_++;
      win_.blocked++;
      win_.rule_counts[(int)r]++;
      if (idx >= 0) win_.stream_blk[idx]++;
    }
    return res;
  }

  void clearWindow() {
    memset(&win_, 0, sizeof(win_));
  }

  uint64_t tokens_[kNumStreams];
  uint64_t last_refill_us_[kNumStreams];
  QuarantineEntry quar_[kMaxQuarantine];
  ClaimEntry claims_[kMaxClaims];
  uint8_t last_eec1_data_[8];
  bool have_last_eec1_;
  uint32_t eec1_repeat_;
  uint64_t win_start_us_;
  uint32_t win_seq_;
  GwWindowSummary win_;
  uint32_t total_rx_, total_allow_, total_flag_, total_block_;
};

}  // namespace circuit
