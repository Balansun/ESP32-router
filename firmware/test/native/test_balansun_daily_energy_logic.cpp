#include <gtest/gtest.h>

#include "balansun_daily_energy_logic.h"

TEST(BalansunDailyEnergyLogic, yesterday_logical_index) {
  EXPECT_EQ(balansun_daily_energy_yesterday_logical_index(0), -1);
  EXPECT_EQ(balansun_daily_energy_yesterday_logical_index(1), -1);
  EXPECT_EQ(balansun_daily_energy_yesterday_logical_index(7), 5);
  EXPECT_EQ(balansun_daily_energy_yesterday_logical_index(30), 28);
}

TEST(BalansunDailyEnergyLogic, rollover_slot_reads_back_as_yesterday) {
  for (int cap : {2, 7, 30}) {
    for (int idx = 0; idx < cap; idx++) {
      int today = idx;
      // Before midnight the finished day is "today" for the readers...
      EXPECT_EQ(balansun_history_ring_index(today, cap - 1, cap), idx);
      const int written = balansun_history_rollover(today, cap);
      // ...and after the rollover the same slot reads back as yesterday.
      EXPECT_EQ(written, idx);
      EXPECT_EQ(balansun_history_ring_index(today, balansun_daily_energy_yesterday_logical_index(cap), cap),
                written);
      EXPECT_NE(balansun_history_ring_index(today, cap - 1, cap), written);
    }
  }
}

TEST(BalansunDailyEnergyLogic, multi_day_rollover_keeps_dates) {
  const int cap = 30;
  int today = 5;
  // Off from Dec 5 to Dec 8: the finished day (Dec 5) must read back 3 days ago, not yesterday.
  const int written = balansun_history_rollover(today, cap, balansun_history_rollover_steps(3, cap));
  EXPECT_EQ(written, 5);
  EXPECT_EQ(today, 8);
  EXPECT_EQ(balansun_history_ring_index(today, cap - 1 - 3, cap), written);
  EXPECT_EQ(balansun_history_rollover_steps(0, cap), 1);    // clock went back / unknown gap
  EXPECT_EQ(balansun_history_rollover_steps(-2, cap), 1);
  EXPECT_EQ(balansun_history_rollover_steps(400, cap), cap);
  int full = 7;
  EXPECT_EQ(balansun_history_rollover(full, cap, cap), 7);  // whole window missed: same slot is today
  EXPECT_EQ(full, 7);
}

TEST(BalansunDailyEnergyLogic, date_day_numbers) {
  long a = 0;
  long b = 0;
  ASSERT_TRUE(balansun_ddmmyyyy_days("01011970", a));
  EXPECT_EQ(a, 0);
  ASSERT_TRUE(balansun_ddmmyyyy_days("28022024", a));
  ASSERT_TRUE(balansun_ddmmyyyy_days("01032024", b));
  EXPECT_EQ(b - a, 2);  // leap year
  ASSERT_TRUE(balansun_ddmmyyyy_days("31122026", a));
  ASSERT_TRUE(balansun_ddmmyyyy_days("01012027", b));
  EXPECT_EQ(b - a, 1);
  ASSERT_TRUE(balansun_iso_date_days("2027-01-01", a));
  EXPECT_EQ(a, b);
  EXPECT_FALSE(balansun_ddmmyyyy_days("", a));
  EXPECT_FALSE(balansun_ddmmyyyy_days("3112202", a));
  EXPECT_FALSE(balansun_ddmmyyyy_days("311220260", a));
  EXPECT_FALSE(balansun_ddmmyyyy_days("29022026", a));  // not a leap year
  EXPECT_FALSE(balansun_iso_date_days("2026-02-31", a));
  EXPECT_FALSE(balansun_iso_date_days("2026-1-01", a));
  EXPECT_FALSE(balansun_iso_date_days("2026-01-01x", a));
  EXPECT_FALSE(balansun_iso_date_days(nullptr, a));
}

TEST(BalansunDailyEnergyLogic, sanitize_clamps_negative) {
  long a = -1;
  long b = 10;
  long c = -3;
  long d = 0;
  balansun_daily_energy_sanitize_metrics(a, b, c, d);
  EXPECT_EQ(a, 0);
  EXPECT_EQ(b, 10);
  EXPECT_EQ(c, 0);
  EXPECT_EQ(d, 0);
}

TEST(BalansunDailyEnergyLogic, anchor_init_on_first_valid_read) {
  long j0 = 0;
  long floor = 0;
  EXPECT_EQ(balansun_daily_energy_wh(2190, j0, floor), 0);
  EXPECT_EQ(j0, 2190);
  EXPECT_EQ(balansun_daily_energy_wh(2195, j0, floor), 5);
}

TEST(BalansunDailyEnergyLogic, zero_cumulative_does_not_clobber_eeprom_anchor) {
  long j0 = 2190;
  long floor = 0;
  EXPECT_EQ(balansun_daily_energy_wh(0, j0, floor), 0);
  EXPECT_EQ(j0, 2190);
  EXPECT_EQ(balansun_daily_energy_wh(2193, j0, floor), 3);
}

TEST(BalansunDailyEnergyLogic, meter_rollover_reanchors) {
  long j0 = 5000;
  long floor = 0;
  EXPECT_EQ(balansun_daily_energy_wh(100, j0, floor), 0);
  EXPECT_EQ(j0, 100);
  EXPECT_EQ(balansun_daily_energy_wh(150, j0, floor), 50);
}

TEST(BalansunDailyEnergyLogic, ota_glitch_holds_j0_and_day_floor) {
  long j0 = 410;
  long floor = 801;
  EXPECT_EQ(balansun_daily_energy_wh(221, j0, floor), 801);
  EXPECT_EQ(j0, 410);
  EXPECT_EQ(floor, 801);
}

TEST(BalansunDailyEnergyLogic, routed_day_picks_max) {
  EXPECT_DOUBLE_EQ(balansun_routed_day_energy_wh(30, 0), 30);
  EXPECT_DOUBLE_EQ(balansun_routed_day_energy_wh(0, 1600), 1600);
  EXPECT_DOUBLE_EQ(balansun_routed_day_energy_wh(407, 1600), 1600);
}
