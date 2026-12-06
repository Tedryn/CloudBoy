// =============================================================================
// battery.h -- LiPo battery voltage monitoring
// =============================================================================
// Uses the Seeed Studio community-recommended approach:
//   - Two 100k? resistors form a voltage divider (BAT+ -> R1 -> ADC -> R2 -> GND)
//   - analogReadMilliVolts() is used instead of analogRead() because it applies
//     the ESP32's built-in ADC calibration values automatically
//   - 16 samples are averaged to filter out WiFi-induced ADC noise
//
// See: https://wiki.seeedstudio.com/check_battery_voltage/
// =============================================================================

#pragma once
#include <Arduino.h>
#include "config.h"

// Only GPIO1-GPIO20 have an ADC on the ESP32-S3. Reading any other pin (the old default,
// GPIO43 = D6/TX, is one) makes the ESP32 core use uninitialised memory and CRASH the board.
static inline bool battery_pin_valid() { return PIN_BATT_ADC >= 1 && PIN_BATT_ADC <= 20; }

void    battery_init();
float   battery_voltage();   // Returns volts e.g. 3.95, or 0 if disabled
uint8_t battery_percent();   // Returns 0-100, or 0 if disabled
bool    battery_critical();  // True if below 10%
bool    battery_available(); // True if PIN_BATT_ADC is wired and valid

// =============================================================================
void battery_init() {
  if (!battery_pin_valid()) {
    if (PIN_BATT_ADC >= 0) Serial.printf("[Battery] GPIO%d has no ADC - battery monitor disabled\n", (int)PIN_BATT_ADC);
    return;
  }
  // No special attenuation needed -- at 0dB the ADC range is 0-950mV.
  // With our 2:1 divider a full 4.2V battery reads as 2.1V on the pin,
  // which is above 950mV. We need 11dB attenuation (0-3.3V range).
  analogSetPinAttenuation(PIN_BATT_ADC, ADC_11db);
  pinMode(PIN_BATT_ADC, INPUT);
}

bool battery_available() {
  return battery_pin_valid();
}

float battery_voltage() {
  if (!battery_pin_valid()) return 0.0f;

  // Average 16 readings to reduce noise from WiFi activity
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) {
    sum += analogReadMilliVolts(PIN_BATT_ADC);
    delay(1);
  }
  float adc_mv  = sum / 16.0f;
  float batt_mv = adc_mv * (float)BATT_DIVIDER;
  return batt_mv / 1000.0f;
}

uint8_t battery_percent() {
  float v = battery_voltage();
  if (v <= 0)          return 0;
  if (v >= BATT_MAX_V) return 100;
  if (v <= BATT_MIN_V) return 0;
  float pct = ((v - BATT_MIN_V) / (BATT_MAX_V - BATT_MIN_V)) * 100.0f;
  return (uint8_t)constrain(pct, 0, 100);
}

bool battery_critical() {
  return battery_available() && battery_percent() < 10;
}

