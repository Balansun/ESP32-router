#include <gtest/gtest.h>

#include "balansun_history_limits.h"
#include "balansun_pwr_hist_limits.h"

TEST(BalansunHistoryLimits, RetainedWithinEepromRing) {
  EXPECT_GT(kBalansunHistoryDaysRetained, 0);
  EXPECT_LE(kBalansunHistoryDaysRetained, 92);
}

TEST(BalansunPwrHistLimits, RingSizesPositive) {
  EXPECT_GT(kBalansunPwrHist5mnSlots, 0);
  EXPECT_GT(kBalansunPwrHist2sSlots, 0);
  EXPECT_EQ(kBalansunPwrHist5mnWindowHours * 60, kBalansunPwrHist5mnSlots * 5);
}

TEST(BalansunPwrHistLimits, DefaultWindowMatchesRingDepth) {
#if BALANSUN_PWR_HIST_5MN_SLOTS <= 288
  EXPECT_STREQ(kBalansunPwrHistDefaultWindow, "24h");
#else
  EXPECT_STREQ(kBalansunPwrHistDefaultWindow, "48h");
#endif
}

TEST(BalansunPwrHistLimits, HistoryTemperatureSampleKeepsOneDecimal) {
  EXPECT_FLOAT_EQ(balansun_history_temperature_sample(19.04f), 19.0f);
  EXPECT_FLOAT_EQ(balansun_history_temperature_sample(19.06f), 19.1f);
  EXPECT_FLOAT_EQ(balansun_history_temperature_sample(19.1f), 19.1f);
  EXPECT_FLOAT_EQ(balansun_history_temperature_sample(-127.f), 0.f);
}

TEST(BalansunPwrHistLimits, DecimationPeriodAndNewestAnchor) {
  int step = 0;
  int count = 0;
  balansun_pwr_hist_decimate(600, 200, step, count);  // 48 h on WROVER, default 200 points
  EXPECT_EQ(step, 3);
  EXPECT_EQ(count, 200);
  EXPECT_EQ((count - 1) * step * 300, 179100);  // axis span ~49.75 h, not 16.6 h
  balansun_pwr_hist_decimate(300, 200, step, count);  // 10 min of 2 s samples
  EXPECT_EQ(step, 2);
  EXPECT_EQ(count, 150);
  balansun_pwr_hist_decimate(288, 1000, step, count);
  EXPECT_EQ(step, 1);
  EXPECT_EQ(count, 288);
  // The last point is the newest sample (slot before the write index), the first is the oldest kept.
  EXPECT_EQ(balansun_pwr_hist_slot(10, 600, 3, 200, 199), 9);
  EXPECT_EQ(balansun_pwr_hist_slot(10, 600, 3, 200, 0), (10 - 1 - 199 * 3 + 600 * 2) % 600);
  EXPECT_EQ(balansun_pwr_hist_slot(0, 300, 2, 150, 149), 299);
  // "24h" reads the newest 288 slots only.
  balansun_pwr_hist_decimate(kBalansunPwrHist24hSlots, 200, step, count);
  EXPECT_LE((count - 1) * step * 300, 24 * 3600);
}
