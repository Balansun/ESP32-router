#pragma once

/*
 * balansun_energy_counter_logic.h — keep a meter's cumulative Wh monotonic for HA (total_increasing)
 * and for the J0 day anchors. Host-testable, no Arduino deps.
 *
 * Raw readings that step backwards or jump implausibly are held until the same trend is seen on
 * kConfirmFrames consecutive frames; a confirmed step is absorbed into `offset_wh` so the published
 * value continues from where it was (no fake reset, no fake spike).
 */

#include <cstdint>

struct BalansunEnergyCounter {
  long offset_wh = 0;     // published = raw + offset
  long last_raw_wh = 0;   // last accepted raw value
  long published_wh = 0;  // last published (monotonic) value
  long pending_raw_wh = 0;
  uint8_t pending = 0;
  bool init = false;
  uint32_t held_frames = 0;
  uint32_t rebases = 0;
};

constexpr long kEnergyCounterBackTolWh = 2;      // tiny jitter tolerated without holding
constexpr long kEnergyCounterMaxStepWh = 500;    // max plausible rise between two frames (~1 s apart)
constexpr long kEnergyCounterMaxPowerW = 15000;  // plausible ceiling used to scale the step with elapsed time
constexpr uint8_t kEnergyCounterConfirmFrames = 3;

/** Seed from persisted state at boot (published value survives JSY or ESP restarts). */
inline void balansun_energy_counter_seed(BalansunEnergyCounter &c, long offset_wh, long published_wh) {
  c = BalansunEnergyCounter{};
  c.offset_wh = offset_wh;
  c.published_wh = published_wh > 0 ? published_wh : 0;
}

/** Max plausible rise for a gap of dt_ms since the previous valid frame. */
inline long balansun_energy_counter_max_step_wh(unsigned long dt_ms) {
  return kEnergyCounterMaxStepWh +
         static_cast<long>(static_cast<double>(dt_ms) * kEnergyCounterMaxPowerW / 3600000.0);
}

/**
 * Feed one raw reading; returns the monotonic published value. Sets *rebased when offset moved.
 * dt_ms = time since the previous valid frame (a long gap allows a proportionally larger rise).
 */
inline long balansun_energy_counter_update(BalansunEnergyCounter &c, long raw_wh, bool *rebased = nullptr,
                                           unsigned long dt_ms = 0) {
  if (rebased) *rebased = false;
  if (raw_wh < 0) {
    c.held_frames++;
    return c.published_wh;
  }
  if (!c.init) {
    c.init = true;
    c.last_raw_wh = raw_wh;
    const long candidate = raw_wh + c.offset_wh;
    // Boot: if the meter restarted (or offset was lost) while we were off, continue from persisted value.
    // Only downward: a higher meter (JSY swap, restore) is real energy and is accepted as is.
    if (c.published_wh > 0 && candidate < c.published_wh - kEnergyCounterBackTolWh) {
      c.offset_wh = c.published_wh - raw_wh;
      c.rebases++;
      if (rebased) *rebased = true;
    } else if (candidate > c.published_wh) {
      c.published_wh = candidate;
    }
    return c.published_wh;
  }
  const long max_step = balansun_energy_counter_max_step_wh(dt_ms);
  const long delta = raw_wh - c.last_raw_wh;
  if (delta >= -kEnergyCounterBackTolWh && delta <= max_step) {
    c.pending = 0;
    if (delta > 0) c.last_raw_wh = raw_wh;
    const long candidate = c.last_raw_wh + c.offset_wh;
    if (candidate > c.published_wh) c.published_wh = candidate;
    return c.published_wh;
  }
  // Anomaly: hold, unless the new level is confirmed by consecutive consistent frames.
  c.held_frames++;
  const long pdelta = raw_wh - c.pending_raw_wh;
  if (c.pending > 0 && pdelta >= -kEnergyCounterBackTolWh && pdelta <= kEnergyCounterMaxStepWh) {
    c.pending++;
  } else {
    c.pending = 1;
  }
  c.pending_raw_wh = raw_wh;
  if (c.pending >= kEnergyCounterConfirmFrames) {
    c.pending = 0;
    c.last_raw_wh = raw_wh;
    c.offset_wh = c.published_wh - raw_wh;
    c.rebases++;
    if (rebased) *rebased = true;
  }
  return c.published_wh;
}

constexpr unsigned long kEnergyIntegrateMaxDtMs = 5000;

/** Add power × dt to acc (Wh). Gaps longer than kEnergyIntegrateMaxDtMs are skipped (missed polls). */
inline void balansun_energy_integrate_wh(double &acc_wh, int power_w, unsigned long dt_ms) {
  if (power_w <= 0 || dt_ms == 0 || dt_ms > kEnergyIntegrateMaxDtMs) return;
  acc_wh += static_cast<double>(power_w) * static_cast<double>(dt_ms) / 3600000.0;
}

/**
 * Day Wh to publish: the register-based day value, unless it disagrees with the power-integrated
 * value by more than 10 % + 50 Wh — then the larger one (a stuck/reset register reads low, and so
 * does an integration that missed frames).
 */
inline long balansun_energy_day_select_wh(long register_day_wh, double integrated_day_wh) {
  const long integ = static_cast<long>(integrated_day_wh);
  long diff = register_day_wh - integ;
  if (diff < 0) diff = -diff;
  const long tol = 50 + integ / 10;
  if (diff <= tol) return register_day_wh;
  return integ > register_day_wh ? integ : register_day_wh;
}

/** Today's published value never decreases within a day (switching register <-> integration). */
inline long balansun_energy_day_monotonic_wh(long prev_day_wh, long register_day_wh, double integrated_day_wh) {
  const long sel = balansun_energy_day_select_wh(register_day_wh, integrated_day_wh);
  return sel > prev_day_wh ? sel : prev_day_wh;
}
