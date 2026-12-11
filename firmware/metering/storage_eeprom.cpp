#include <Arduino.h>
#include "balansun_globals.h"
#include "balansun_fixed_str.h"
#include "balansun_mains_profile.h"
#include "balansun_persistence.h"
#include "balansun_psram.h"
#include "balansun_config_store.h"
#include "balansun_actions_json_nvs.h"
#include "storage_eeprom_arduino_backend.h"
#include "storage_eeprom_extension.h"
#include "storage_eeprom_layout.h"
#include "balansun_regulation_modes.h"
#include "tempo_rte_logic.h"
#include "actions_api.h"
#include "api_access_token.h"
#include "balansun_history_limits.h"
#include "balansun_meter_pack.h"
#include "balansun_meter_sources_enable.h"
#include "balansun_source_logic.h"
#include "balansun_temperature.h"
#include "balansun_device_id.h"
#include "balansun_pin_map.h"
#include "intraday_day_nvs.h"
#include "balansun_daily_energy_logic.h"
#include "balansun_source.h"
#include "balansun_source_types.h"
#if BALANSUN_ENABLE_SOURCE_JSY_MK194 && BALANSUN_ENABLE_SOURCE_VictronGx
#include "jsy_mk194t_meter.h"
#include "victron_gx_logic.h"
#endif
#include "Actions.h"
#include <balansun/load_profile.h>
#include <EEPROM.h>
#include <Preferences.h>
#include <nvs.h>
#include <string>

/*
 * storage_eeprom.cpp — Load/save all persistent settings (Arduino EEPROM emulation).
 * Fixed regions: see storage_eeprom_layout.h; extension tail via storage_eeprom_extension.cpp.
 * eeprom_layout_key mismatch triggers factory-style re-init (kEepromLayoutInit in balansun_board.h).
 * See: /en/project-overview/ § Persistence.
 */
// --- Fixed adr_* aliases (must match storage_eeprom_layout.h) ---
#define EEPROM_SIZE kEepromSize
#define NbJour kEepromNbJour
#define adr_HistoAn kEepromAdrHistoAn
#define kEepromAdrTriacImportJ0 kEepromAdrTriacImportJ0
#define adr_E_T_injecte0 kEepromAdrETinjecte0
#define kEepromAdrHouseImportJ0 kEepromAdrHouseImportJ0
#define adr_E_M_injecte0 kEepromAdrEMinjecte0
#define adr_currentDateStr kEepromAdrcurrentDateStr
#define adr_lastStockConso kEepromAdrLastStockConso
#define adr_ParaActions kEepromAdrParaActions

/** Set true by the last persist when the parameter stream overflowed EEPROM capacity. */
bool RomPersistTruncated = false;

namespace {
constexpr int kHistoryDaysRetained = kBalansunHistoryDaysRetained;
constexpr int kDailyMetricSlotBytes = 16; // 4 x int32 (CH1/CH2 import+export)
constexpr int kDailyMetricFieldBytes = 4;
constexpr const char *kHistoryNvsNamespace = "histdaily";
constexpr const char *kHistoryNvsIndexKey = "idx";
constexpr const char *kHistoryNvsBlobKey = "blob";

struct DailyMetricsSlot {
  int32_t ch1ImportWh;
  int32_t ch1ExportWh;
  int32_t ch2ImportWh;
  int32_t ch2ExportWh;
};

/** History ring cache storage; routed to PSRAM when present (see balansun_psram.h). */
using DailyMetricsVec = std::vector<DailyMetricsSlot, PsramAllocator<DailyMetricsSlot>>;

struct HistoryRingCache {
  DailyMetricsVec slots;
  bool valid = false;
};

HistoryRingCache g_historyRingCache;
bool g_historyNvsPendingCommit = false;

constexpr uint32_t kHistoryNvsCommitMinFreeHeap = 18000;

bool history_use_nvs();
bool history_nvs_save_blob(const DailyMetricsVec &slots);

void history_mark_nvs_pending() {
  if (history_use_nvs()) g_historyNvsPendingCommit = true;
}

bool history_commit_pending_nvs() {
  if (!g_historyNvsPendingCommit || !history_use_nvs()) return true;
  if (!g_historyRingCache.valid) {
    g_historyNvsPendingCommit = false;
    return true;
  }
  if (ESP.getFreeHeap() < kHistoryNvsCommitMinFreeHeap) return false;
  if (!history_nvs_save_blob(g_historyRingCache.slots)) return false;
  g_historyNvsPendingCommit = false;
  return true;
}

int history_max_by_eeprom_region() {
  return (kEepromAdrTriacImportJ0 - adr_HistoAn) / kDailyMetricSlotBytes;
}

bool history_use_nvs() { return kHistoryDaysRetained > history_max_by_eeprom_region(); }

int history_days_capacity() {
  if (history_use_nvs()) return kHistoryDaysRetained;
  const int maxByRegion = history_max_by_eeprom_region();
  return maxByRegion < kHistoryDaysRetained ? maxByRegion : kHistoryDaysRetained;
}

int metric_addr_for(int ringIndex, int fieldIdx) {
  return adr_HistoAn + ringIndex * kDailyMetricSlotBytes + fieldIdx * kDailyMetricFieldBytes;
}

bool history_nvs_load_blob(DailyMetricsVec &slotsOut) {
  const int cap = history_days_capacity();
  slotsOut.assign(cap, DailyMetricsSlot{});
  Preferences prefs;
  if (!prefs.begin(kHistoryNvsNamespace, true)) return false;
  const size_t expected = static_cast<size_t>(cap) * sizeof(DailyMetricsSlot);
  const size_t got = prefs.getBytes(kHistoryNvsBlobKey, slotsOut.data(), expected);
  prefs.end();
  if (got != expected) {
    for (int i = 0; i < cap; i++) slotsOut[i] = DailyMetricsSlot{};
  }
  return true;
}

bool history_nvs_save_blob(const DailyMetricsVec &slots) {
  Preferences prefs;
  if (!prefs.begin(kHistoryNvsNamespace, false)) return false;
  const size_t wrote = prefs.putBytes(kHistoryNvsBlobKey, slots.data(), slots.size() * sizeof(DailyMetricsSlot));
  prefs.end();
  return wrote == slots.size() * sizeof(DailyMetricsSlot);
}

bool history_nvs_clear_slots(int cap) {
  Preferences prefs;
  if (!prefs.begin(kHistoryNvsNamespace, false)) return false;
  (void)cap;
  // Full namespace wipe drops legacy per-slot keys from older layouts.
  prefs.clear();
  prefs.end();
  return true;
}

void history_ring_cache_invalidate() { g_historyRingCache.valid = false; }

bool history_ring_cache_ensure() {
  if (!history_use_nvs()) return false;
  if (g_historyRingCache.valid) return true;
  g_historyRingCache.valid = history_nvs_load_blob(g_historyRingCache.slots);
  return g_historyRingCache.valid;
}

void history_read_slot(int ringIndex, long &ch1ImportWh, long &ch1ExportWh, long &ch2ImportWh, long &ch2ExportWh) {
  if (history_use_nvs()) {
    if (!history_ring_cache_ensure() || ringIndex < 0 ||
        ringIndex >= static_cast<int>(g_historyRingCache.slots.size())) {
      ch1ImportWh = ch1ExportWh = ch2ImportWh = ch2ExportWh = 0;
      return;
    }
    const DailyMetricsSlot &slot = g_historyRingCache.slots[ringIndex];
    ch1ImportWh = slot.ch1ImportWh;
    ch1ExportWh = slot.ch1ExportWh;
    ch2ImportWh = slot.ch2ImportWh;
    ch2ExportWh = slot.ch2ExportWh;
    return;
  }
  ch1ImportWh = EEPROM.readLong(metric_addr_for(ringIndex, 0));
  ch1ExportWh = EEPROM.readLong(metric_addr_for(ringIndex, 1));
  ch2ImportWh = EEPROM.readLong(metric_addr_for(ringIndex, 2));
  ch2ExportWh = EEPROM.readLong(metric_addr_for(ringIndex, 3));
}

void history_write_slot(int ringIndex, long ch1ImportWh, long ch1ExportWh, long ch2ImportWh, long ch2ExportWh) {
  if (history_use_nvs()) {
    if (!history_ring_cache_ensure() || ringIndex < 0 || ringIndex >= static_cast<int>(g_historyRingCache.slots.size())) {
      return;
    }
    DailyMetricsSlot slot = {static_cast<int32_t>(ch1ImportWh), static_cast<int32_t>(ch1ExportWh),
                             static_cast<int32_t>(ch2ImportWh), static_cast<int32_t>(ch2ExportWh)};
    g_historyRingCache.slots[ringIndex] = slot;
    g_historyRingCache.valid = true;
    history_mark_nvs_pending();
    return;
  }
  EEPROM.writeLong(metric_addr_for(ringIndex, 0), ch1ImportWh);
  EEPROM.writeLong(metric_addr_for(ringIndex, 1), ch1ExportWh);
  EEPROM.writeLong(metric_addr_for(ringIndex, 2), ch2ImportWh);
  EEPROM.writeLong(metric_addr_for(ringIndex, 3), ch2ExportWh);
}

template <size_t N>
int eeprom_read_str_into(int address, BalansunStr<N> &out) {
  size_t i = 0;
  char c = '\0';
  do {
    c = static_cast<char>(EEPROM.read(address + static_cast<int>(i)));
    if (i < N - 1) {
      out.data[i] = c;
    }
    i++;
  } while (c != '\0');
  out.data[N - 1] = '\0';
  return address + static_cast<int>(i);
}

template <size_t N>
void eeprom_write_str_at(int address, const BalansunStr<N> &src) {
  EEPROM.writeString(address, src.c_str());
}

bool parse_ddmmyyyy_to_iso(const String &ddmmyyyy, String &isoOut) {
  if (ddmmyyyy.length() != 8) return false;
  const int d = ddmmyyyy.substring(0, 2).toInt();
  const int m = ddmmyyyy.substring(2, 4).toInt();
  const int y = ddmmyyyy.substring(4, 8).toInt();
  if (d < 1 || d > 31 || m < 1 || m > 12 || y < 1970) return false;
  char out[16];
  snprintf(out, sizeof(out), "%04d-%02d-%02d", y, m, d);
  isoOut = String(out);
  return true;
}

} // namespace

static void extension_fields_to_globals(const EepromExtensionFields &f) {
  PmqttTopic.assign(f.pmqttTopic.c_str());
  PmqttSchema.assign(f.pmqttSchema.c_str());
  PmqttBindingsJson.assign(f.pmqttBindingsJson.c_str());
  if (PmqttBindingsJson.empty()) PmqttBindingsJson = "[]";
  JsyMk333SerialBaud = f.jsyMk333SerialBaud;
  if (f.victronGxPersistPresent) {
    victron_broker_ip = f.victronBrokerIp;
    VictronPortalId.assign(f.victronPortalId.c_str());
    victron_battery_device_id = f.victronBatteryDeviceId;
    VictronSurplusMode mode = VictronSurplusMode::BatteryCharge;
    if (f.victronSurplusMode == 1) {
      mode = VictronSurplusMode::GridExport;
    } else if (f.victronSurplusMode == 2) {
      mode = VictronSurplusMode::CombinedMax;
    }
    VictronSurplusModeWire = balansun_victron_surplus_mode_wire(mode);
    victron_grid_phases = f.victronGridPhases < 1 ? 1 : f.victronGridPhases;
  }
  ext_peer_port = f.ext_peer_port;
  ext_peer_path.assign(f.ext_peer_path.c_str());
  if (ext_peer_path.empty()) {
    ext_peer_path = "/api/v1/measurements";
  }
  ext_peer_protocol = "json";
  arduinoOtaPassword.assign(f.arduinoOtaPassword.c_str());
  httpApiPassword.assign(f.httpApiPassword.c_str());
  httpCorsEnabled = f.httpCorsEnabled;
  pwmGpio = f.pwmGpio;
  if (f.pwmMode == 1) {
    pwmMode = "follow_triac";
  } else if (f.pwmMode == 2) {
    pwmMode = "independent";
  } else {
    pwmMode = "off";
  }
  pwmDutyPercent = f.pwmDutyPercent;
  pwmInverted = f.pwmInverted;
  fleetTrustKey.assign(f.fleetTrustKey.c_str());
  tempoRteEnabled = f.tempoRteEnabled;
  if (!f.tempoRteLtarfCache.empty()) LTARF.assign(f.tempoRteLtarfCache.c_str());
  STGEt.assign(f.tempoRteStgeCache.c_str());
  rte_today = f.tempoRteJourCache.empty() ? kTempoRteLabelUndefined : f.tempoRteJourCache.c_str();
  rte_tomorrow =
      f.tempoRteDemainCache.empty() ? kTempoRteLabelUndefined : f.tempoRteDemainCache.c_str();
  tempoRteLastFetchEpoch = f.tempoRteLastFetchEpoch;
  expert_regulation_mode = f.expertRegulationMode;
  regulation_gain = f.regulationGain;
  if (regulation_gain < 1) regulation_gain = 1;
  if (f.regulationPersistPresent) {
    for (int i = 0; i < kMaxRoutingActions; i++) {
      load_channels[i].Kp = f.actionRegCoeffs[i].kp;
      load_channels[i].Ki = f.actionRegCoeffs[i].ki > 0 ? f.actionRegCoeffs[i].ki : 4;
      load_channels[i].Kd = f.actionRegCoeffs[i].kd;
      load_channels[i].PID = f.actionRegCoeffs[i].pid;
    }
  }
  vacationEnabled = f.vacationEnabled;
  vacationEndEpoch = f.vacationEndEpoch;
  maxRoutedW = f.maxRoutedW;
  mqttJsonCommands = f.mqttJsonCommands;
  triacOffWhenSourceStale = f.triacOffWhenSourceStale;
  triacBackoffWhenHeaterIdle = f.triacBackoffWhenHeaterIdle;
  if (f.legacyLoadProfileBlockPresent && !f.loadProfilePersist.empty()) {
    const LoadProfile migrated = balansun_load_profile_from_wire(f.loadProfilePersist.c_str());
    loadProfileWire.assign(balansun_load_profile_wire(migrated));
  }
  for (int i = 0; i < kMaxRoutingActions; i++) {
    actionDailyCapWh[i] = f.actionDailyCapWh[i];
    actionCapHit[i] = false;
  }
  ApiAccessTokenEntry loaded[kApiAccessTokenMax];
  const int n = f.apiAccessTokenCount > kApiAccessTokenMax ? kApiAccessTokenMax : f.apiAccessTokenCount;
  for (int i = 0; i < n; i++) {
    loaded[i].id = f.apiAccessTokens[i].id;
    loaded[i].label = f.apiAccessTokens[i].label;
    loaded[i].token_hex = f.apiAccessTokens[i].token_hex;
  }
  api_access_tokens_load(loaded, n);
  if (f.statusLedPersistPresent) {
    statusLedPersistPresent = true;
    statusLedMode = f.statusLedMode;
    statusLedGpioActivity = f.statusLedGpioActivity;
    statusLedGpioRegulation = f.statusLedGpioRegulation;
    statusLedRgbGpio = f.statusLedRgbGpio;
    statusLedActiveLow = f.statusLedActiveLow;
    statusLedColorActivity = StatusLedRgb(f.statusLedColorActivityR, f.statusLedColorActivityG, f.statusLedColorActivityB);
    statusLedColorRegulation = StatusLedRgb(f.statusLedColorRegulationR, f.statusLedColorRegulationG,
                                            f.statusLedColorRegulationB);
  }
  if (f.statusLedAdvPersistPresent) {
    statusLedAdvPersistPresent = true;
    statusLedColorReboot =
        StatusLedRgb(f.statusLedColorRebootR, f.statusLedColorRebootG, f.statusLedColorRebootB);
    statusLedColorAp = StatusLedRgb(f.statusLedColorApR, f.statusLedColorApG, f.statusLedColorApB);
  }
  balansun_temperature_load_extension_fields(f);
}

static EepromExtensionFields extension_fields_from_globals() {
  EepromExtensionFields f;
  f.pmqttTopic = std::string(PmqttTopic.c_str());
  f.pmqttSchema = std::string(PmqttSchema.c_str());
  f.pmqttBindingsJson = std::string(PmqttBindingsJson.c_str());
  f.jsyMk333SerialBaud = JsyMk333SerialBaud;
  f.victronGxPersistPresent = true;
  f.victronBrokerIp = static_cast<uint32_t>(victron_broker_ip);
  f.victronPortalId = std::string(VictronPortalId.c_str());
  f.victronBatteryDeviceId = victron_battery_device_id;
  {
    VictronSurplusMode mode = VictronSurplusMode::BatteryCharge;
    balansun_victron_surplus_mode_from_wire(VictronSurplusModeWire.c_str(), mode);
    f.victronSurplusMode = static_cast<uint8_t>(mode);
  }
  f.victronGridPhases = victron_grid_phases < 1 ? 1 : victron_grid_phases;
  f.ext_peer_port = static_cast<uint16_t>(ext_peer_port);
  f.ext_peer_path = std::string(ext_peer_path.c_str());
  f.ext_peer_protocol_mode = 1;
  f.arduinoOtaPassword = std::string(arduinoOtaPassword.c_str());
  f.httpApiPassword = std::string(httpApiPassword.c_str());
  f.httpCorsEnabled = httpCorsEnabled;
  f.pwmGpio = static_cast<int8_t>(pwmGpio);
  if (pwmMode == "follow_triac") {
    f.pwmMode = 1;
  } else if (pwmMode == "independent") {
    f.pwmMode = 2;
  } else {
    f.pwmMode = 0;
  }
  f.pwmDutyPercent = static_cast<uint8_t>(pwmDutyPercent > 100 ? 100 : (pwmDutyPercent < 0 ? 0 : pwmDutyPercent));
  f.pwmInverted = pwmInverted;
  f.statusLedPersistPresent = statusLedPersistPresent;
  f.statusLedMode = statusLedMode;
  f.statusLedGpioActivity = statusLedGpioActivity;
  f.statusLedGpioRegulation = statusLedGpioRegulation;
  f.statusLedRgbGpio = statusLedRgbGpio;
  f.statusLedActiveLow = statusLedActiveLow;
  f.statusLedColorActivityR = statusLedColorActivity.r;
  f.statusLedColorActivityG = statusLedColorActivity.g;
  f.statusLedColorActivityB = statusLedColorActivity.b;
  f.statusLedColorRegulationR = statusLedColorRegulation.r;
  f.statusLedColorRegulationG = statusLedColorRegulation.g;
  f.statusLedColorRegulationB = statusLedColorRegulation.b;
  f.statusLedAdvPersistPresent = statusLedAdvPersistPresent;
  f.statusLedColorRebootR = statusLedColorReboot.r;
  f.statusLedColorRebootG = statusLedColorReboot.g;
  f.statusLedColorRebootB = statusLedColorReboot.b;
  f.statusLedColorApR = statusLedColorAp.r;
  f.statusLedColorApG = statusLedColorAp.g;
  f.statusLedColorApB = statusLedColorAp.b;
  balansun_temperature_store_extension_fields(f);
  f.fleetTrustKey = std::string(fleetTrustKey.c_str());
  f.tempoRteEnabled = tempoRteEnabled;
  f.tempoRteLtarfCache = std::string(LTARF.c_str());
  f.tempoRteStgeCache = std::string(STGEt.c_str());
  f.tempoRteJourCache = std::string(rte_today.c_str());
  f.tempoRteDemainCache = std::string(rte_tomorrow.c_str());
  f.tempoRteLastFetchEpoch = tempoRteLastFetchEpoch;
  f.expertRegulationMode = expert_regulation_mode;
  f.regulationGain = regulation_gain;
  f.regulationPersistPresent = true;
  for (int i = 0; i < kMaxRoutingActions; i++) {
    f.actionRegCoeffs[i].kp = load_channels[i].Kp;
    f.actionRegCoeffs[i].ki = load_channels[i].Ki;
    f.actionRegCoeffs[i].kd = load_channels[i].Kd;
    f.actionRegCoeffs[i].pid = load_channels[i].PID;
  }
  f.haSitePersistPresent = true;
  f.vacationEnabled = vacationEnabled;
  f.vacationEndEpoch = vacationEndEpoch;
  f.maxRoutedW = maxRoutedW;
  f.mqttJsonCommands = mqttJsonCommands;
  f.triacOffWhenSourceStale = triacOffWhenSourceStale;
  f.triacBackoffWhenHeaterIdle = triacBackoffWhenHeaterIdle;
  f.loadProfilePersist = std::string(loadProfileWire.c_str());
  for (int i = 0; i < kMaxRoutingActions; i++) {
    f.actionDailyCapWh[i] = actionDailyCapWh[i];
  }
  char *actionsScratch = balansun_actions_eeprom_json_scratch();
  if (actionsScratch) {
    const size_t n =
        balansun_actions_serialize_eeprom_json(actionsScratch, balansun_actions_eeprom_json_scratch_cap());
    if (n > 0) {
      f.actionsJson.assign(actionsScratch, n);
      f.actionsJsonPresent = true;
    } else {
      f.actionsJson.clear();
      f.actionsJsonPresent = false;
    }
  } else {
    const String actionsJson = balansun_actions_serialize_eeprom_json();
    f.actionsJson = std::string(actionsJson.c_str());
    f.actionsJsonPresent = !f.actionsJson.empty();
  }
  ApiAccessTokenEntry entries[kApiAccessTokenMax];
  int tokCount = 0;
  api_access_tokens_to_eeprom(entries, tokCount);
  f.apiAccessTokenCount = static_cast<uint8_t>(tokCount);
  for (int i = 0; i < tokCount && i < EepromExtensionFields::kApiAccessTokenStoredMax; i++) {
    f.apiAccessTokens[i].id = entries[i].id;
    f.apiAccessTokens[i].label = entries[i].label;
    f.apiAccessTokens[i].token_hex = entries[i].token_hex;
  }
  return f;
}

static int eeprom_read_extension(int address) {
  arduinoOtaPassword.clear();
  httpApiPassword.clear();
  api_access_tokens_clear();
  PmqttTopic.clear();
  PmqttSchema = "Pw";
  PmqttBindingsJson = "[]";
  JsyMk333SerialBaud = 9600;
  ext_peer_port = 80;
  ext_peer_path = "/api/v1/measurements";
  EepromExtensionFields fields;
  auto &be = storage_eeprom_arduino_backend();
  address = storage_eeprom_extension_read(
      address, be, fields, [](int a) { return balansun_mains_profile_read_from_eeprom(a); });
  if (!fields.actionsJsonPresent) {
    // Current images keep only an empty marker in EEPROM; the JSON lives in its own NVS key.
    std::string json;
    if (balansun_actions_json_nvs_load(json) && !json.empty()) {
      fields.actionsJson = json;
      fields.actionsJsonPresent = true;
    }
  }
  extension_fields_to_globals(fields);
  if (fields.actionsJsonPresent && !fields.actionsJson.empty()) {
    String err;
    if (!balansun_actions_load_eeprom_json(String(fields.actionsJson.c_str()), err)) {
      Serial.println("EEPROM actions JSON load: " + err);
    }
  }
  return address;
}

static int eeprom_write_extension(int address) {
  const EepromExtensionFields fields = extension_fields_from_globals();
  auto &be = storage_eeprom_arduino_backend();
  bool truncated = false;
  const int end = storage_eeprom_extension_write(
      address, be, fields,
      [](int a) {
        int out = a;
        balansun_mains_profile_persist_to_eeprom(a, &out);
        return out;
      },
      &truncated);
  if (!truncated) {
    // The actions JSON is not in the EEPROM tail: save it to its own NVS key. A set that could
    // not be serialized (too large) or saved must fail the persist, not vanish at reboot.
    if (!fields.actionsJsonPresent ||
        !balansun_actions_json_nvs_save(fields.actionsJson.data(), fields.actionsJson.size())) {
      Serial.println("WARNING: actions JSON not saved (too large or NVS full)");
      truncated = true;
    }
  }
  RomPersistTruncated = truncated;
  if (truncated) {
    Serial.println("WARNING: EEPROM config over capacity — trailing settings not saved");
    Debug.println("WARNING: EEPROM config over capacity — trailing settings not saved");
  }
  return end;
}

static void Calibration(int address);

/** Subclass to init the in-RAM EEPROM image without allocating a ~4 KB legacy NVS blob. */
class BalansunEepromRamAccess : public EEPROMClass {
public:
  bool beginRamOnly(size_t size) {
    end();
    if (size == 0) return false;
    _data = static_cast<uint8_t *>(malloc(size));
    if (!_data) return false;
    memset(_data, 0xFF, size);
    _size = size;
    _dirty = false;
    const esp_err_t res = nvs_open(_name, NVS_READWRITE, &_handle);
    if (res != ESP_OK) {
      free(_data);
      _data = nullptr;
      _size = 0;
      return false;
    }
    return true;
  }
};

static bool balansun_eeprom_begin_migrated(void) {
  balansun_config_store_reclaim_legacy_nvs();
  auto *eeprom = reinterpret_cast<BalansunEepromRamAccess *>(&EEPROM);
  return eeprom->beginRamOnly(static_cast<size_t>(EEPROM_SIZE));
}

// Commit only the per-domain NVS keys that changed (Phase 2), instead of EEPROM.commit()
// which rewrites the whole 4 KB blob. Operates on the in-RAM image owned by EEPROM.
static bool balansun_eeprom_commit(void) {
  const uint8_t mask =
      kBalansunConfigDomainHist | kBalansunConfigDomainAnchor;
  const bool ok = balansun_config_store_commit(EEPROM.getDataPtr(), EEPROM.length(), mask);
  if (!ok) {
    Serial.println("WARNING: config store commit failed — settings may not survive reboot");
    Debug.println("WARNING: config store commit failed — settings may not survive reboot");
  }
  return ok;
}

void eepromInit(void) {
  bool begun = false;
  if (balansun_config_store_domains_ready()) {
    // Migrated: RAM image from balansun_cfg only — do not reserve another 4 KB "eeprom" NVS blob.
    begun = balansun_eeprom_begin_migrated();
  } else {
    if (balansun_config_store_any_domain_present()) {
      balansun_config_store_reclaim_legacy_nvs();
    }
    if (!EEPROM.begin(EEPROM_SIZE)) {
      Serial.println(F("EEPROM begin failed — reclaiming legacy eeprom NVS"));
      Debug.println(F("EEPROM begin failed — reclaiming legacy eeprom NVS"));
      balansun_config_store_reclaim_legacy_nvs();
      delay(50);
    }
    if (!EEPROM.begin(EEPROM_SIZE)) {
      Serial.println("Failed to initialise EEPROM");
      Serial.println("Restarting...");
      Debug.println("Failed to initialise EEPROM");
      Debug.println("Restarting...");
      delay(10000);
      ESP.restart();
    }
    begun = true;
  }
  if (!begun || EEPROM.getDataPtr() == nullptr || EEPROM.length() < EEPROM_SIZE) {
    Serial.println("Failed to initialise EEPROM");
    Serial.println("Restarting...");
    Debug.println("Failed to initialise EEPROM");
    Debug.println("Restarting...");
    delay(10000);
    ESP.restart();
  }
  // Overlay the in-RAM image from per-domain NVS keys (or migrate the legacy blob on first boot).
  balansun_config_store_load(EEPROM.getDataPtr(), EEPROM.length());
  if (balansun_config_store_domains_ready()) {
    balansun_config_store_reclaim_legacy_nvs();
  }
}

void eepromClearConsumptionHistory() {
  int Adr_SoutInjec = adr_HistoAn;
  for (int i = 0; i < (kEepromAdrTriacImportJ0 - adr_HistoAn) / 4; i++) {
    EEPROM.writeLong(Adr_SoutInjec, 0);
    Adr_SoutInjec += 4;
  }
  EEPROM.writeULong(kEepromAdrTriacImportJ0, 0);
  EEPROM.writeULong(adr_E_T_injecte0, 0);
  EEPROM.writeULong(kEepromAdrHouseImportJ0, 0);
  EEPROM.writeULong(adr_E_M_injecte0, 0);
  EEPROM.writeString(adr_currentDateStr, "");
  EEPROM.writeUShort(adr_lastStockConso, 0);
  balansun_eeprom_commit();
  intraday_day_nvs_clear();
  currentDateStr.clear();
  idxPromDuJour = 0;
  // ponytail: RAM anchors, floors and CH2 integration made the daily tick restore today's totals.
  EAS_T_J0 = 0;
  EAI_T_J0 = 0;
  EAS_M_J0 = 0;
  EAI_M_J0 = 0;
  balansun_daily_energy_reset_day_floors();
  balansun_ch2_integrated_set(0, 0);
  if (history_use_nvs()) {
    history_nvs_clear_slots(history_days_capacity());
    history_ring_cache_invalidate();
    g_historyNvsPendingCommit = false;
  }
}

void eepromLoadMorningDayEnergy(void) {
  EAS_T_J0 = EEPROM.readULong(kEepromAdrTriacImportJ0);  //Triac
  EAI_T_J0 = EEPROM.readULong(adr_E_T_injecte0);
  EAS_M_J0 = EEPROM.readULong(kEepromAdrHouseImportJ0);  // house day anchor
  EAI_M_J0 = EEPROM.readULong(adr_E_M_injecte0);
  eeprom_read_str_into(adr_currentDateStr, currentDateStr);
  idxPromDuJour = EEPROM.readUShort(adr_lastStockConso);
  const int cap = history_days_capacity();
  if (cap > 0) idxPromDuJour = (idxPromDuJour + cap) % cap;
  long restored_h1i = 0;
  long restored_h1e = 0;
  long restored_ch2i = 0;
  long restored_ch2e = 0;
  long restored_ch2ii = 0;
  long restored_ch2ie = 0;
  long restored_ch2fi = 0;
  long restored_ch2fe = 0;
  if (intraday_day_nvs_load(currentDateStr.c_str(), &restored_h1i, &restored_h1e, &restored_ch2i,
                            &restored_ch2e, &restored_ch2ii, &restored_ch2ie, &restored_ch2fi,
                            &restored_ch2fe)) {
    // Seed integration from the published day value so it never lags it (and older NVS has no ch2ii).
    balansun_ch2_integrated_set(static_cast<double>(restored_ch2ii > restored_ch2i ? restored_ch2ii : restored_ch2i),
                                static_cast<double>(restored_ch2ie > restored_ch2e ? restored_ch2ie : restored_ch2e));
    g_day_floor_house_import_wh = restored_h1i;
    g_day_floor_house_export_wh = restored_h1e;
    // Register floors come from their own keys; ch2i/ch2e are the published (maybe integrated) values.
    g_day_floor_second_import_wh = restored_ch2fi;
    g_day_floor_second_export_wh = restored_ch2fe;
    house_day_energy_import_wh = restored_h1i;
    house_day_energy_export_wh = restored_h1e;
    second_day_energy_import_wh = restored_ch2i;
    second_day_energy_export_wh = restored_ch2e;
  }
  // ponytail: do not bump cumulative to J0 before first meter read — zeros day export at boot.
}

void eepromPersistDayAnchors(void) {
  EEPROM.writeULong(kEepromAdrTriacImportJ0, EAS_T_J0);
  EEPROM.writeULong(adr_E_T_injecte0, EAI_T_J0);
  EEPROM.writeULong(kEepromAdrHouseImportJ0, EAS_M_J0);
  EEPROM.writeULong(adr_E_M_injecte0, EAI_M_J0);
  eeprom_write_str_at(adr_currentDateStr, currentDateStr);
  balansun_eeprom_commit();
}


void balansun_on_clock_tick() {
  if (time_sync_valid) {
    //Time Update / de l'heure
    time_t timestamp = time(NULL);
    char clockBuf[MAX_SIZE_T];
    char dayBuf[16];
    struct tm *pTime = localtime(&timestamp);
    strftime(clockBuf, sizeof(clockBuf), "%d/%m/%Y %H:%M:%S", pTime);
    sync_clock_str.assign(clockBuf);
    strftime(dayBuf, sizeof(dayBuf), "%d%m%Y", pTime);
    char hourBuf[8];
    strftime(hourBuf, sizeof(hourBuf), "%H", pTime);
    int hour = String(hourBuf).toInt();
    char minuteBuf[8];
    strftime(minuteBuf, sizeof(minuteBuf), "%M", pTime);
    int minute = String(minuteBuf).toInt();
    wall_clock_decihours = hour * 100 + minute * 10 / 6;
    if (!currentDateStr.equals(dayBuf)) {  // Midnight rollover
      if (!currentDateStr.empty() && !meter_reading_valid) {
        // ponytail: retry on a later tick — advancing the date without persisting lost the day's slot
        // and left a stale EEPROM date that later triggered a bogus mid-day rollover after reboot.
        return;
      }
      const bool firstDay = currentDateStr.empty();
      if (!firstDay) {
        // ponytail: no Serial2 poll from core 1 here — it raced the core 0 JSY poll and usually failed,
        // which skipped the rollover. Use the last values polled by the metering task.
        const int cap = history_days_capacity();
        // Persist complete CH1/CH2 day metrics in the finished day's slot (readers treat slot
        // idxPromDuJour as "today"), then advance one slot per elapsed day and clear the days the
        // device missed and the new day (one step per date change shifted every older day).
        long prevDay = 0;
        long newDay = 0;
        const bool daysKnown =
            balansun_ddmmyyyy_days(currentDateStr.c_str(), prevDay) && balansun_ddmmyyyy_days(dayBuf, newDay);
        const int steps = balansun_history_rollover_steps(daysKnown ? newDay - prevDay : 1, cap);
        const long ch1Import = long(house_day_energy_import_wh);
        const long ch1Export = long(house_day_energy_export_wh);
        const long ch2Import = long(second_day_energy_import_wh);
        const long ch2Export = long(second_day_energy_export_wh);
        int idxToday = idxPromDuJour;
        const int finishedSlot = balansun_history_rollover(idxToday, cap, steps);
        history_write_slot(finishedSlot, ch1Import, ch1Export, ch2Import, ch2Export);
        for (int k = 1; k <= steps; k++) history_write_slot((finishedSlot + k) % cap, 0, 0, 0, 0);
        idxPromDuJour = idxToday;
        // J0 = 0 when a counter has no reading yet: balansun_daily_energy_wh anchors on the first one.
        EEPROM.writeULong(kEepromAdrTriacImportJ0, second_energy_import_wh > 0 ? long(second_energy_import_wh) : 0);
        EEPROM.writeULong(adr_E_T_injecte0, second_energy_export_wh > 0 ? long(second_energy_export_wh) : 0);
        EEPROM.writeULong(kEepromAdrHouseImportJ0, house_energy_import_wh > 0 ? long(house_energy_import_wh) : 0);
        EEPROM.writeULong(adr_E_M_injecte0, house_energy_export_wh > 0 ? long(house_energy_export_wh) : 0);
        BalansunStr<BALANSUN_DATE_DDMMYYYY_MAX> dayStamp;
        dayStamp.assign(dayBuf);
        eeprom_write_str_at(adr_currentDateStr, dayStamp);
        EEPROM.writeUShort(adr_lastStockConso, idxPromDuJour);
        balansun_eeprom_commit();
        intraday_day_nvs_clear();
        eepromLoadMorningDayEnergy();
        balansun_daily_energy_reset_day_floors();
        balansun_ch2_integrated_set(0, 0);
        house_day_energy_import_wh = 0;
        house_day_energy_export_wh = 0;
        second_day_energy_import_wh = 0;
        second_day_energy_export_wh = 0;
      }
      currentDateStr.assign(dayBuf);
      // ponytail: the first date (fresh install / history reset) stayed in RAM only, so a reboot that
      // day no longer matched the intraday NVS and restarted the day at 0.
      if (firstDay) eepromPersistDayAnchors();
    }
  }
}
String eepromFormatYearlyEnergyHistory(void) {
  String S = "";
  const int cap = history_days_capacity();
  for (int i = 0; i < cap; i++) {
    const int iS = balansun_history_ring_index(idxPromDuJour, i, cap);
    long ch1Import = 0, ch1Export = 0, ch2Import = 0, ch2Export = 0;
    history_read_slot(iS, ch1Import, ch1Export, ch2Import, ch2Export);
    const long delta = ch1Import - ch1Export;
    S += String(delta) + ",";
  }
  return S;
}

int eepromHistoryDaysCapacity(void) { return history_days_capacity(); }
int eepromHistoryDaysRetained(void) { return kHistoryDaysRetained; }

bool eepromHistoryReferenceDateIso(String &isoOut) {
  // The ring's own day: the wall clock runs ahead of it while a midnight rollover is pending.
  if (!currentDateStr.empty() && parse_ddmmyyyy_to_iso(String(currentDateStr.c_str()), isoOut)) return true;
  if (time_sync_valid) {
    time_t now = time(NULL);
    struct tm dTm;
#if defined(ESP_PLATFORM)
    localtime_r(&now, &dTm);
#else
    struct tm *pTime = localtime(&now);
    if (!pTime) return false;
    dTm = *pTime;
#endif
    char isoDay[16];
    strftime(isoDay, sizeof(isoDay), "%Y-%m-%d", &dTm);
    isoOut = String(isoDay);
    return true;
  }
  return parse_ddmmyyyy_to_iso(String(currentDateStr.c_str()), isoOut);
}

bool eepromHistoryReadDailyMetrics(
    int logicalDayIdx,
    long &ch1ImportWh,
    long &ch1ExportWh,
    long &ch2ImportWh,
    long &ch2ExportWh) {
  const int cap = history_days_capacity();
  if (logicalDayIdx < 0 || logicalDayIdx >= cap) return false;
  const int ringIdx = balansun_history_ring_index(idxPromDuJour, logicalDayIdx, cap);
  history_read_slot(ringIdx, ch1ImportWh, ch1ExportWh, ch2ImportWh, ch2ExportWh);
  return true;
}

bool balansun_yesterday_daily_metrics(long *houseImportWh,
                                      long *houseExportWh,
                                      long *secondImportWh,
                                      long *secondExportWh) {
  if (!houseImportWh || !houseExportWh || !secondImportWh || !secondExportWh) return false;
  *houseImportWh = 0;
  *houseExportWh = 0;
  *secondImportWh = 0;
  *secondExportWh = 0;
  const int cap = history_days_capacity();
  if (cap < 2) return true;
  long ch1Import = 0;
  long ch1Export = 0;
  long ch2Import = 0;
  long ch2Export = 0;
  if (!eepromHistoryReadDailyMetrics(cap - 2, ch1Import, ch1Export, ch2Import, ch2Export)) {
    return true;
  }
  if (ch1Import < 0) ch1Import = 0;
  if (ch1Export < 0) ch1Export = 0;
  if (ch2Import < 0) ch2Import = 0;
  if (ch2Export < 0) ch2Export = 0;
  *houseImportWh = ch1Import;
  *houseExportWh = ch1Export;
  *secondImportWh = ch2Import;
  *secondExportWh = ch2Export;
  return true;
}

bool eepromHistoryWriteDailyMetrics(
    int logicalDayIdx,
    long ch1ImportWh,
    long ch1ExportWh,
    long ch2ImportWh,
    long ch2ExportWh) {
  const int cap = history_days_capacity();
  if (logicalDayIdx < 0 || logicalDayIdx >= cap) return false;
  const int ringIdx = balansun_history_ring_index(idxPromDuJour, logicalDayIdx, cap);
  history_write_slot(ringIdx, ch1ImportWh, ch1ExportWh, ch2ImportWh, ch2ExportWh);
  return true;
}

bool eepromHistoryImportDailyMetrics(
    const long ch1ImportWh[],
    const long ch1ExportWh[],
    const long ch2ImportWh[],
    const long ch2ExportWh[],
    int count,
    String &err) {
  // Rows are oldest first and the last one is the ring's current day (the caller places them by
  // date). currentDateStr is left as is: setting it to the CSV's last date made the next tick run a
  // rollover that overwrote that day with today's running totals.
  const int cap = history_days_capacity();
  if (count <= 0) {
    err = "csv has no valid data rows";
    return false;
  }
  if (count > cap) {
    err = "csv exceeds retained history capacity";
    return false;
  }
  if (history_use_nvs()) {
    if (!history_ring_cache_ensure() && cap > 0) {
      g_historyRingCache.slots.assign(static_cast<size_t>(cap), DailyMetricsSlot{});
      g_historyRingCache.valid = true;
    } else if (static_cast<int>(g_historyRingCache.slots.size()) != cap) {
      g_historyRingCache.slots.assign(static_cast<size_t>(cap), DailyMetricsSlot{});
      g_historyRingCache.valid = true;
    }
    idxPromDuJour = cap - 1;
    const int startLogical = cap - count;
    for (int i = 0; i < count; i++) {
      const int logical = startLogical + i;
      const int ringIdx = balansun_history_ring_index(idxPromDuJour, logical, cap);
      g_historyRingCache.slots[ringIdx] = DailyMetricsSlot{
          static_cast<int32_t>(ch1ImportWh[i]), static_cast<int32_t>(ch1ExportWh[i]),
          static_cast<int32_t>(ch2ImportWh[i]), static_cast<int32_t>(ch2ExportWh[i])};
      if ((i % 8) == 0) delay(0);
    }
    history_mark_nvs_pending();
    EEPROM.writeUShort(adr_lastStockConso, idxPromDuJour);
    balansun_eeprom_commit();
    return true;
  }
  const int start = cap - count;
  // EEPROM ring: zero once via direct writes (no per-slot NVS saves).
  for (int i = 0; i < cap; i++) {
    EEPROM.writeLong(metric_addr_for(i, 0), 0);
    EEPROM.writeLong(metric_addr_for(i, 1), 0);
    EEPROM.writeLong(metric_addr_for(i, 2), 0);
    EEPROM.writeLong(metric_addr_for(i, 3), 0);
  }
  idxPromDuJour = cap - 1;
  for (int i = 0; i < count; i++) {
    const int logical = start + i;
    if (!eepromHistoryWriteDailyMetrics(
            logical, ch1ImportWh[i], ch1ExportWh[i], ch2ImportWh[i], ch2ExportWh[i])) {
      err = "failed to write history slot";
      return false;
    }
  }
  EEPROM.writeUShort(adr_lastStockConso, idxPromDuJour);
  balansun_eeprom_commit();
  return true;
}
void eepromHistoryServicePendingCommit(void) { (void)history_commit_pending_nvs(); }

bool eepromHistoryHasPendingCommit(void) { return g_historyNvsPendingCommit; }

unsigned long eepromReadLayoutKey() {
  return EEPROM.readULong(adr_ParaActions);
}

static EepromExtensionFields factory_extension_fields() {
  EepromExtensionFields f;
  f.pmqttTopic.clear();
  f.pmqttSchema = "Pw";
  f.pmqttBindingsJson = "[]";
  f.jsyMk333SerialBaud = 9600;
  f.ext_peer_port = 80;
  f.ext_peer_path = "/api/v1/measurements";
  f.ext_peer_protocol_mode = 1;
  f.pwmGpio = -1;
  f.pwmMode = 0;
  f.pwmDutyPercent = 0;
  f.pwmInverted = false;
  f.fleetTrustKey.clear();
  f.arduinoOtaPassword.clear();
  f.httpApiPassword.clear();
  f.httpCorsEnabled = false;
  f.tempoRteEnabled = false;
  f.tempoRteLtarfCache.clear();
  f.tempoRteStgeCache.clear();
  f.tempoRteJourCache.clear();
  f.tempoRteDemainCache.clear();
  f.tempoRteLastFetchEpoch = 0;
  f.expertRegulationMode = 0;
  f.regulationGain = 1;
  f.regulationPersistPresent = false;
  f.haSitePersistPresent = false;
  f.vacationEnabled = false;
  f.vacationEndEpoch = 0;
  f.maxRoutedW = 0;
  f.mqttJsonCommands = false;
  f.triacOffWhenSourceStale = false;
  f.triacBackoffWhenHeaterIdle = false;
  f.legacyLoadProfileBlockPresent = false;
  f.loadProfilePersist = "water_heater_triac";
  f.statusLedPersistPresent = false;
  f.statusLedAdvPersistPresent = false;
  f.actionsJson.clear();
  f.actionsJsonPresent = false;
  f.apiAccessTokenCount = 0;
  return f;
}

void balansun_config_apply_factory_defaults(void) {
  TimeTz = "CET-1CEST-2,M3.5.0/02:00:00,M10.5.0/03:00:00";
  TimeNtp1 = "fr.pool.ntp.org";
  TimeNtp2 = "time.nist.gov";
  ssid.clear();
  password.clear();
  dhcpOn = 1;
  IP_Fixe = 0;
  Gateway = 0;
  subnetMask = 4294967040UL;
  dns = 0;
  Source = BALANSUN_METER_PACK_FACTORY_SOURCE_WIRE;
  Source_data = BALANSUN_METER_PACK_FACTORY_SOURCE_WIRE;
  ext_peer_ip = 0;
  EnphaseUser.clear();
  EnphasePwd.clear();
  meter_channel = "0";
  mqtt_publish_period_sec = 0;
  MQTTIP = 0;
  MQTTPort = 1883;
  MQTTUser.clear();
  MQTTPwd.clear();
  MQTTPrefix = "balansun";
  MQTTdeviceName = "balansun";
  balansun_apply_default_mqtt_device_name(MQTTdeviceName);
  routerName = "Balansun";
  probeSecondName = "Second channel";
  probeHouseName = "House metering";
  temperatureSensorName = "temperature_c";
  CalibU = 1000;
  CalibI = 1000;
  NbActions = 0;
  for (int i = 0; i < kMaxRoutingActions; i++) {
    load_channels[i] = Action(i);
    actionDailyCapWh[i] = 0;
    actionCapHit[i] = false;
  }
  statusLedMode = static_cast<uint8_t>(StatusLedMode::DualGpio);
  statusLedPersistPresent = false;
  statusLedAdvPersistPresent = false;
  statusLedGpioActivity = 18;
  statusLedGpioRegulation = 19;
  statusLedRgbGpio = -1;
  statusLedActiveLow = false;
  statusLedColorActivity = StatusLedRgb(255, 180, 0);
  statusLedColorRegulation = StatusLedRgb(0, 255, 0);
  statusLedColorReboot = StatusLedRgb(255, 0, 0);
  statusLedColorAp = StatusLedRgb(102, 0, 255);
  balansun_mains_set_install_country("FR");
  balansun_mains_set_install_variant("");
  balansun_mains_set_frequency_mode(MainsFrequencyMode::Auto);
  balansun_mains_set_frequency_hz_manual(50);
  balansun_mains_nominal_v_set(230);
  balansun_mains_country_apply("FR", nullptr);
  const BalansunPinMap boardPins = balansun_board_default_pins();
  pinTriacDim = boardPins.triac_dim;
  pinZeroCross = boardPins.zero_cross;
  pinUartRx = boardPins.uart_rx;
  pinUartTx = boardPins.uart_tx;
  pinTempGpio = boardPins.temp;
  pinAnalog0 = boardPins.analog0;
  pinAnalog1 = boardPins.analog1;
  pinAnalog2 = boardPins.analog2;
  hwPinsPersistPresent = false;
  pinMapRebootPending = false;
  extension_fields_to_globals(factory_extension_fields());
  balansun_temperature_init_defaults();
  balansun_active_source_refresh_from_global_string();
  eeprom_layout_key = kEepromLayoutInit;
}

int persistConfigToEeprom();

// Timezone / NTP servers live outside the fixed EEPROM layout: own NVS namespace, written only on change.
static constexpr const char *kTimeNvsNamespace = "balansun_time";

static void time_settings_nvs_load() {
  Preferences prefs;
  if (!prefs.begin(kTimeNvsNamespace, true)) return;
  if (prefs.isKey("tz")) TimeTz = prefs.getString("tz").c_str();
  if (prefs.isKey("ntp1")) TimeNtp1 = prefs.getString("ntp1").c_str();
  if (prefs.isKey("ntp2")) TimeNtp2 = prefs.getString("ntp2").c_str();
  prefs.end();
}

static void time_settings_nvs_save() {
  Preferences prefs;
  if (!prefs.begin(kTimeNvsNamespace, false)) return;
  auto put = [&prefs](const char *key, const char *value) {
    if (!prefs.isKey(key) || prefs.getString(key) != value) prefs.putString(key, value);
  };
  put("tz", TimeTz.c_str());
  put("ntp1", TimeNtp1.c_str());
  put("ntp2", TimeNtp2.c_str());
  prefs.end();
}

void loadConfigFromEeprom() {
  int address = adr_ParaActions;
  eeprom_layout_key = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  address = eeprom_read_str_into(address, ssid);
  address = eeprom_read_str_into(address, password);
  dhcpOn = EEPROM.readByte(address);
  address += sizeof(byte);
  IP_Fixe = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  Gateway = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  subnetMask = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  dns = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  address = eeprom_read_str_into(address, Source);
  {
    const char *canonical = balansun_source_logic_normalize_wire_cstr(Source.c_str());
    if (strcmp(canonical, Source.c_str()) != 0) Source = canonical;
    if (balansun_source_logic_parse_wire(Source.c_str()) == SourceId::Unknown) {
      Source = BALANSUN_METER_PACK_FACTORY_SOURCE_WIRE;
    }
  }
  ext_peer_ip = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  address = eeprom_read_str_into(address, EnphaseUser);
  address = eeprom_read_str_into(address, EnphasePwd);
  address = eeprom_read_str_into(address, meter_channel);
  mqtt_publish_period_sec = EEPROM.readUShort(address);
  address += sizeof(unsigned short);
  MQTTIP = EEPROM.readULong(address);
  address += sizeof(unsigned long);
  MQTTPort = EEPROM.readUShort(address);
  address += sizeof(unsigned short);
  address = eeprom_read_str_into(address, MQTTUser);
  address = eeprom_read_str_into(address, MQTTPwd);
  address = eeprom_read_str_into(address, MQTTPrefix);
  address = eeprom_read_str_into(address, MQTTdeviceName);
  address = eeprom_read_str_into(address, routerName);
  address = eeprom_read_str_into(address, probeSecondName);
  address = eeprom_read_str_into(address, probeHouseName);
  address = eeprom_read_str_into(address, temperatureSensorName);
  CalibU = EEPROM.readUShort(address);
  address += sizeof(unsigned short);
  CalibI = EEPROM.readUShort(address);
  address += sizeof(unsigned short);
  // --- Actions: count in fixed block; channel config in extension JSON (0xE220) ---
  NbActions = EEPROM.readUShort(address);
  address += sizeof(unsigned short);
  // Defaults first: the extension's temperature block then restores the saved slots (enable,
  // labels, pinned addresses) instead of being overwritten by them.
  balansun_temperature_init_defaults();
  address = eeprom_read_extension(address);
  balansun_pins_migrate_eeprom_load();
  balansun_pins_apply_boot();
  balansun_mains_profile_init_from_eeprom();
  time_settings_nvs_load();
  Calibration(address);
  bool actions_repaired = false;
  if (balansun_actions_sanitize_all(&actions_repaired) && actions_repaired) {
    Serial.println("EEPROM actions schedule repaired (invalid periods reset to factory)");
    persistConfigToEeprom();
  }
}
int persistConfigToEeprom() {
  if (eeprom_layout_key != kEepromLayoutInit) {
    eeprom_layout_key = kEepromLayoutInit;
  }
  int address = adr_ParaActions;
  EEPROM.writeULong(address, eeprom_layout_key);
  address += sizeof(unsigned long);
  eeprom_write_str_at(address, ssid);
  address += ssid.length() + 1;
  eeprom_write_str_at(address, password);
  address += password.length() + 1;
  EEPROM.writeByte(address, dhcpOn);
  address += sizeof(byte);
  EEPROM.writeULong(address, IP_Fixe);
  address += sizeof(unsigned long);
  EEPROM.writeULong(address, Gateway);
  address += sizeof(unsigned long);
  EEPROM.writeULong(address, subnetMask);
  address += sizeof(unsigned long);
  EEPROM.writeULong(address, dns);
  address += sizeof(unsigned long);
  eeprom_write_str_at(address, Source);
  address += Source.length() + 1;
  EEPROM.writeULong(address, ext_peer_ip);
  address += sizeof(unsigned long);
  eeprom_write_str_at(address, EnphaseUser);
  address += EnphaseUser.length() + 1;
  eeprom_write_str_at(address, EnphasePwd);
  address += EnphasePwd.length() + 1;
  eeprom_write_str_at(address, meter_channel);
  address += meter_channel.length() + 1;
  EEPROM.writeUShort(address, mqtt_publish_period_sec);
  address += sizeof(unsigned short);
  EEPROM.writeULong(address, MQTTIP);
  address += sizeof(unsigned long);
  EEPROM.writeUShort(address, MQTTPort);
  address += sizeof(unsigned short);
  eeprom_write_str_at(address, MQTTUser);
  address += MQTTUser.length() + 1;
  eeprom_write_str_at(address, MQTTPwd);
  address += MQTTPwd.length() + 1;
  eeprom_write_str_at(address, MQTTPrefix);
  address += MQTTPrefix.length() + 1;
  eeprom_write_str_at(address, MQTTdeviceName);
  address += MQTTdeviceName.length() + 1;
  eeprom_write_str_at(address, routerName);
  address += routerName.length() + 1;
  eeprom_write_str_at(address, probeSecondName);
  address += probeSecondName.length() + 1;
  eeprom_write_str_at(address, probeHouseName);
  address += probeHouseName.length() + 1;
  eeprom_write_str_at(address, temperatureSensorName);
  address += temperatureSensorName.length() + 1;
  EEPROM.writeUShort(address, CalibU);
  address += sizeof(unsigned short);
  EEPROM.writeUShort(address, CalibI);
  address += sizeof(unsigned short);
  EEPROM.writeUShort(address, NbActions);
  address += sizeof(unsigned short);
  address = eeprom_write_extension(address);
  Calibration(address);
  if (RomPersistTruncated) {
    // Committing a cut image would drop the trailing blocks (API tokens, Victron, ...) at the next
    // boot: keep the previous flash image and report the failure to the caller.
    Serial.println(F("EEPROM config over capacity — settings not saved to flash"));
    Debug.println(F("EEPROM config over capacity — settings not saved to flash"));
    return -1;
  }
  balansun_config_store_mark_params_dirty();
  if (!balansun_config_store_commit(EEPROM.getDataPtr(), EEPROM.length(), kBalansunConfigDomainAll)) {
    Serial.println(F("EEPROM config store commit failed — settings not saved to flash"));
    Debug.println(F("EEPROM config store commit failed — settings not saved to flash"));
    return -1;
  }
  time_settings_nvs_save();
  persistence_notify_flushed();
  return address;
}
void Calibration(int address) {
  kV = KV * CalibU / 1000;  //Calibration coefficient to be applied
  kI = KI * CalibI / 1000;
  RomUsedBytes = address;
  P_cent_EEPROM = int(100 * address / EEPROM_SIZE);
  Serial.println("EEPROM used: " + String(P_cent_EEPROM) + "%");
  Debug.println("EEPROM used: " + String(P_cent_EEPROM) + "%");
  if (P_cent_EEPROM >= 90) {
    Serial.println("WARNING: EEPROM usage >= 90% — approaching capacity");
    Debug.println("WARNING: EEPROM usage >= 90% — approaching capacity");
  }
}
