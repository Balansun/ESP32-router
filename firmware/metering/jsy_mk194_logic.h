#pragma once

/* jsy_mk194_logic.h — Modbus RTU frame parse for JSY-MK-194T (JsyMk194). Host-testable. */

#include <cstdint>

struct JsyMk194Reading {
  float voltage_second_v = 0;
  float current_second_a = 0;
  int power_second_w = 0;
  long energy_import_wh = 0;
  float pf_second = 0;
  long energy_export_wh = 0;
  float frequence_hz = 50;
  int sens_1 = 0;
  int sens_2 = 0;
  int pva_t = 0;
  int second_active_import_w = 0;
  int second_active_export_w = 0;
  float voltage_house_v = 0;
  float current_house_a = 0;
  int power_house_w = 0;
  long house_energy_import_wh_wh = 0;
  float pf_house = 0;
  long house_energy_export_wh_wh = 0;
  int house_active_import_w = 0;
  int house_active_export_w = 0;
  int pva_m = 0;
};

constexpr int kJsyMk194FrameLen = 61;

/** Parse 61-byte Modbus RTU response (function 0x03, 14 regs @ 0x48). No CRC check. */
bool jsy_mk194_parse_modbus_frame(const uint8_t *bytes, int len, JsyMk194Reading &out);

/** Modbus RTU CRC16 (poly 0xA001, init 0xFFFF). */
uint16_t jsy_mk194_modbus_crc16(const uint8_t *bytes, int len);

/** True when bytes hold a complete response: header 01 03 38 and matching CRC (low byte first). */
bool jsy_mk194_frame_valid(const uint8_t *bytes, int len);

/**
 * Scan buf for the last valid 61-byte response (late answers can leave a stale or
 * partial frame ahead of the fresh one). Returns offset or -1.
 */
int jsy_mk194_find_valid_frame(const uint8_t *buf, int len);
