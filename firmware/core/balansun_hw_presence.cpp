#include "balansun_hw_presence.h"

#include "balansun_app.h"
#include "balansun_board.h"
#include "balansun_forward.h"
#include "balansun_meter_sources_enable.h"
#include "balansun_globals.h"
#include "balansun_source.h"
#include "balansun_source_types.h"
#include "balansun_triac_isr.h"
#include "balansun_zc_rate_logic.h"
#include "balansun_temperature.h"
#include "triac_api_shim.h"

#include <esp_task_wdt.h>
#include <string.h>

namespace {

constexpr uint8_t kMissStreakWarn = 8;
constexpr unsigned long kZcStormRetryMs = 30000UL;
/** Consecutive bad 1 s windows before zero-cross is reported missing (no flapping on a glitch). */
constexpr uint8_t kZcMissingAfterBadWindows = 10;

unsigned long g_last_zc_sample_ms = 0;
uint32_t g_zc_edges_per_sec = 0;
BalansunZcHealth g_zc_health = BalansunZcHealth::Missing;
BalansunZcRateWindow g_zc_window;
bool g_zc_storm_detached = false;
unsigned long g_zc_storm_since_ms = 0;
unsigned long g_zc_ok_since_ms = 0;
uint8_t g_zc_bad_streak = 0;
uint8_t g_jsy_miss_streak = 0;
bool g_jsy_uart_ready = false;
bool g_jsy_uart_attempted = false;
uint8_t g_temp_miss_streak = 0;

const char *state_ok() { return "ok"; }
const char *state_missing() { return "missing"; }
const char *state_paused() { return "paused"; }
const char *state_na() { return "not_applicable"; }

void write_item(JsonObject o, const char *id, const char *role, const char *state, const char *detail,
                int gpio = -1, int gpio_rx = -1, int gpio_tx = -1) {
  o["id"] = id;
  o["role"] = role;
  o["state"] = state;
  if (detail && detail[0]) {
    o["detail"] = detail;
  }
  if (gpio >= 0) {
    o["gpio"] = gpio;
  }
  if (gpio_rx >= 0) {
    o["gpio_rx"] = gpio_rx;
  }
  if (gpio_tx >= 0) {
    o["gpio_tx"] = gpio_tx;
  }
}

void append_item(JsonArray items, const char *id, const char *role, const char *state, const char *detail,
                 int gpio = -1, int gpio_rx = -1, int gpio_tx = -1) {
  JsonObject o = items.add<JsonObject>();
  write_item(o, id, role, state, detail, gpio, gpio_rx, gpio_tx);
}

bool zc_expected() {
#ifndef METER_ONLY_BUILD
  return true;
#else
  return false;
#endif
}

bool jsy_source_active() {
#if BALANSUN_ENABLE_SOURCE_JSY_MK194
  const SourceId eff = balansun_effective_meter_id();
  if (eff == SourceId::JsyMk194) {
    return true;
  }
#if BALANSUN_ENABLE_SOURCE_VictronGx
  if (balansun_active_source_get() == SourceId::VictronGx) {
    return true;
  }
#endif
#endif
  return false;
}

void sample_zero_cross_window() {
  // Own 1 s window over the monotonic counters: does not disturb the periodic tick.
  BalansunZcRateWindow w;
  uint32_t in = 0, raw = 0;
  TriacReadCounters(in, raw);
  balansun_zc_rate_prime(w, in, raw, millis());
  const unsigned long start = millis();
  while ((millis() - start) < 1000UL) {
    delay(10);
    esp_task_wdt_reset();
  }
  TriacReadCounters(in, raw);
  uint32_t in_s = 0, raw_s = 0;
  if (balansun_zc_rate_sample(w, in, raw, millis(), &in_s, &raw_s)) {
    g_zc_edges_per_sec = in_s;
    if (!g_zc_storm_detached) {
      g_zc_health = balansun_zc_classify(in_s, raw_s);
    }
  }
}

bool zc_ok_now() { return !g_zc_storm_detached && g_zc_health == BalansunZcHealth::Ok; }

void append_zero_cross_item(JsonObject o) {
#ifndef METER_ONLY_BUILD
  const bool zc_ok = zc_ok_now();
  char detail[80];
  if (zc_ok) {
    snprintf(detail, sizeof(detail), "Mains zero-cross detected (%u edges/s)", (unsigned)g_zc_edges_per_sec);
  } else if (g_zc_storm_detached || g_zc_health == BalansunZcHealth::Storm) {
    snprintf(detail, sizeof(detail), "Zero-cross input noisy (IRQ storm), retrying");
  } else {
    snprintf(detail, sizeof(detail), "No zero-cross edges on GPIO (check Z-C wiring)");
  }
  write_item(o, "zero_cross", "zero_cross", zc_ok ? state_ok() : state_missing(), detail, g_pins.zero_cross);
#endif
}

void append_triac_item(JsonObject o) {
#ifndef METER_ONLY_BUILD
  const bool zc_ok = zc_ok_now();
  const bool triac_ok = zc_ok && zc_sync_state > 0;
  write_item(o, "triac_dim", "triac_dim", triac_ok ? state_ok() : (zc_ok ? state_paused() : state_missing()),
             triac_ok ? "Triac timing synchronized to mains"
                      : (zc_ok ? "Triac dimmer idle until zero-cross sync"
                               : "Triac regulation paused without zero-cross"),
             g_pins.triac_dim);
#endif
}

void append_jsy_item(JsonObject o) {
  if (jsy_source_active()) {
    if (!g_jsy_uart_attempted) {
      write_item(o, "jsy_mk194", "jsy_mk194", state_paused(), "JSY UART pending first meter poll", -1, RXD2, TXD2);
    } else if (!g_jsy_uart_ready) {
#if CONFIG_IDF_TARGET_ESP32S3
      write_item(o, "jsy_mk194", "jsy_mk194", state_paused(),
                 "JSY UART paused on ESP32-S3 DevKit (Serial2.begin trips WDT); use NotDef on bench", -1, RXD2,
                 TXD2);
#else
      write_item(o, "jsy_mk194", "jsy_mk194", state_missing(), "Serial2 init failed (RX/TX pins)", -1, RXD2,
                 TXD2);
#endif
    } else if (g_jsy_miss_streak >= kMissStreakWarn) {
      write_item(o, "jsy_mk194", "jsy_mk194", state_missing(), "No JSY-MK-194 Modbus response on UART", -1, RXD2,
                 TXD2);
    } else {
      write_item(o, "jsy_mk194", "jsy_mk194", state_ok(), "JSY meter responding or awaiting first frame", -1, RXD2,
                 TXD2);
    }
  } else {
    write_item(o, "jsy_mk194", "jsy_mk194", state_na(), "Source is not JsyMk194", -1, RXD2, TXD2);
  }
}

void append_temp_item(JsonObject o) {
  const int gpio = balansun_temperature_effective_gpio();
  if (!balansun_temperature_bus_should_run()) {
    write_item(o, "temp_ds18b20", "temp_ds18b20", state_na(), "Temperature bus disabled (all slots off)", gpio);
    return;
  }
  char detail[96];
  const int active = balansun_temperature_active_valid_count();
  const float primary_c = balansun_temp_logic_primary_c(g_temperature_slot_states);
  if (balansun_temp_logic_is_valid_c(primary_c)) {
    snprintf(detail, sizeof(detail), "%.1f C · %d/%d active on GPIO %d (%d discovered)", primary_c, active,
             kBalansunTempMaxSensors, gpio, g_temperature_discovered_count);
  } else {
    snprintf(detail, sizeof(detail), "%d/%d active on GPIO %d (%d discovered)", active, kBalansunTempMaxSensors, gpio,
             g_temperature_discovered_count);
  }
  if (g_temp_miss_streak >= kMissStreakWarn) {
    write_item(o, "temp_ds18b20", "temp_ds18b20", state_missing(),
               active > 0 ? detail : "No DS18B20 reading on 1-Wire (sensor optional)", gpio);
  } else {
    write_item(o, "temp_ds18b20", "temp_ds18b20", state_ok(), detail, gpio);
  }
}

}  // namespace

void balansun_hw_presence_tick(unsigned long now_ms) {
#ifndef METER_ONLY_BUILD
  // The ZC ISR is attached at boot (independent of loop speed). Here we only measure the
  // edge rate from the monotonic counters and guard against an IRQ storm on a floating pin.
  if (g_zc_storm_detached) {
    if ((now_ms - g_zc_storm_since_ms) >= kZcStormRetryMs) {
      g_zc_storm_detached = false;
      g_zc_window.primed = false;
      balansun_triac_enable_zc_interrupt();
    } else {
      return;
    }
  }
  if (g_last_zc_sample_ms != 0 && (now_ms - g_last_zc_sample_ms) < 1000UL) {
    return;
  }
  g_last_zc_sample_ms = now_ms == 0 ? 1 : now_ms;
  uint32_t in = 0, raw = 0;
  TriacReadCounters(in, raw);
  uint32_t in_s = 0, raw_s = 0;
  if (!balansun_zc_rate_sample(g_zc_window, in, raw, now_ms, &in_s, &raw_s)) {
    return;
  }
  g_zc_edges_per_sec = in_s;
  const BalansunZcHealth measured = balansun_zc_classify(in_s, raw_s);
  if (measured == BalansunZcHealth::Missing) {
    if (g_zc_bad_streak < 255) g_zc_bad_streak++;
    // Keep the last reported state until zero-cross has been gone for several seconds.
    if (g_zc_bad_streak >= kZcMissingAfterBadWindows) g_zc_health = BalansunZcHealth::Missing;
  } else {
    g_zc_bad_streak = 0;
    g_zc_health = measured;
  }
  if (g_zc_health == BalansunZcHealth::Storm) {
    balansun_triac_disable_zc_interrupt();
    g_zc_storm_detached = true;
    g_zc_storm_since_ms = now_ms;
    g_zc_ok_since_ms = 0;
    Serial.printf("ZC IRQ storm (%u raw edges/s): interrupt detached, retry in 30 s\n", (unsigned)raw_s);
    return;
  }
  if (measured == BalansunZcHealth::Ok) {
    if (g_zc_ok_since_ms == 0) g_zc_ok_since_ms = now_ms == 0 ? 1 : now_ms;
  } else {
    g_zc_ok_since_ms = 0;
  }
#else
  (void)now_ms;
#endif
}

bool balansun_hw_presence_zc_ok(void) { return zc_ok_now(); }

unsigned long balansun_hw_presence_zc_ok_since_ms(void) { return zc_ok_now() ? g_zc_ok_since_ms : 0; }

void balansun_hw_presence_on_jsy_poll(bool uart_ready, bool frame_ok) {
  g_jsy_uart_attempted = true;
  g_jsy_uart_ready = uart_ready;
  if (frame_ok) {
    g_jsy_miss_streak = 0;
  } else if (g_jsy_miss_streak < 255) {
    g_jsy_miss_streak++;
  }
}

void balansun_hw_presence_on_temp_poll(bool ok) {
  if (ok) {
    g_temp_miss_streak = 0;
  } else if (g_temp_miss_streak < 255) {
    g_temp_miss_streak++;
  }
}

void balansun_hw_presence_append_json(JsonObject root) {
  JsonObject hw = root["hardware"].to<JsonObject>();
  JsonArray items = hw["items"].to<JsonArray>();

#ifndef METER_ONLY_BUILD
  if (zc_expected()) {
    JsonObject zc = items.add<JsonObject>();
    append_zero_cross_item(zc);
    JsonObject triac = items.add<JsonObject>();
    append_triac_item(triac);
  }
#endif

  JsonObject jsy = items.add<JsonObject>();
  append_jsy_item(jsy);

  JsonObject temp = items.add<JsonObject>();
  append_temp_item(temp);
}

bool balansun_hw_presence_recheck(const char *id, JsonObject out_item) {
  if (!id || !id[0]) {
    return false;
  }

  if (strcmp(id, "zero_cross") == 0) {
#ifndef METER_ONLY_BUILD
    if (!zc_expected()) {
      return false;
    }
    sample_zero_cross_window();
    append_zero_cross_item(out_item);
    return true;
#else
    return false;
#endif
  }

  if (strcmp(id, "triac_dim") == 0) {
#ifndef METER_ONLY_BUILD
    if (!zc_expected()) {
      return false;
    }
    sample_zero_cross_window();
    append_triac_item(out_item);
    return true;
#else
    return false;
#endif
  }

  if (strcmp(id, "jsy_mk194") == 0) {
#if BALANSUN_ENABLE_SOURCE_JSY_MK194
    if (!jsy_source_active()) {
      return false;
    }
    g_jsy_miss_streak = 0;
    jsy_mk194t_poll();
    append_jsy_item(out_item);
    return true;
#else
    return false;
#endif
  }

  if (strcmp(id, "temp_ds18b20") == 0) {
    balansun_poll_temperature();
    append_temp_item(out_item);
    return true;
  }

  return false;
}
