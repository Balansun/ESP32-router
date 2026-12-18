#include <gtest/gtest.h>

#include "balansun_zc_rate_logic.h"

TEST(BalansunZcRate, FirstSampleOnlyPrimes) {
  BalansunZcRateWindow w;
  uint32_t in = 7, raw = 7;
  EXPECT_FALSE(balansun_zc_rate_sample(w, 500, 500, 1000, &in, &raw));
  EXPECT_EQ(in, 0u);
  EXPECT_EQ(raw, 0u);
  EXPECT_TRUE(w.primed);
}

TEST(BalansunZcRate, FiftyHzOverOneSecond) {
  BalansunZcRateWindow w;
  balansun_zc_rate_prime(w, 1000, 1010, 5000);
  uint32_t in = 0, raw = 0;
  EXPECT_TRUE(balansun_zc_rate_sample(w, 1100, 1112, 6000, &in, &raw));
  EXPECT_EQ(in, 100u);
  EXPECT_EQ(raw, 102u);
  EXPECT_EQ(balansun_zc_classify(in, raw), BalansunZcHealth::Ok);
}

TEST(BalansunZcRate, ScalesNonSecondWindows) {
  BalansunZcRateWindow w;
  balansun_zc_rate_prime(w, 0, 0, 0);
  uint32_t in = 0, raw = 0;
  EXPECT_TRUE(balansun_zc_rate_sample(w, 25, 25, 250, &in, &raw));
  EXPECT_EQ(in, 100u);
  EXPECT_TRUE(balansun_zc_rate_sample(w, 25 + 340, 25 + 340, 250 + 3400, &in, &raw));
  EXPECT_EQ(in, 100u);
}

TEST(BalansunZcRate, CounterAndMillisWrap) {
  BalansunZcRateWindow w;
  balansun_zc_rate_prime(w, 0xFFFFFFC0u, 0xFFFFFFC0u, 0xFFFFFE0Cu);  // 500 ms before millis wrap
  uint32_t in = 0, raw = 0;
  EXPECT_TRUE(balansun_zc_rate_sample(w, 0x24u, 0x24u, 0x1F4u, &in, &raw));  // +1000 ms, +100 edges
  EXPECT_EQ(in, 100u);
  EXPECT_EQ(raw, 100u);
}

TEST(BalansunZcRate, ZeroLengthWindowIgnored) {
  BalansunZcRateWindow w;
  balansun_zc_rate_prime(w, 10, 10, 100);
  uint32_t in = 1, raw = 1;
  EXPECT_FALSE(balansun_zc_rate_sample(w, 20, 20, 100, &in, &raw));
  EXPECT_EQ(in, 0u);
}

TEST(BalansunZcRate, ReadersDoNotInterfere) {
  // Two independent windows over the same counters both see the full rate.
  BalansunZcRateWindow a, b;
  balansun_zc_rate_prime(a, 0, 0, 0);
  balansun_zc_rate_prime(b, 50, 50, 500);
  uint32_t in_a = 0, in_b = 0, raw = 0;
  EXPECT_TRUE(balansun_zc_rate_sample(a, 100, 100, 1000, &in_a, &raw));
  EXPECT_TRUE(balansun_zc_rate_sample(b, 150, 150, 1500, &in_b, &raw));
  EXPECT_EQ(in_a, 100u);
  EXPECT_EQ(in_b, 100u);
}

TEST(BalansunZcRate, Classify) {
  EXPECT_EQ(balansun_zc_classify(0, 0), BalansunZcHealth::Missing);
  EXPECT_EQ(balansun_zc_classify(19, 19), BalansunZcHealth::Missing);
  EXPECT_EQ(balansun_zc_classify(20, 20), BalansunZcHealth::Ok);
  EXPECT_EQ(balansun_zc_classify(50, 50), BalansunZcHealth::Ok);
  EXPECT_EQ(balansun_zc_classify(400, 2000), BalansunZcHealth::Ok);
  EXPECT_EQ(balansun_zc_classify(500, 2001), BalansunZcHealth::Storm);
}

TEST(BalansunZcRate, SelfTestBand) {
  EXPECT_FALSE(balansun_zc_self_test_band_ok(0, 50));
  EXPECT_FALSE(balansun_zc_self_test_band_ok(69, 50));
  EXPECT_TRUE(balansun_zc_self_test_band_ok(70, 50));
  EXPECT_TRUE(balansun_zc_self_test_band_ok(100, 50));
  EXPECT_TRUE(balansun_zc_self_test_band_ok(150, 50));
  EXPECT_FALSE(balansun_zc_self_test_band_ok(151, 50));
  EXPECT_FALSE(balansun_zc_self_test_band_ok(84, 60));
  EXPECT_TRUE(balansun_zc_self_test_band_ok(120, 60));
  EXPECT_TRUE(balansun_zc_self_test_band_ok(175, 60));
  EXPECT_FALSE(balansun_zc_self_test_band_ok(176, 60));
}
