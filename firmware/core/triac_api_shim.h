#pragma once
#include <Arduino.h>

/** Snapshot of the monotonic ZC counters (never reset); take deltas with balansun_zc_rate_logic. */
void TriacReadCounters(uint32_t &inDeglitch, uint32_t &raw);
int TriacGetOpenPercent();
