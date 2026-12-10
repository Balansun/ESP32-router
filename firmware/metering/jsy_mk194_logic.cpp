#include "balansun_meter_sources_enable.h"

#if BALANSUN_ENABLE_SOURCE_JSY_MK194

#include "jsy_mk194_logic.h"

bool jsy_mk194_parse_modbus_frame(const uint8_t *bytes, int len, JsyMk194Reading &out) {
  if (!bytes || len != 61) return false;
  // ponytail: registers are unsigned 32-bit; signed shifts turned garbage into negative Wh.
  int64_t les_datas[14] = {0};
  int j = 3;
  for (int i = 0; i < 14; i++) {
    const uint32_t v = (static_cast<uint32_t>(bytes[j]) << 24) | (static_cast<uint32_t>(bytes[j + 1]) << 16) |
                       (static_cast<uint32_t>(bytes[j + 2]) << 8) | static_cast<uint32_t>(bytes[j + 3]);
    les_datas[i] = static_cast<int64_t>(v);
    j += 4;
  }
  out.sens_1 = bytes[27];
  out.sens_2 = bytes[28];
  out.voltage_second_v = static_cast<float>(les_datas[0]) * 0.0001f;
  out.current_second_a = static_cast<float>(les_datas[1]) * 0.0001f;
  out.power_second_w = static_cast<int>(les_datas[2] * 0.0001);
  out.energy_import_wh = static_cast<long>(les_datas[3] * 0.1);
  out.pf_second = static_cast<float>(les_datas[4]) * 0.001f;
  out.energy_export_wh = static_cast<long>(les_datas[5] * 0.1);
  out.frequence_hz = static_cast<float>(les_datas[7]) * 0.01f;
  int pva1 = 0;
  if (out.pf_second > 0) {
    pva1 = static_cast<int>(static_cast<float>(out.power_second_w) / out.pf_second);
  }
  if (out.sens_1 > 0) {
    out.second_active_export_w = out.power_second_w;
    out.second_active_import_w = 0;
    out.pva_t = pva1;
  } else {
    out.second_active_import_w = out.power_second_w;
    out.second_active_export_w = 0;
    out.pva_t = pva1;
  }
  out.voltage_house_v = static_cast<float>(les_datas[8]) * 0.0001f;
  out.current_house_a = static_cast<float>(les_datas[9]) * 0.0001f;
  out.power_house_w = static_cast<int>(les_datas[10] * 0.0001);
  out.house_energy_import_wh_wh = static_cast<long>(les_datas[11] * 0.1);
  out.pf_house = static_cast<float>(les_datas[12]) * 0.001f;
  out.house_energy_export_wh_wh = static_cast<long>(les_datas[13] * 0.1);
  int pva2 = 0;
  if (out.pf_house > 0) {
    pva2 = static_cast<int>(static_cast<float>(out.power_house_w) / out.pf_house);
  }
  if (out.sens_2 > 0) {
    out.house_active_export_w = out.power_house_w;
    out.house_active_import_w = 0;
    out.pva_m = pva2;
  } else {
    out.house_active_import_w = out.power_house_w;
    out.house_active_export_w = 0;
    out.pva_m = pva2;
  }
  return true;
}

uint16_t jsy_mk194_modbus_crc16(const uint8_t *bytes, int len) {
  uint16_t crc = 0xFFFF;
  for (int i = 0; i < len; i++) {
    crc ^= bytes[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001) : static_cast<uint16_t>(crc >> 1);
    }
  }
  return crc;
}

bool jsy_mk194_frame_valid(const uint8_t *bytes, int len) {
  if (!bytes || len < kJsyMk194FrameLen) return false;
  if (bytes[0] != 0x01 || bytes[1] != 0x03 || bytes[2] != 0x38) return false;
  const uint16_t crc = jsy_mk194_modbus_crc16(bytes, kJsyMk194FrameLen - 2);
  return bytes[kJsyMk194FrameLen - 2] == static_cast<uint8_t>(crc & 0xFF) &&
         bytes[kJsyMk194FrameLen - 1] == static_cast<uint8_t>(crc >> 8);
}

int jsy_mk194_find_valid_frame(const uint8_t *buf, int len) {
  if (!buf) return -1;
  for (int off = len - kJsyMk194FrameLen; off >= 0; off--) {
    if (jsy_mk194_frame_valid(buf + off, len - off)) return off;
  }
  return -1;
}

#endif
