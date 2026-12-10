#include <gtest/gtest.h>

#include "balansun_daily_energy_logic.h"
#include "balansun_energy_counter_logic.h"

TEST(BalansunEnergyCounter, passes_normal_rise) {
  BalansunEnergyCounter c;
  EXPECT_EQ(balansun_energy_counter_update(c, 1000), 1000);
  EXPECT_EQ(balansun_energy_counter_update(c, 1001), 1001);
  EXPECT_EQ(balansun_energy_counter_update(c, 1020), 1020);
}

TEST(BalansunEnergyCounter, holds_single_glitch_low_and_spike) {
  BalansunEnergyCounter c;
  balansun_energy_counter_update(c, 1150);
  EXPECT_EQ(balansun_energy_counter_update(c, 150), 1150);      // 1000 Wh drop seen once
  EXPECT_EQ(balansun_energy_counter_update(c, 1152), 1152);     // real value resumes
  EXPECT_EQ(balansun_energy_counter_update(c, -51321758), 1152);
  EXPECT_EQ(balansun_energy_counter_update(c, 90000000), 1152);  // garbage spike held
  EXPECT_EQ(balansun_energy_counter_update(c, 1153), 1153);
  EXPECT_EQ(c.offset_wh, 0);
}

TEST(BalansunEnergyCounter, confirmed_meter_reset_continues_without_drop) {
  BalansunEnergyCounter c;
  balansun_energy_counter_update(c, 1000);
  EXPECT_EQ(balansun_energy_counter_update(c, 0), 1000);
  EXPECT_EQ(balansun_energy_counter_update(c, 1), 1000);
  bool rebased = false;
  EXPECT_EQ(balansun_energy_counter_update(c, 2, &rebased), 1000);
  EXPECT_TRUE(rebased);
  EXPECT_EQ(balansun_energy_counter_update(c, 12), 1010);
  EXPECT_EQ(balansun_energy_counter_update(c, 30), 1028);
}

TEST(BalansunEnergyCounter, small_backward_jitter_never_decreases) {
  BalansunEnergyCounter c;
  balansun_energy_counter_update(c, 500);
  EXPECT_EQ(balansun_energy_counter_update(c, 499), 500);
  EXPECT_EQ(balansun_energy_counter_update(c, 501), 501);
}

TEST(BalansunEnergyCounter, boot_seed_continues_after_meter_restart) {
  BalansunEnergyCounter c;
  balansun_energy_counter_seed(c, 0, 1160);
  EXPECT_EQ(balansun_energy_counter_update(c, 160), 1160);  // meter lower than persisted
  EXPECT_EQ(balansun_energy_counter_update(c, 170), 1170);
}

TEST(BalansunEnergyCounter, boot_seed_keeps_matching_meter) {
  BalansunEnergyCounter c;
  balansun_energy_counter_seed(c, 0, 1160);
  EXPECT_EQ(balansun_energy_counter_update(c, 1165), 1165);
  EXPECT_EQ(c.offset_wh, 0);
}

TEST(BalansunEnergyCounter, day_counter_survives_trace_glitches) {
  // Shape of the 2026-12-09 HA trace: smooth rise, floor-10 glitches, then the thousands digit lost
  // (1150 -> 150) and the meter keeps counting from the lower level.
  const long raw[] = {177, 196, 254, 500, 800, 1096, 1102, 1100, 1111, 1143, 1140, 1150, 150, 152, 155, 160, 202, 200, 236};
  BalansunEnergyCounter c;
  long j0 = 0;
  long floor = 0;
  long prev = -1;
  long day = 0;
  for (long r : raw) {
    const long p = balansun_energy_counter_update(c, r);
    EXPECT_GE(p, prev);
    prev = p;
    day = balansun_daily_energy_wh(p, j0, floor);
  }
  EXPECT_EQ(j0, 177);
  EXPECT_GE(day, 1150 - 177);  // never frozen below or reset to 0
}

TEST(BalansunEnergyIntegrate, integrates_and_skips_gaps) {
  double acc = 0;
  balansun_energy_integrate_wh(acc, 3600, 1000);  // 3600 W for 1 s = 1 Wh
  EXPECT_NEAR(acc, 1.0, 1e-9);
  balansun_energy_integrate_wh(acc, 3600, 60000);  // gap skipped
  EXPECT_NEAR(acc, 1.0, 1e-9);
  balansun_energy_integrate_wh(acc, -100, 1000);
  EXPECT_NEAR(acc, 1.0, 1e-9);
}

TEST(BalansunEnergyIntegrate, day_select_prefers_integration_when_far) {
  EXPECT_EQ(balansun_energy_day_select_wh(1000, 1020.0), 1000);
  EXPECT_EQ(balansun_energy_day_select_wh(1140, 6000.0), 6000);
  EXPECT_EQ(balansun_energy_day_select_wh(0, 500.0), 500);
  // Integration that missed frames reads low: keep the (higher) register.
  EXPECT_EQ(balansun_energy_day_select_wh(5000, 4400.0), 5000);
}

TEST(BalansunEnergyIntegrate, day_keeps_rising_when_integration_lags) {
  long day = 5000;
  for (long reg = 5000, integ = 4400; reg <= 6000; reg += 100, integ += 100) {
    day = balansun_energy_day_monotonic_wh(day, reg, static_cast<double>(integ));
    EXPECT_EQ(day, reg);
  }
}

TEST(BalansunEnergyIntegrate, day_monotonic_never_drops) {
  // Upgrade day / reboot: integration restarts low while register day is already 1140.
  long day = 1140;
  day = balansun_energy_day_monotonic_wh(day, 1140, 0.0);
  EXPECT_EQ(day, 1140);
  day = balansun_energy_day_monotonic_wh(day, 1150, 30.0);
  EXPECT_EQ(day, 1150);
  // Register stuck while heating: integration takes over once ahead.
  day = balansun_energy_day_monotonic_wh(day, 1150, 6000.0);
  EXPECT_EQ(day, 6000);
  day = balansun_energy_day_monotonic_wh(day, 1150, 5990.0);
  EXPECT_EQ(day, 6000);
}

TEST(BalansunEnergyCounter, long_gap_allows_proportional_rise) {
  BalansunEnergyCounter c;
  balansun_energy_counter_update(c, 1000);
  // 12 min gap at 3 kW = +600 Wh: accepted, not rebased away.
  EXPECT_EQ(balansun_energy_counter_update(c, 1600, nullptr, 12UL * 60UL * 1000UL), 1600);
  // Same rise 1 s after: still implausible, held.
  EXPECT_EQ(balansun_energy_counter_update(c, 2400, nullptr, 1000), 1600);
}

TEST(BalansunEnergyCounter, boot_accepts_higher_meter) {
  BalansunEnergyCounter c;
  balansun_energy_counter_seed(c, 0, 1000);
  EXPECT_EQ(balansun_energy_counter_update(c, 41000), 41000);
  EXPECT_EQ(c.offset_wh, 0);
}
