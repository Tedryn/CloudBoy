// =============================================================================
// CloudBoy.ino -- Wireless Game Boy Printer + Camera
// =============================================================================
// WiFi hotspot: "CloudBoy" / "gameboy1989"
// Web UI:       http://192.168.4.1
//
// ARDUINO IDE SETTINGS:
//   Board:            XIAO_ESP32S3
//   PSRAM:            OPI PSRAM  <- REQUIRED
//   Partition Scheme: Default with SPIFFS (3MB app / 1.5MB SPIFFS)
//   Upload Speed:     921600
//   Core:             esp32 by Espressif 2.0.17
//
// WEB UI:
//   Copy data/index.html to /www/index.html on the SD card.
//   SD card must be FAT32 formatted.
//
// SD CARD PINS (official Seeed wiki):
//   CS=21, SCK=7, MISO=8, MOSI=9
// =============================================================================

#include <esp_system.h>
#include "config.h"
#include "auth.h"
#include "storage.h"
#include "battery.h"
#include "temperature.h"
#include "printer.h"
#include "camera.h"
#include "buttons.h"
#include "cb_webserver.h"

// -- LED helper ---------------------------------------------------------------
static void led_blink(int n, int on_ms, int off_ms) {
  for (int i = 0; i < n; i++) {
    led_write(1); delay(on_ms);
    led_write(0);
    if (i < n - 1) delay(off_ms);
  }
}

// -- GB Printer callbacks -----------------------------------------------------
void on_gb_row(const uint8_t* pixels, uint16_t row_y) {
  webserver_notify_print_row(row_y, pixels);
  if (row_y % 16 == 0)
    led_toggle();
}

void on_gb_start() { webserver_notify_print_start(); }
void on_gb_image(const uint8_t* pixels) {
  Serial.println("[CloudBoy] GB print received. Saving...");
  uint16_t num = storage_save(pixels);
  led_write(0);
  if (num > 0) { webserver_notify_print_done(num); led_blink(2, 80, 80); }
  printer_reset();
}

// -- Camera callbacks ---------------------------------------------------------
void on_photo_saved(uint16_t num, uint32_t size) {
  Serial.printf("[CloudBoy] Photo: PHT%03u\n", num);
  webserver_notify_photo_saved(num, size);
  led_blink(2, 60, 60);
  led_write(0);
}

void on_video_saved(uint16_t num, uint32_t frames, uint32_t size) {
  Serial.printf("[CloudBoy] Video: VID%03u\n", num);
  webserver_notify_video_saved(num, frames, size);
  led_blink(3, 60, 60);
  led_write(0);
}

void on_record_tick(uint32_t elapsed_ms, uint32_t frames) {
  if (frames % 10 == 0)
    webserver_notify_recording_tick(elapsed_ms, frames);
}

// -- Button handlers ----------------------------------------------------------
void handle_photo_button() {
  if (!camera_ready()) { led_blink(5, 40, 40); return; }
  if (camera_state() == CAM_RECORDING) return;
  webserver_notify_camera_event("photo_start");
  led_write(1);
  camera_take_photo(on_photo_saved);
}

void handle_video_button() {
  if (!camera_ready()) { led_blink(5, 40, 40); return; }
  if (camera_state() == CAM_IDLE) {
    if (camera_start_video(on_record_tick)) {
      led_write(1);
      webserver_notify_camera_event("video_start");
    } else {
      led_blink(5, 40, 40);
    }
  } else {
    camera_stop_video(on_video_saved);
  }
}

// The default loop stack (8 KB) is tight for the web server + print + SD save call chain.
#ifdef SET_LOOP_TASK_STACK_SIZE
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#endif

// Survives a crash-reset (but not a power cycle) so we can tell when the board is crash-looping.
static RTC_NOINIT_ATTR uint32_t rtc_magic;
static RTC_NOINIT_ATTR uint32_t rtc_crashes;

// -- Setup --------------------------------------------------------------------
void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(300);
  esp_reset_reason_t rr = esp_reset_reason();
  if (rtc_magic != 0xC10DB0E1u) { rtc_magic = 0xC10DB0E1u; rtc_crashes = 0; }
  if (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT || rr == ESP_RST_BROWNOUT) rtc_crashes++;
  else if (rr == ESP_RST_POWERON) rtc_crashes = 0;
  g_boot_crashes = rtc_crashes;
  const bool safe_cam = rtc_crashes >= 2;   // 2 crashes in a row: start without the camera
  const bool safe_sd  = rtc_crashes >= 4;   // 4 in a row: start without the SD card too
  Serial.println("  ================================");
  Serial.println("         C L O U D B O Y         ");
  Serial.println("   Wireless GB Printer + Camera   ");
  Serial.println("  ================================");
  Serial.printf("[Boot] reset reason %d, crashes in a row: %u\n", (int)rr, (unsigned)rtc_crashes);
  if (safe_cam) Serial.println("[SAFE MODE] The board crashed repeatedly - camera is disabled this boot.");
  if (safe_sd)  Serial.println("[SAFE MODE] ...and the SD card is disabled too.");

  // NOTE: GPIO21 is shared between the SD card CS and the onboard LED.
  // Do NOT configure GPIO21 as OUTPUT before SD.begin() -- it will hold CS HIGH
  // and prevent the SD card from initialising.
  // LED setup happens after storage_init() completes.

  // Battery voltage monitor
  battery_init();
  if (battery_available()) {
    Serial.printf("[Battery] %.2fV (%u%%)\n",
                  battery_voltage(), battery_percent());
  }

  // Internal chip temperature
  if (temp_init()) {
    char ts[24];
    temp_status_string(ts);
    Serial.printf("[Temp] %s\n", ts);
  }

  // SD card -- MUST come before any GPIO21 pinMode/digitalWrite calls
  if (safe_sd) {
    Serial.println("[SAFE MODE] Skipping SD card.");
  } else if (!storage_init()) {
    Serial.println("[CloudBoy] WARNING: No SD card. Web UI unavailable.");
  }

  // LED setup AFTER SD card init (GPIO21 is shared with SD CS)
#if LED_ENABLED
  pinMode(PIN_STATUS_LED, OUTPUT);
#endif
  led_write(1);

  // OV3660 camera
  if (safe_cam) {
    Serial.println("[SAFE MODE] Skipping camera.");
  } else if (!camera_init()) {
    Serial.println("[CloudBoy] WARNING: Camera init failed.");
  }

  // Physical buttons
  buttons_init();

  // WiFi + web server
  webserver_init();
  webserver_start();

  // Game Boy link cable printer emulator
  printer_init(on_gb_image, on_gb_row);
  printer_set_start_callback(on_gb_start);

  led_write(0);
  led_blink(3, 100, 100);

  Serial.printf("[CloudBoy] Ready. Connect to '%s' -> http://%s/\n",
                WIFI_AP_SSID, webserver_ip().c_str());
}

// -- Loop ---------------------------------------------------------------------
void loop() {
  ButtonEvent btn = buttons_poll();
  switch (btn) {
    case BTN_A_SHORT: handle_photo_button(); break;
    case BTN_B_SHORT: break;   // video recording removed
    default: break;
  }

  if (camera_state() == CAM_RECORDING) {
    if (!camera_record_tick()) {
      camera_stop_video(on_video_saved);
    }
  }

  temp_update();
  printer_update();
  webserver_update();
  delay(1);
}
