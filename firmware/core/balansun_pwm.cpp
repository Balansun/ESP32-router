/*
 * balansun_pwm.cpp — Apply PwmConfig to LEDC on pwmGpio (follow_triac or independent duty).
 */
#include "balansun_pwm.h"

#include "balansun_globals.h"
#include "triac_api_shim.h"

#include <Arduino.h>

static PwmConfig g_pwm;
static int g_ledc_channel = 0;
static bool g_ledc_ready = false;
static int g_ledc_gpio = -1;  // pin attached to g_ledc_channel, -1 when none

void balansun_pwm_load_from_globals() {
  g_pwm.gpio = pwmGpio;
  if (pwmMode == "follow_triac") {
    g_pwm.mode = PwmMode::FollowTriac;
  } else if (pwmMode == "independent") {
    g_pwm.mode = PwmMode::Independent;
  } else {
    g_pwm.mode = PwmMode::Off;
  }
  g_pwm.duty_percent = pwmDutyPercent;
  g_pwm.inverted = pwmInverted;
}

void balansun_pwm_hw_reinit() {
  balansun_pwm_load_from_globals();
  g_ledc_ready = false;
  const bool enabled = g_pwm.gpio >= 0 && g_pwm.mode != PwmMode::Off;
  // Attaching a pin does not release the previous one: detach it (driven low, like "off") when
  // the output moves or PWM is switched off, or the old GPIO keeps driving the load.
  if (g_ledc_gpio >= 0 && (!enabled || g_ledc_gpio != g_pwm.gpio)) {
    ledcWrite(g_ledc_channel, 0);
    ledcDetachPin((uint8_t)g_ledc_gpio);
    digitalWrite(g_ledc_gpio, LOW);
    g_ledc_gpio = -1;
  }
  if (!enabled) return;
  ledcSetup(g_ledc_channel, 4000, 10);
  if (g_ledc_gpio != g_pwm.gpio) {
    ledcAttachPin((uint8_t)g_pwm.gpio, g_ledc_channel);
    g_ledc_gpio = g_pwm.gpio;
  }
  g_ledc_ready = true;
}

void balansun_pwm_tick(int triac_open_percent) {
  balansun_pwm_load_from_globals();
  const bool enabled = g_pwm.gpio >= 0 && g_pwm.mode != PwmMode::Off;
  // Settings can change from any path (PUT /pwm, PUT/PATCH /config, restore): follow the pin.
  if (enabled ? (!g_ledc_ready || g_ledc_gpio != g_pwm.gpio) : g_ledc_gpio >= 0) {
    balansun_pwm_hw_reinit();
  }
  if (!enabled || !g_ledc_ready) return;
  const int duty = balansun_pwm_logic_effective_duty(g_pwm, triac_open_percent);
  ledcWrite(g_ledc_channel, balansun_pwm_logic_ledc_duty_10bit(duty));
}
