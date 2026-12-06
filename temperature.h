// =============================================================================
// temperature.h -- ESP32S3 internal chip temperature sensor
// =============================================================================
// Compatible with ESP32 Arduino core 2.x (recommended for this project).
//
// On core 2.x the temperature sensor is accessed via temperatureRead()
// which is a built-in Arduino function -- no extra headers needed.
//
// What the reading tells you:
//   ~35-45 C  Normal idle
//   ~50-65 C  Normal under WiFi + camera load (expected)
//   ~70-80 C  Hot -- consider reducing camera streaming
//   >85 C     Very hot -- chip may throttle automatically
//
// Accuracy: +/-1-3 C. No external hardware required.
// Readings are cached and refreshed every TEMP_READ_INTERVAL_MS.
// =============================================================================

#pragma once
#include <Arduino.h>

#define TEMP_READ_INTERVAL_MS  10000

bool  temp_init();
bool  temp_available();
float temp_celsius();
float temp_fahrenheit();
void  temp_update();
void  temp_status_string(char* buf, bool show_f = true);

// =============================================================================
static bool     temp_ok       = false;
static float    temp_cached   = -999.0f;
static uint32_t temp_last_ms  = 0;

inline bool temp_init() {
  // temperatureRead() is built into ESP32 Arduino core 2.x.
  // No driver install, no extra headers -- just call it directly.
  // Take a test reading to confirm the sensor is responding.
  float t = temperatureRead();

  // Valid range is -40 to 125. Out of range means sensor unavailable.
  if (t < -41.0f || t > 130.0f) {
    Serial.println("[Temp] Sensor unavailable or invalid reading.");
    temp_ok = false;
    return false;
  }

  temp_cached  = t;
  temp_ok      = true;
  temp_last_ms = millis();
  Serial.printf("[Temp] Ready. Reading: %.1fC / %.1fF\n",
                t, t * 9.0f / 5.0f + 32.0f);
  return true;
}

inline bool  temp_available() { return temp_ok; }
inline float temp_celsius()   { return temp_cached; }

inline float temp_fahrenheit() {
  if (temp_cached <= -998.0f) return -999.0f;
  return temp_cached * 9.0f / 5.0f + 32.0f;
}

inline void temp_update() {
  if (!temp_ok) return;
  uint32_t now = millis();
  if (now - temp_last_ms < TEMP_READ_INTERVAL_MS) return;
  temp_last_ms = now;

  float t = temperatureRead();
  if (t > -41.0f && t < 130.0f) {
    temp_cached = t;
  }
}

inline void temp_status_string(char* buf, bool show_f) {
  if (!temp_ok || temp_cached <= -998.0f) {
    snprintf(buf, 24, "N/A");
    return;
  }
  if (show_f) {
    snprintf(buf, 24, "%.0fC / %.0fF", temp_cached, temp_fahrenheit());
  } else {
    snprintf(buf, 24, "%.1fC", temp_cached);
  }
}

