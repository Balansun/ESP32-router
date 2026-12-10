#include "balansun_actions_json_nvs.h"

#include <Arduino.h>
#include <Preferences.h>
#include <nvs.h>

#include "storage_eeprom_layout.h"

namespace {
constexpr const char *kNamespace = "balansun_cfg";
constexpr const char *kKey = "actions_json";  // also removed by balansun_config_store_wipe()
constexpr size_t kMaxLen = 16384;            // = actions JSON scratch buffer (actions_api.cpp)
}  // namespace

bool balansun_actions_json_nvs_save(const char *json, size_t len) {
  if (!json || len == 0 || len > kMaxLen) return false;
  Preferences prefs;
  if (!prefs.begin(kNamespace, /*readOnly=*/false)) return false;
  // The 20 KB partition also holds the config domains, Wi-Fi, counters and intraday data: a bigger
  // set must leave room for the params rewrite of the next settings save.
  const size_t stored = prefs.getBytesLength(kKey);
  nvs_stats_t st;
  if (len > stored && nvs_get_stats(nullptr, &st) == ESP_OK &&
      !balansun_actions_json_nvs_fits(st.free_entries, stored, len,
                                      static_cast<size_t>(kEepromSize - kEepromAdrParaActions))) {
    prefs.end();
    return false;
  }
  // NVS skips the flash write when the stored blob is unchanged.
  const size_t wrote = prefs.putBytes(kKey, json, len);
  prefs.end();
  return wrote == len;
}

bool balansun_actions_json_nvs_load(std::string &out) {
  out.clear();
  Preferences prefs;
  if (!prefs.begin(kNamespace, /*readOnly=*/true)) return false;
  const size_t stored = prefs.getBytesLength(kKey);
  if (stored == 0 || stored > kMaxLen) {
    prefs.end();
    return false;
  }
  out.resize(stored);
  const size_t n = prefs.getBytes(kKey, &out[0], stored);
  prefs.end();
  if (n != stored) {
    out.clear();
    return false;
  }
  return true;
}
