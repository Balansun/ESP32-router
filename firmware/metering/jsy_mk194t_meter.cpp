/*
 * jsy_mk194t_meter.cpp — Source JsyMk194: JSY-MK-194T Modbus on Serial2 @ 4800, reg block 0x0048.
 * See: /en/build/pinout/sources/jsy-mk194 source_jsy_mk194; GUIDE A.5.1.
 */
#include "balansun_meter_sources_enable.h"

#if BALANSUN_ENABLE_SOURCE_JSY_MK194
#include "jsy_mk194t_meter.h"

#include "balansun_daily_energy_logic.h"
#include "balansun_energy_counter_logic.h"
#include "balansun_globals.h"
#include "balansun_hw_presence.h"
#include "jsy_mk194_logic.h"

#include <Preferences.h>
#include <esp_task_wdt.h>

namespace {
// ponytail: guard + integration state lives on core 0 (metering task) only.
BalansunEnergyCounter g_ctr_second_import;
BalansunEnergyCounter g_ctr_second_export;
BalansunEnergyCounter g_ctr_house_import;
BalansunEnergyCounter g_ctr_house_export;
bool g_ctr_seeded = false;
bool g_ctr_dirty = false;
unsigned long g_ctr_last_save_ms = 0;
unsigned long g_last_frame_ms = 0;
uint32_t g_frames_ok = 0;
uint32_t g_frames_rejected = 0;
uint32_t g_frames_resynced = 0;
long g_last_raw_second_import_wh = 0;
constexpr const char *kCtrNs = "balansun_ectr";
constexpr unsigned long kCtrSaveIntervalMs = 300000UL;
constexpr unsigned long kCtrForcedSaveMinMs = 60000UL;

void ctr_seed_from_nvs(void) {
  if (g_ctr_seeded) return;
  g_ctr_seeded = true;
  // First boot with the guard (no NVS yet): seed from the last cumulative the previous firmware
  // published (morning J0 + today's floor) so HA never sees the total drop on upgrade.
  long tip = EAS_T_J0 + g_day_floor_second_import_wh;
  long tep = EAI_T_J0 + g_day_floor_second_export_wh;
  long hip = EAS_M_J0 + g_day_floor_house_import_wh;
  long hep = EAI_M_J0 + g_day_floor_house_export_wh;
  long tio = 0, teo = 0, hio = 0, heo = 0;
  Preferences prefs;
  if (prefs.begin(kCtrNs, true)) {
    if (prefs.isKey("tip")) {
      tio = prefs.getInt("tio", 0);
      tip = prefs.getInt("tip", 0);
      teo = prefs.getInt("teo", 0);
      tep = prefs.getInt("tep", 0);
      hio = prefs.getInt("hio", 0);
      hip = prefs.getInt("hip", 0);
      heo = prefs.getInt("heo", 0);
      hep = prefs.getInt("hep", 0);
    }
    prefs.end();
  }
  balansun_energy_counter_seed(g_ctr_second_import, tio, tip);
  balansun_energy_counter_seed(g_ctr_second_export, teo, tep);
  balansun_energy_counter_seed(g_ctr_house_import, hio, hip);
  balansun_energy_counter_seed(g_ctr_house_export, heo, hep);
}

void ctr_save_if_due(bool force) {
  const unsigned long now = millis();
  if (!g_ctr_dirty) return;
  const unsigned long since = now - g_ctr_last_save_ms;
  // Forced (rebase) saves are rate-limited too, so a flapping meter cannot hammer NVS.
  if (since < (force ? kCtrForcedSaveMinMs : kCtrSaveIntervalMs) && g_ctr_last_save_ms != 0) return;
  Preferences prefs;
  if (!prefs.begin(kCtrNs, false)) return;
  prefs.putInt("tio", g_ctr_second_import.offset_wh);
  prefs.putInt("tip", g_ctr_second_import.published_wh);
  prefs.putInt("teo", g_ctr_second_export.offset_wh);
  prefs.putInt("tep", g_ctr_second_export.published_wh);
  prefs.putInt("hio", g_ctr_house_import.offset_wh);
  prefs.putInt("hip", g_ctr_house_import.published_wh);
  prefs.putInt("heo", g_ctr_house_export.offset_wh);
  prefs.putInt("hep", g_ctr_house_export.published_wh);
  prefs.end();
  g_ctr_dirty = false;
  g_ctr_last_save_ms = now;
}

long ctr_feed(BalansunEnergyCounter &c, long raw_wh, bool &force_save, unsigned long dt_ms) {
  const long before = c.published_wh;
  bool rebased = false;
  const long out = balansun_energy_counter_update(c, raw_wh, &rebased, dt_ms);
  if (rebased) {
    force_save = true;
    Serial.printf("JSY energy step held: raw %ld -> published %ld (offset %ld)\n", raw_wh, out, c.offset_wh);
  }
  if (out != before) g_ctr_dirty = true;
  return out;
}
}  // namespace

static void appendUxiWaveformDiagnostics(JsonObject doc) {
  JsonObject wf = doc["uxi_waveform"].to<JsonObject>();
  JsonArray vArr = wf["volt_m"].to<JsonArray>();
  JsonArray aArr = wf["amp_m"].to<JsonArray>();
  int i0 = 0;
  for (int i = 0; i < 100; i++) {
    const int i1 = (i + 1) % 100;
    if (voltM[i] <= 0 && voltM[i1] > 0) {
      i0 = i1;
      break;
    }
  }
  for (int i = 0; i < 100; i++) {
    const int j = (i + i0) % 100;
    vArr.add(voltM[j]);
    aArr.add(ampM[j]);
  }
}

void JsyMk194Meter::setup() {
  /* UART on first poll (core 0): Serial2.begin from setup() can trip INT WDT on ESP32-S3. */
}

static bool jsy_mk194t_uart_ready(void) {
  static bool ready = false;
  if (ready) {
    return true;
  }
#if CONFIG_IDF_TARGET_ESP32S3
  (void)ready;
  return false;
#else
  esp_task_wdt_reset();
  Serial2.setTimeout(20);
  Serial2.begin(4800, SERIAL_8N1, g_pins.uart_rx, g_pins.uart_tx);
  esp_task_wdt_reset();
  ready = true;
  return true;
#endif
}

static void apply_jsy_reading(const JsyMk194Reading &rd, bool apply_house) {
  ctr_seed_from_nvs();
  bool force_save = false;
  const unsigned long now = millis();
  const unsigned long dt = g_last_frame_ms ? (now - g_last_frame_ms) : 0;
  g_last_frame_ms = now;
  balansun_ch2_integrate(rd.second_active_import_w, rd.second_active_export_w, dt);
  g_last_raw_second_import_wh = rd.energy_import_wh;
  Sens_1 = rd.sens_1;
  Sens_2 = rd.sens_2;
  second_voltage_v = rd.voltage_second_v;
  second_current_a = rd.current_second_a;
  second_energy_import_wh = ctr_feed(g_ctr_second_import, rd.energy_import_wh, force_save, dt);
  second_power_factor = rd.pf_second;
  second_energy_export_wh = ctr_feed(g_ctr_second_export, rd.energy_export_wh, force_save, dt);
  mains_frequency_hz = rd.frequence_hz;
  second_active_import_w = rd.second_active_import_w;
  second_active_export_w = rd.second_active_export_w;
  second_apparent_import_va = (rd.sens_1 > 0) ? 0 : rd.pva_t;
  second_apparent_export_va = (rd.sens_1 > 0) ? rd.pva_t : 0;
  if (apply_house) {
    house_voltage_v = rd.voltage_house_v;
    house_current_a = rd.current_house_a;
    house_energy_import_wh = ctr_feed(g_ctr_house_import, rd.house_energy_import_wh_wh, force_save, dt);
    house_power_factor = rd.pf_house;
    house_energy_export_wh = ctr_feed(g_ctr_house_export, rd.house_energy_export_wh_wh, force_save, dt);
    house_active_import_w = rd.house_active_import_w;
    house_active_export_w = rd.house_active_export_w;
    house_apparent_import_va = (rd.sens_2 > 0) ? 0 : rd.pva_m;
    house_apparent_export_va = (rd.sens_2 > 0) ? rd.pva_m : 0;
  }
  meter_reading_valid = true;
  ctr_save_if_due(force_save);
  esp_task_wdt_reset();
  if (cptLEDyellow > 30) {
    cptLEDyellow = 4;
  }
}

static bool jsy_mk194t_poll_modbus(bool apply_house) {
  if (millis() < 5000UL) {
    balansun_hw_presence_on_jsy_poll(false, false);
    return false;
  }
  const bool uart_ok = jsy_mk194t_uart_ready();
  if (!uart_ok) {
    balansun_hw_presence_on_jsy_poll(false, false);
    return false;
  }
  const byte msg_send[] = {0x01, 0x03, 0x00, 0x48, 0x00, 0x0E, 0x44, 0x18};
  for (int i = 0; i < 8; i++) {
    Serial2.write(msg_send[i]);
  }

  // Pipelined: this request's answer is read on the next poll. Take the newest CRC-valid frame
  // in the buffer so a late/partial answer can never be decoded shifted.
  constexpr int kJsyMaxRxBytes = 128;
  int a = 0;
  while (Serial2.available() && a < kJsyMaxRxBytes) {
    ByteArray[a] = Serial2.read();
    a++;
  }
  while (Serial2.available()) {
    Serial2.read();
  }

  bool frame_ok = false;
  const int off = jsy_mk194_find_valid_frame(ByteArray, a);
  if (off >= 0) {
    JsyMk194Reading rd;
    if (jsy_mk194_parse_modbus_frame(ByteArray + off, kJsyMk194FrameLen, rd)) {
      frame_ok = true;
      g_frames_ok++;
      if (off > 0 || a != kJsyMk194FrameLen) g_frames_resynced++;
      apply_jsy_reading(rd, apply_house);
    }
  } else if (a > 0) {
    g_frames_rejected++;
  }
  balansun_hw_presence_on_jsy_poll(true, frame_ok);
  if (frame_ok) {
    g_second_channel_meter_valid_this_boot = true;
  }
  return frame_ok;
}

bool JsyMk194Meter::pollTransport() { return jsy_mk194t_poll_modbus(true); }

bool JsyMk194Meter::pollTriacChannelOnly() { return jsy_mk194t_poll_modbus(false); }

void JsyMk194Meter::appendDiagnostics(JsonObject doc, int linky_tail_max) {
  (void)linky_tail_max;
  appendUxiWaveformDiagnostics(doc);
  jsy_mk194t_append_energy_diagnostics(doc);
}

void jsy_mk194t_append_energy_diagnostics(JsonObject doc) {
  JsonObject j = doc["jsy_frames"].to<JsonObject>();
  j["ok"] = g_frames_ok;
  j["rejected_crc"] = g_frames_rejected;
  j["resynced"] = g_frames_resynced;
  JsonObject c = j["second_import"].to<JsonObject>();
  c["raw_wh"] = g_last_raw_second_import_wh;
  c["published_wh"] = g_ctr_second_import.published_wh;
  c["offset_wh"] = g_ctr_second_import.offset_wh;
  c["held_frames"] = g_ctr_second_import.held_frames;
  c["rebases"] = g_ctr_second_import.rebases;
  double integImportWh = 0;
  double integExportWh = 0;
  balansun_ch2_integrated_get(integImportWh, integExportWh);
  j["second_day_integrated_import_wh"] = static_cast<long>(integImportWh);
  j["second_day_integrated_export_wh"] = static_cast<long>(integExportWh);
}

IMeterDriver *balansun_meter_instance_jsy_mk194() {
  static JsyMk194Meter instance;
  return &instance;
}

void jsy_mk194t_setup(void) { balansun_meter_instance_jsy_mk194()->setup(); }

void jsy_mk194t_poll(void) { balansun_meter_instance_jsy_mk194()->poll(); }

bool jsy_mk194t_poll_triac_channel(void) {
  return static_cast<JsyMk194Meter *>(balansun_meter_instance_jsy_mk194())->pollTriacChannelOnly();
}

#endif /* BALANSUN_ENABLE_SOURCE_JSY_MK194 */
