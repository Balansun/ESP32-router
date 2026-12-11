#pragma once

#include <cmath>

/*
 * balansun_pwr_hist_limits.h — RAM power history ring sizes (compile-time).
 * wroom32: 288×5min (24h) + 150×2s (5min). wrover/s3: 600 + 300 (48h / 10min).
 */

#ifndef BALANSUN_PWR_HIST_5MN_SLOTS
#define BALANSUN_PWR_HIST_5MN_SLOTS 600
#endif

#ifndef BALANSUN_PWR_HIST_2S_SLOTS
#define BALANSUN_PWR_HIST_2S_SLOTS 300
#endif

constexpr int kBalansunPwrHist5mnSlots = BALANSUN_PWR_HIST_5MN_SLOTS;
constexpr int kBalansunPwrHist2sSlots = BALANSUN_PWR_HIST_2S_SLOTS;

/** API window label for GET /history/power (matches ring depth). */
constexpr int kBalansunPwrHist5mnWindowHours = (BALANSUN_PWR_HIST_5MN_SLOTS * 5) / 60;

#if BALANSUN_PWR_HIST_5MN_SLOTS <= 288
inline constexpr const char kBalansunPwrHistDefaultWindow[] = "24h";
#else
inline constexpr const char kBalansunPwrHistDefaultWindow[] = "48h";
#endif

/** 5-min slots in a "24h" window (the whole ring on 24 h builds). */
constexpr int kBalansunPwrHist24hSlots = kBalansunPwrHist5mnSlots < 288 ? kBalansunPwrHist5mnSlots : 288;

/**
 * Decimates the `span` newest samples of a ring into at most max_points points `step` slots apart,
 * the last one on the newest sample; the API reports sample_period_s as base period × step.
 */
inline void balansun_pwr_hist_decimate(int span, int max_points, int &step, int &count) {
  if (span < 1) span = 1;
  if (max_points < 1) max_points = 1;
  step = (span + max_points - 1) / max_points;
  if (step < 1) step = 1;
  count = (span - 1) / step + 1;
}

/** Ring slot of decimated point k (0 = oldest, count-1 = newest); next_write is the ring's write index. */
inline int balansun_pwr_hist_slot(int next_write, int ring, int step, int count, int k) {
  const int back = (count - 1 - k) * step;
  return ((next_write - 1 - back) % ring + ring) % ring;
}

/** Quantize live probe °C to one decimal for power-history rings (0 = no sample). */
inline float balansun_history_temperature_sample(float t) {
  if (t <= -100.f) return 0.f;
  return roundf(t * 10.f) / 10.f;
}
