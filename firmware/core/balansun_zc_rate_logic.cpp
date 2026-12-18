#include "balansun_zc_rate_logic.h"

void balansun_zc_rate_prime(BalansunZcRateWindow &w, uint32_t in, uint32_t raw, uint32_t now_ms) {
  w.prev_in = in;
  w.prev_raw = raw;
  w.prev_ms = now_ms;
  w.primed = true;
}

static uint32_t scale_per_sec(uint32_t delta, uint32_t elapsed_ms) {
  const uint64_t scaled = (static_cast<uint64_t>(delta) * 1000u + elapsed_ms / 2u) / elapsed_ms;
  return scaled > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(scaled);
}

bool balansun_zc_rate_sample(BalansunZcRateWindow &w, uint32_t in, uint32_t raw, uint32_t now_ms,
                             uint32_t *in_per_s, uint32_t *raw_per_s) {
  if (in_per_s) *in_per_s = 0;
  if (raw_per_s) *raw_per_s = 0;
  if (!w.primed) {
    balansun_zc_rate_prime(w, in, raw, now_ms);
    return false;
  }
  const uint32_t elapsed = now_ms - w.prev_ms;
  if (elapsed == 0) {
    return false;
  }
  // Unsigned subtraction is wrap-safe for the monotonic counters and millis().
  const uint32_t d_in = in - w.prev_in;
  const uint32_t d_raw = raw - w.prev_raw;
  balansun_zc_rate_prime(w, in, raw, now_ms);
  if (in_per_s) *in_per_s = scale_per_sec(d_in, elapsed);
  if (raw_per_s) *raw_per_s = scale_per_sec(d_raw, elapsed);
  return true;
}

BalansunZcHealth balansun_zc_classify(uint32_t in_per_s, uint32_t raw_per_s) {
  if (raw_per_s > kBalansunZcRawStormPerSec) {
    return BalansunZcHealth::Storm;
  }
  return in_per_s >= kBalansunZcMinEdgesPerSec ? BalansunZcHealth::Ok : BalansunZcHealth::Missing;
}

bool balansun_zc_self_test_band_ok(uint32_t edges_per_sec, uint32_t mains_hz) {
  const uint32_t expect = (mains_hz >= 55) ? 110u : 90u;
  const uint32_t tol = (mains_hz >= 55) ? 25u : 20u;
  return edges_per_sec >= expect - tol && edges_per_sec <= expect + tol + 40u;
}
