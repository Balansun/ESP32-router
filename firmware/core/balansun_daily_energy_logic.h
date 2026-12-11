#pragma once

/** logicalIdx for yesterday in eepromHistoryReadDailyMetrics (daysAgo=1); -1 when unavailable. */
inline int balansun_daily_energy_yesterday_logical_index(int capacity) {
  if (capacity < 2) return -1;
  return capacity - 2;
}

/** Ring slot for a logical day: logical cap-1 is today's slot (idx_today), cap-2 yesterday, ... */
inline int balansun_history_ring_index(int idx_today, int logical_idx, int capacity) {
  return (idx_today + logical_idx + 1) % capacity;
}

/**
 * Midnight rollover: returns the slot that receives the finished day (today's slot, as the readers
 * see it) and advances idx_today by `steps` days (see balansun_history_rollover_steps) to the new
 * day's slot. The caller zeroes the `steps` slots after the finished one (missed days, new today).
 */
inline int balansun_history_rollover(int &idx_today, int capacity, int steps = 1) {
  const int finished = idx_today;
  idx_today = (idx_today + steps % capacity + capacity) % capacity;
  return finished;
}

/** Slots to advance for a date change of day_gap days: 1 when unknown or backwards, at most capacity. */
inline int balansun_history_rollover_steps(long day_gap, int capacity) {
  if (day_gap < 1) return 1;
  return day_gap > capacity ? capacity : static_cast<int>(day_gap);
}

/** Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's days_from_civil). */
inline long balansun_days_from_civil(int y, int m, int d) {
  y -= m <= 2 ? 1 : 0;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const long yoe = y - era * 400;
  const long doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

inline bool balansun_civil_date_valid(int y, int m, int d) {
  static const int kDaysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (y < 1970 || y > 9999 || m < 1 || m > 12 || d < 1) return false;
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  return d <= kDaysInMonth[m - 1] + ((m == 2 && leap) ? 1 : 0);
}

/** Parses `n` ASCII digits; false on any non-digit (a short string stops at its NUL). */
inline bool balansun_parse_digits(const char *s, int n, int &out) {
  out = 0;
  for (int i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    out = out * 10 + (s[i] - '0');
  }
  return true;
}

/** Day number of a "ddmmyyyy" stamp (currentDateStr / strftime "%d%m%Y"); false if not a real date. */
inline bool balansun_ddmmyyyy_days(const char *s, long &days) {
  int d = 0, m = 0, y = 0;
  if (!s || !balansun_parse_digits(s, 2, d) || !balansun_parse_digits(s + 2, 2, m) ||
      !balansun_parse_digits(s + 4, 4, y) || s[8] != '\0' || !balansun_civil_date_valid(y, m, d)) {
    return false;
  }
  days = balansun_days_from_civil(y, m, d);
  return true;
}

/** Day number of a "yyyy-mm-dd" date; false if malformed or not a real date. */
inline bool balansun_iso_date_days(const char *s, long &days) {
  int d = 0, m = 0, y = 0;
  if (!s || !balansun_parse_digits(s, 4, y) || s[4] != '-' || !balansun_parse_digits(s + 5, 2, m) ||
      s[7] != '-' || !balansun_parse_digits(s + 8, 2, d) || s[10] != '\0' || !balansun_civil_date_valid(y, m, d)) {
    return false;
  }
  days = balansun_days_from_civil(y, m, d);
  return true;
}

inline void balansun_daily_energy_sanitize_metrics(long &ch1ImportWh,
                                                   long &ch1ExportWh,
                                                   long &ch2ImportWh,
                                                   long &ch2ExportWh) {
  if (ch1ImportWh < 0) ch1ImportWh = 0;
  if (ch1ExportWh < 0) ch1ExportWh = 0;
  if (ch2ImportWh < 0) ch2ImportWh = 0;
  if (ch2ExportWh < 0) ch2ExportWh = 0;
}

/** True meter rollover: large backward jump only (not OTA glitch / stale read). */
inline bool balansun_daily_energy_is_rollover(long cumulative_wh, long j0_anchor_wh) {
  if (j0_anchor_wh <= 0 || cumulative_wh <= 0 || cumulative_wh >= j0_anchor_wh) {
    return false;
  }
  const long drop = j0_anchor_wh - cumulative_wh;
  return cumulative_wh < (j0_anchor_wh / 2) || drop > 10000L;
}

void balansun_daily_energy_reset_day_floors(void);

/** CH2 power integration (fed by the JSY poll on core 0; read/reset on core 1). */
void balansun_ch2_integrate(int import_w, int export_w, unsigned long dt_ms);
void balansun_ch2_integrated_get(double &import_wh, double &export_wh);
void balansun_ch2_integrated_set(double import_wh, double export_wh);
bool balansun_ch2_integration_active(void);

inline long balansun_daily_energy_wh(long cumulative_wh, long &j0_anchor_wh, long &day_floor_wh) {
  if (cumulative_wh <= 0) {
    // ponytail: ignore pre-poll zeros — must not reset a loaded EEPROM anchor to 0.
    return day_floor_wh;
  }
  if (j0_anchor_wh == 0) {
    j0_anchor_wh = cumulative_wh;
    day_floor_wh = 0;
    return 0;
  }
  if (cumulative_wh < j0_anchor_wh) {
    if (balansun_daily_energy_is_rollover(cumulative_wh, j0_anchor_wh)) {
      j0_anchor_wh = cumulative_wh;
      day_floor_wh = 0;
      return 0;
    }
    // ponytail: post-OTA dip or Modbus glitch — hold J0 and published day floor.
    return day_floor_wh;
  }
  const long day = cumulative_wh - j0_anchor_wh;
  if (day > day_floor_wh) {
    day_floor_wh = day;
  }
  return day_floor_wh;
}

/** Routed CH2 day Wh — max of import/export day counters (CT orientation). */
inline double balansun_routed_day_energy_wh(double day_import_wh, double day_export_wh) {
  return day_import_wh > day_export_wh ? day_import_wh : day_export_wh;
}

/** Reads persisted daily ring slot for yesterday; zeros when cap < 2. */
bool balansun_yesterday_daily_metrics(long *houseImportWh,
                                      long *houseExportWh,
                                      long *secondImportWh,
                                      long *secondExportWh);
