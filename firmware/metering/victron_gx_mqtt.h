#pragma once

#include <ArduinoJson.h>

void victron_gx_mqtt_begin(void);
void victron_gx_mqtt_reconnect(void);
void victron_gx_mqtt_service_tick(void);
/** True when VictronGx is active, had data once, and nothing arrived for the stale timeout. */
bool victron_gx_mqtt_data_stale(void);
/** Milliseconds since the last battery/grid value applied, or -1 if none yet. */
int victron_gx_mqtt_data_age_ms(void);
void victron_gx_mqtt_append_diagnostics(JsonObject doc, int linky_tail_max);
