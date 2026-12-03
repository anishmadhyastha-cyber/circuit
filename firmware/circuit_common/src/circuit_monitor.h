// Receive-side monitor for ESP32 #2, the "protected ECU" (C++11, no Arduino dependency).
// Classifies every received frame against the expected stream table, tracks timeouts and the
// values the ECU would act on. It makes no security decision; it only reports what arrived.
#pragma once
#include "circuit_j1939.h"

namespace circuit {

struct MonEvent {
  enum Kind { NONE = 0, TIMEOUT, RECOVER, UNEXPECTED } kind;
  int idx;           // stream index, -1 for UNEXPECTED
  uint32_t pgn;
  uint8_t sa;
  uint8_t prio;
  uint64_t gap_us;   // TIMEOUT: silence so far; RECOVER: total silence
};

class StreamMonitor {
 public:
  StreamMonitor() { reset(0); }
  void reset(uint64_t now_us) {
    for (int i = 0; i < kNumStreams; i++) {
      count_[i] = 0; last_us_[i] = now_us; timedOut_[i] = false; timeouts_[i] = 0;
      minGap_[i] = 0xFFFFFFFFu; maxGap_[i] = 0; seen_[i] = false;
    }
    unexpected_ = 0; sig_ = zeroSignals(); total_ = 0; malformed_ = 0;
  }

  // Feed one received 29-bit frame. Returns true if `ev` was filled.
  bool onFrame(uint64_t now_us, const Frame& f, MonEvent& ev) {
    total_++;
    IdFields id = parseId(f.id);
    int idx = -1;
    for (int i = 0; i < kNumStreams; i++) if (kStreams[i].pgn == id.pgn && kStreams[i].sa == id.sa) { idx = i; break; }
    if (idx < 0) {
      unexpected_++;
      ev.kind = MonEvent::UNEXPECTED; ev.idx = -1; ev.pgn = id.pgn; ev.sa = id.sa; ev.prio = id.prio; ev.gap_us = 0;
      return true;
    }
    if (f.len != 8) { malformed_++; return false; }
    Signals tmp = sig_;
    if (decodeByPgn(id.pgn, f, tmp)) sig_ = tmp;
    uint64_t gap = now_us - last_us_[idx];
    if (seen_[idx]) {
      uint32_t g = gap > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)gap;
      if (g < minGap_[idx]) minGap_[idx] = g;
      if (g > maxGap_[idx]) maxGap_[idx] = g;
    }
    seen_[idx] = true;
    count_[idx]++;
    last_us_[idx] = now_us;
    if (timedOut_[idx]) {
      timedOut_[idx] = false;
      ev.kind = MonEvent::RECOVER; ev.idx = idx; ev.pgn = id.pgn; ev.sa = id.sa; ev.prio = id.prio; ev.gap_us = gap;
      return true;
    }
    return false;
  }

  // Call regularly. Returns true (repeatedly) while there are new timeouts to report.
  bool tick(uint64_t now_us, MonEvent& ev) {
    for (int i = 0; i < kNumStreams; i++) {
      if (timedOut_[i]) continue;
      uint64_t limit = 3ull * kStreams[i].period_us;
      if (limit < 100000ull) limit = 100000ull;
      if (now_us > last_us_[i] && now_us - last_us_[i] > limit) {
        timedOut_[i] = true; timeouts_[i]++;
        ev.kind = MonEvent::TIMEOUT; ev.idx = i; ev.pgn = kStreams[i].pgn; ev.sa = kStreams[i].sa;
        ev.prio = kStreams[i].prio; ev.gap_us = now_us - last_us_[i];
        return true;
      }
    }
    return false;
  }

  const Signals& signals() const { return sig_; }
  uint32_t count(int i) const { return count_[i]; }
  uint32_t timeouts(int i) const { return timeouts_[i]; }
  bool timedOut(int i) const { return timedOut_[i]; }
  uint32_t minGapUs(int i) const { return seen_[i] && count_[i] > 1 ? minGap_[i] : 0; }
  uint32_t maxGapUs(int i) const { return maxGap_[i]; }
  uint32_t unexpected() const { return unexpected_; }
  uint32_t malformed() const { return malformed_; }
  uint32_t total() const { return total_; }
  void clearGapStats() { for (int i = 0; i < kNumStreams; i++) { minGap_[i] = 0xFFFFFFFFu; maxGap_[i] = 0; } }

 private:
  uint32_t count_[kNumStreams], timeouts_[kNumStreams], minGap_[kNumStreams], maxGap_[kNumStreams];
  uint64_t last_us_[kNumStreams];
  bool timedOut_[kNumStreams], seen_[kNumStreams];
  uint32_t unexpected_, total_, malformed_;
  Signals sig_;
};

}  // namespace circuit
