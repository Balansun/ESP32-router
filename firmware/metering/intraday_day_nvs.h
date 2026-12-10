#pragma once

/** Persist today's day-energy counters across crash/reboot (NVS, separate from midnight J0). */
void intraday_day_nvs_clear(void);

bool intraday_day_nvs_load(const char *ddmmyyyy,
                           long *house_import_wh,
                           long *house_export_wh,
                           long *second_import_wh,
                           long *second_export_wh,
                           long *second_integ_import_wh = nullptr,
                           long *second_integ_export_wh = nullptr,
                           long *second_floor_import_wh = nullptr,
                           long *second_floor_export_wh = nullptr);

/** Debounced save: at most every 5 min when changed, or sooner after a >= 200 Wh rise. */
void intraday_day_nvs_maybe_save(const char *ddmmyyyy,
                                 long house_import_wh,
                                 long house_export_wh,
                                 long second_import_wh,
                                 long second_export_wh,
                                 long second_integ_import_wh = 0,
                                 long second_integ_export_wh = 0,
                                 long second_floor_import_wh = 0,
                                 long second_floor_export_wh = 0);
