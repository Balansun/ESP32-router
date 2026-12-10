#pragma once

#include <cstddef>
#include <string>

/**
 * Sidecar NVS storage for the actions JSON: its size varies with the number of actions and
 * periods and can exceed the EEPROM extension tail, which then keeps only an empty marker.
 */
bool balansun_actions_json_nvs_save(const char *json, size_t len);
bool balansun_actions_json_nvs_load(std::string &out);
