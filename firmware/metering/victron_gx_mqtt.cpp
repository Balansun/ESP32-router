#include "balansun_meter_sources_enable.h"

#if BALANSUN_ENABLE_SOURCE_VictronGx
#include "victron_gx_mqtt.h"

#include "balansun_globals.h"
#include "balansun_pub.h"
#include "balansun_source.h"
#include "api_util.h"
#include "victron_gx_logic.h"

#include <ArduinoJson.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <atomic>
#include <vector>

#if BALANSUN_ENABLE_SOURCE_JSY_MK194
#include "jsy_mk194t_meter.h"
#endif

/*
 * Threading: the PubSubClient is owned by a dedicated FreeRTOS task on core 0 so a slow or
 * unreachable GX broker never blocks the HTTP server / regulation loop on core 1. Other cores
 * only set atomic request flags and read cached scalars.
 */
namespace {

WiFiClient g_victronWifiClient;
PubSubClient g_victronMqtt(g_victronWifiClient);

VictronRawInputs g_raw;
float g_grid_phase_w[3] = {0.0f, 0.0f, 0.0f};
bool g_grid_phase_ok[3] = {false, false, false};
unsigned long g_lastBatteryRxMs = 0;
unsigned long g_lastGridRxMs = 0;
unsigned long g_lastConnectAttemptMs = 0;
unsigned long g_lastKeepaliveMs = 0;
bool g_loggedConnected = false;
bool g_fullRepublishSent = false;
TaskHandle_t g_victronTask = nullptr;
std::atomic<bool> g_resetRequested{false};
std::atomic<bool> g_connectedCached{false};

constexpr unsigned long kConnectBackoffMs = 5000UL;
// ponytail: arduino-esp32 2.x WiFiClient::setTimeout() takes SECONDS (2500 meant ~41 min blocking).
constexpr uint32_t kSocketTimeoutSec = 2;
constexpr unsigned long kKeepaliveMs = 30000UL;
constexpr uint32_t kTaskStack = 5120;
constexpr UBaseType_t kTaskPriority = 3;
constexpr TickType_t kTaskIdleTicks = pdMS_TO_TICKS(10);
// Keepalive refreshes every subscribed value each 30 s, so 75 s without data means the GX is gone.
constexpr unsigned long kDataStaleMs = 75000UL;
bool g_staleApplied = false;

/*
 * Task-local copy of the Victron config. HTTP (core 1) writes the globals and only then sets
 * g_resetRequested; the task copies them when it consumes the flag, so it never reads a string
 * mid-write while subscribing. A copy that races a write is followed by that write's own reset.
 */
struct VictronTaskConfig {
  String portal;
  VictronSurplusMode mode = VictronSurplusMode::BatteryCharge;
  uint8_t phases = 1;
  uint16_t battery_id = 0;
  unsigned long broker_ip = 0;
};
VictronTaskConfig g_cfg;

void snapshot_config(void) {
  g_cfg.portal = VictronPortalId.c_str();
  g_cfg.portal.trim();
  g_cfg.mode = VictronSurplusMode::BatteryCharge;
  balansun_victron_surplus_mode_from_wire(VictronSurplusModeWire.c_str(), g_cfg.mode);
  const uint8_t ph = victron_grid_phases;
  g_cfg.phases = ph < 1 ? 1 : (ph > 3 ? 3 : ph);
  g_cfg.battery_id = victron_battery_device_id;
  g_cfg.broker_ip = victron_broker_ip;
}

bool victron_active(void) { return balansun_active_source_get() == SourceId::VictronGx; }

const String &portal_id(void) { return g_cfg.portal; }

bool broker_configured(void) {
  const String host = ip32ToDotted(g_cfg.broker_ip);
  return host.length() > 0 && host != "0.0.0.0" && portal_id().length() > 0;
}

VictronSurplusMode surplus_mode(void) { return g_cfg.mode; }

bool grid_topics_needed(void) {
  const VictronSurplusMode m = surplus_mode();
  return m == VictronSurplusMode::GridExport || m == VictronSurplusMode::CombinedMax;
}

void recompute_grid_sum(void) {
  g_raw.grid_w = 0.0f;
  g_raw.have_grid = false;
  const uint8_t phases = g_cfg.phases;
  float sum = 0.0f;
  for (uint8_t p = 0; p < phases; p++) {
    if (!g_grid_phase_ok[p]) return;  // a partial sum is not a grid reading
    sum += g_grid_phase_w[p];
  }
  g_raw.grid_w = sum;
  g_raw.have_grid = phases > 0;
}

void apply_surplus_to_globals(void) {
  const VictronHousePower hp = balansun_victron_map_surplus(g_raw, surplus_mode());
  house_active_import_w = hp.active_import_w;
  house_active_export_w = hp.active_export_w;
  house_apparent_import_va = hp.active_import_w;
  house_apparent_export_va = hp.active_export_w;
  meter_reading_valid = true;
  // ponytail: do not touch last_metering_task_ms here — it drives the core 0 JSY poll cadence and a
  // cross-core write made the unsigned delta wrap (back-to-back polls, shifted JSY frames).
  LastVictronMqttMillis = millis();
  g_staleApplied = false;
  BalansunPublishFromGlobals();
}

// GX silent (broker gone, subscription dropped): stop routing on a frozen surplus.
void apply_stale_guard(void) {
  if (g_staleApplied || LastVictronMqttMillis == 0) return;
  if (millis() - LastVictronMqttMillis < kDataStaleMs) return;
  g_staleApplied = true;
  house_active_import_w = 0;
  house_active_export_w = 0;
  house_apparent_import_va = 0;
  house_apparent_export_va = 0;
  Serial.println("Victron MQTT data stale: surplus cleared");
  BalansunPublishFromGlobals();
}

String battery_path(const String &pid) {
  return pid + "/battery/" + String(g_cfg.battery_id) + "/Dc/0/Power";
}

String grid_path(const String &pid, uint8_t phase) {
  return pid + "/system/0/Ac/Grid/L" + String(phase) + "/Power";
}

bool topic_is_battery(const String &topic) { return topic.endsWith("/Dc/0/Power"); }

bool topic_is_grid(const String &topic) { return topic.indexOf("/Ac/Grid/L") >= 0 && topic.endsWith("/Power"); }

void on_victron_message(char *topic, byte *payload, unsigned int length) {
  if (!victron_active()) return;
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) msg += static_cast<char>(payload[i]);
  float value = 0.0f;
  if (!balansun_victron_parse_value_json(std::string(msg.c_str()), value)) return;

  const String topicStr(topic);
  const unsigned long now = millis();
  if (topic_is_battery(topicStr)) {
    g_raw.have_battery = true;
    g_raw.battery_w = value;
    g_lastBatteryRxMs = now;
  } else if (topic_is_grid(topicStr)) {
    if (!grid_topics_needed()) return;
    int phaseIdx = -1;
    // "/Ac/Grid/L" is 10 characters: the phase digit sits right after it.
    const int lpos = topicStr.indexOf("/Ac/Grid/L");
    if (lpos >= 0 && lpos + 10 < static_cast<int>(topicStr.length())) {
      const char phaseChar = topicStr.charAt(lpos + 10);
      if (phaseChar >= '1' && phaseChar <= '3') phaseIdx = phaseChar - '1';
    }
    if (phaseIdx < 0 || phaseIdx > 2) return;
    g_grid_phase_w[phaseIdx] = value;
    g_grid_phase_ok[phaseIdx] = true;
    recompute_grid_sum();
    g_lastGridRxMs = now;
  } else {
    return;
  }
  apply_surplus_to_globals();
}

void subscribe_topics(void) {
  const String &pid = portal_id();
  if (pid.length() == 0) return;
  const String batteryTopic = "N/" + battery_path(pid);
  g_victronMqtt.subscribe(batteryTopic.c_str());
  if (grid_topics_needed()) {
    const uint8_t phases = g_cfg.phases;
    for (uint8_t p = 0; p < 3; p++) {
      g_grid_phase_w[p] = 0.0f;
      g_grid_phase_ok[p] = false;
    }
    g_raw.have_grid = false;
    g_raw.grid_w = 0.0f;
    for (uint8_t p = 1; p <= phases; p++) {
      const String gridTopic = "N/" + grid_path(pid, p);
      g_victronMqtt.subscribe(gridTopic.c_str());
    }
  }
}

void send_keepalive(void) {
  const String &pid = portal_id();
  if (pid.length() == 0) return;
  const String topic = "R/" + pid + "/keepalive";
  // First keepalive asks for a full republish so subscribed values arrive at once; later ones don't.
  const bool suppress = g_fullRepublishSent;
  const char *payload = suppress ? "{\"keepalive-options\":[\"suppress-republish\"]}" : "";
  g_victronMqtt.publish(topic.c_str(), payload);
  if (suppress) {
    // The GX publishes on change only: read requests refresh steady values so freshness holds.
    const String batteryRead = "R/" + battery_path(pid);
    g_victronMqtt.publish(batteryRead.c_str(), "");
    if (grid_topics_needed()) {
      for (uint8_t p = 1; p <= g_cfg.phases; p++) {
        const String gridRead = "R/" + grid_path(pid, p);
        g_victronMqtt.publish(gridRead.c_str(), "");
      }
    }
  }
  g_fullRepublishSent = true;
  g_lastKeepaliveMs = millis();
}

bool ensure_connected(void) {
  if (!victron_active() || !broker_configured()) return false;
  if (g_victronMqtt.connected()) return true;
  const unsigned long now = millis();
  if (g_lastConnectAttemptMs != 0 && (now - g_lastConnectAttemptMs) < kConnectBackoffMs) return false;
  g_lastConnectAttemptMs = now;
  const String host = ip32ToDotted(g_cfg.broker_ip);
  g_victronWifiClient.setTimeout(kSocketTimeoutSec);
  g_victronMqtt.setSocketTimeout(kSocketTimeoutSec);
  g_victronMqtt.setServer(host.c_str(), 1883);
  g_victronMqtt.setCallback(on_victron_message);
  g_victronMqtt.setBufferSize(512);
  String clientId = String(MQTTdeviceName.c_str()) + "-victron";
  if (!g_victronMqtt.connect(clientId.c_str())) {
    if (g_loggedConnected) {
      g_loggedConnected = false;
      Serial.println("Victron MQTT connection failed");
    }
    return false;
  }
  if (!g_loggedConnected) {
    g_loggedConnected = true;
    Serial.print("Victron MQTT connected to ");
    Serial.println(host);
  }
  subscribe_topics();
  g_fullRepublishSent = false;
  send_keepalive();
  return true;
}

void reset_state(void) {
  g_raw = VictronRawInputs{};
  for (int i = 0; i < 3; i++) {
    g_grid_phase_w[i] = 0.0f;
    g_grid_phase_ok[i] = false;
  }
  g_lastBatteryRxMs = 0;
  g_lastGridRxMs = 0;
  g_lastConnectAttemptMs = 0;
  g_loggedConnected = false;
  if (g_victronMqtt.connected()) g_victronMqtt.disconnect();
}

void victron_task(void *arg) {
  (void)arg;
  for (;;) {
    if (g_resetRequested.exchange(false)) {
      snapshot_config();
      reset_state();
    }
    if (!victron_active()) {
      if (g_victronMqtt.connected()) g_victronMqtt.disconnect();
    } else {
      if (ensure_connected()) {
        g_victronMqtt.loop();
        if (millis() - g_lastKeepaliveMs >= kKeepaliveMs) send_keepalive();
      }
      apply_stale_guard();
    }
    g_connectedCached.store(g_victronMqtt.connected());
    vTaskDelay(kTaskIdleTicks);
  }
}

}  // namespace

void victron_gx_mqtt_begin(void) {
  g_resetRequested.store(true);
  if (g_victronTask == nullptr) {
    xTaskCreatePinnedToCore(victron_task, "victron_mqtt", kTaskStack, nullptr, kTaskPriority, &g_victronTask, 0);
  }
}

void victron_gx_mqtt_reconnect(void) {
  // Boot creates the task only when VictronGx is the source: a runtime switch to it starts it here.
  if (victron_active()) {
    victron_gx_mqtt_begin();
  } else {
    g_resetRequested.store(true);
  }
}

void victron_gx_mqtt_service_tick(void) {}

int victron_gx_mqtt_data_age_ms(void) {
  const unsigned long last = LastVictronMqttMillis;
  if (last == 0) return -1;
  return static_cast<int>((millis() - last) & 0x7FFFFFFF);
}

bool victron_gx_mqtt_data_stale(void) {
  if (!victron_active()) return false;
  const int age = victron_gx_mqtt_data_age_ms();
  return age >= 0 && static_cast<unsigned long>(age) >= kDataStaleMs;
}

void victron_gx_mqtt_append_diagnostics(JsonObject doc, int linky_tail_max) {
  (void)linky_tail_max;
  JsonObject vx = doc["victron_gx"].to<JsonObject>();
  vx["broker_ip"] = ip32ToDotted(victron_broker_ip);
  vx["portal_id"] = VictronPortalId.c_str();
  vx["battery_device_id"] = victron_battery_device_id;
  vx["surplus_mode"] = VictronSurplusModeWire.c_str();
  vx["grid_phases"] = victron_grid_phases;
  vx["mqtt_connected"] = g_connectedCached.load();
  vx["data_age_ms"] = victron_gx_mqtt_data_age_ms();
  vx["data_stale"] = victron_gx_mqtt_data_stale();
  if (g_raw.have_battery) vx["battery_power_w"] = g_raw.battery_w;
  if (g_raw.have_grid) vx["grid_power_w"] = g_raw.grid_w;
  if (g_lastBatteryRxMs > 0) {
    vx["battery_last_rx_ms_ago"] = static_cast<int>((millis() - g_lastBatteryRxMs) & 0x7FFFFFFF);
  }
  if (g_lastGridRxMs > 0) {
    vx["grid_last_rx_ms_ago"] = static_cast<int>((millis() - g_lastGridRxMs) & 0x7FFFFFFF);
  }
#if BALANSUN_ENABLE_SOURCE_JSY_MK194
  jsy_mk194t_append_energy_diagnostics(doc);
#endif
}

#else /* !BALANSUN_ENABLE_SOURCE_VictronGx */

#include "victron_gx_mqtt.h"

void victron_gx_mqtt_begin(void) {}
void victron_gx_mqtt_reconnect(void) {}
void victron_gx_mqtt_service_tick(void) {}
bool victron_gx_mqtt_data_stale(void) { return false; }
int victron_gx_mqtt_data_age_ms(void) { return -1; }
void victron_gx_mqtt_append_diagnostics(JsonObject, int) {}

#endif
