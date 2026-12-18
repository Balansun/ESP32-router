#pragma once

/*
 * balansun_zc_rate_logic.h — Zero-cross edge rate from monotonic ISR counters (host-testable).
 *
 * The ZC ISR only increments its counters; every reader keeps its own window and takes a
 * wrap-safe delta, so readers never steal counts from each other.
 */

#include <cstdint>

/** Minimum debounced edges per second to call zero-cross present (50/60 Hz gives ~100/120). */
constexpr uint32_t kBalansunZcMinEdgesPerSec = 20;
/** Raw (undebounced) edges per second above which the input is treated as an IRQ storm. */
constexpr uint32_t kBalansunZcRawStormPerSec = 2000;

struct BalansunZcRateWindow {
  uint32_t prev_in = 0;
  uint32_t prev_raw = 0;
  uint32_t prev_ms = 0;
  bool primed = false;
};

enum class BalansunZcHealth : uint8_t { Missing = 0, Ok, Storm };

/** Re-arm the window at the current counter values (no rate produced). */
void balansun_zc_rate_prime(BalansunZcRateWindow &w, uint32_t in, uint32_t raw, uint32_t now_ms);

/**
 * Take a sample: per-second rates since the previous sample, scaled to the real window length.
 * Returns false (rates left at 0) on the priming sample or a zero-length window.
 */
bool balansun_zc_rate_sample(BalansunZcRateWindow &w, uint32_t in, uint32_t raw, uint32_t now_ms,
                             uint32_t *in_per_s, uint32_t *raw_per_s);

BalansunZcHealth balansun_zc_classify(uint32_t in_per_s, uint32_t raw_per_s);

/** Self-test acceptance band for debounced edges per second at the given mains frequency. */
bool balansun_zc_self_test_band_ok(uint32_t edges_per_sec, uint32_t mains_hz);
