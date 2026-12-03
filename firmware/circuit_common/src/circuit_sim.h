// Deterministic drive-cycle model and the periodic transmit scheduler (C++11, no Arduino dependency).
// Lab model only: it is not a validated vehicle model.
#pragma once
#include "circuit_j1939.h"

namespace circuit {

static const float kIdleRpm = 750.0f;

class DriveCycle {
 public:
  explicit DriveCycle(uint32_t seed = 1) { reset(seed); }

  void reset(uint32_t seed) {
    rng_ = seed ? seed : 1u;
    t_ms_ = 0; speed_ = 0; prev_speed_ = 0; gear_ = 0; coolant_ = 60.0f; pedal_ = 0;
    s_ = zeroSignals();
    s_.rpm = kIdleRpm; s_.coolant_c = coolant_;
  }

  // Advance the model by dt_ms (use a fixed step such as 10 ms).
  void step(uint32_t dt_ms) {
    if (dt_ms == 0) return;
    t_ms_ += dt_ms;
    // Phase table: {target speed km/h, duration ms}. The speed ramps linearly from the previous target.
    static const float kTarget[7] = {0, 50, 50, 80, 80, 0, 0};
    static const uint32_t kDur[7] = {5000, 15000, 10000, 10000, 5000, 15000, 5000};
    uint32_t t = t_ms_ % kCycleMs;
    uint32_t start = 0;
    int idx = 0;
    for (; idx < 6; idx++) { if (t < start + kDur[idx]) break; start += kDur[idx]; }
    float from = (idx == 0) ? kTarget[6] : kTarget[idx - 1];
    float frac = (float)(t - start) / (float)kDur[idx];
    speed_ = from + (kTarget[idx] - from) * frac;
    float accel = (speed_ - prev_speed_) * 1000.0f / (float)dt_ms;   // km/h per s
    prev_speed_ = speed_;

    // Gear with hysteresis (7 forward gears are enough for this cycle).
    static const float kUp[8] = {0, 10, 20, 32, 45, 60, 75, 90};     // kUp[g] = speed at which g shifts to g+1
    if (speed_ < 1.0f) gear_ = 0;
    else {
      if (gear_ == 0) gear_ = 1;
      while (gear_ < 7 && speed_ > kUp[gear_]) gear_++;
      while (gear_ > 1 && speed_ < kUp[gear_ - 1] * 0.8f) gear_--;
    }

    float rpm = kIdleRpm;
    if (gear_ > 0) { float r = speed_ * (1800.0f / kUp[gear_]); if (r > rpm) rpm = r; }
    rpm += noise(8.0f);

    float pedalTarget = clampf(8.0f + 6.0f * accel + speed_ * 0.15f, 0.0f, 100.0f);
    if (speed_ < 1.0f && accel <= 0) pedalTarget = 0;
    pedal_ += (pedalTarget - pedal_) * 0.2f;
    float load = clampf(pedal_ * 0.8f + speed_ * 0.1f, 0.0f, 100.0f);
    float tgt = 85.0f + load * 0.05f;
    coolant_ += (tgt - coolant_) * (float)dt_ms / 120000.0f;

    s_.rpm = rpm; s_.speed_kmh = speed_; s_.gear = gear_; s_.pedal_pct = pedal_;
    s_.load_pct = load; s_.torque_pct = clampf(load, 0.0f, 100.0f); s_.coolant_c = coolant_;
    s_.idle = (speed_ < 1.0f && pedal_ < 1.0f);
  }

  const Signals& signals() const { return s_; }
  static const uint32_t kCycleMs = 65000;

 private:
  float noise(float amp) {  // xorshift32, deterministic
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return ((float)(rng_ & 0xFFFF) / 32768.0f - 1.0f) * amp;
  }
  uint32_t rng_;
  uint32_t t_ms_;
  float speed_, prev_speed_, coolant_, pedal_;
  int gear_;
  Signals s_;
};

// Periodic transmitter for the legitimate streams. poll() yields at most one frame per call.
class LegitScheduler {
 public:
  LegitScheduler() { init(0); }
  void init(uint64_t now_us) {
    for (int i = 0; i < kNumStreams; i++) { next_[i] = now_us + (uint64_t)i * 1000u; sent_[i] = 0; }
    last_ = -1;
  }
  // Returns true and fills `out` when a stream is due. A stream that is late by more than 5 periods
  // skips the missed slots instead of bursting.
  bool poll(uint64_t now_us, const Signals& s, Frame& out) {
    for (int i = 0; i < kNumStreams; i++) {
      if (now_us < next_[i]) continue;
      const StreamDef& d = kStreams[i];
      buildByPgn(d.pgn, s, d.sa, d.prio, out);
      next_[i] += d.period_us;
      if (now_us > next_[i] + 5ull * d.period_us) next_[i] = now_us + d.period_us;
      sent_[i]++;
      last_ = i;
      return true;
    }
    return false;
  }
  int lastIndex() const { return last_; }
  uint32_t sent(int i) const { return sent_[i]; }

 private:
  uint64_t next_[kNumStreams];
  uint32_t sent_[kNumStreams];
  int last_;
};

}  // namespace circuit
