// =============================================================================
// config.h -- CloudBoy Configuration
// =============================================================================

#pragma once
#include <stdint.h>
#include <Arduino.h>

// -----------------------------------------------------------------------------
// SD Card -- XIAO ESP32S3 Sense expansion board
// Pin values from official Seeed wiki:
// https://wiki.seeedstudio.com/xiao_esp32s3_sense_filesystem/
// -----------------------------------------------------------------------------
#define PIN_SD_CS       21   // GPIO21
#define PIN_SD_SCK      7    // GPIO7
#define PIN_SD_MISO     8    // GPIO8
#define PIN_SD_MOSI     9    // GPIO9

// -----------------------------------------------------------------------------
// Game Boy Link Cable
// -----------------------------------------------------------------------------
#define PIN_GB_SOUT     1    // GPIO1  D0 -- data from Game Boy
#define PIN_GB_CLK      2    // GPIO2  D1 -- clock (interrupt)
#define PIN_GB_SIN      4    // GPIO4  D3 -- our reply to Game Boy

// -----------------------------------------------------------------------------
// Physical Buttons
// -----------------------------------------------------------------------------
#define PIN_BTN_PHOTO   5    // GPIO5  D4 -- take photo
#define PIN_BTN_VIDEO   6    // GPIO6  D5 -- start/stop video
#define BTN_DEBOUNCE_MS 50
#define BTN_LONG_MS     2000

// -----------------------------------------------------------------------------
// Status LED
// NOTE: GPIO21 is shared with SD card CS per the Seeed wiki.
// LED blink patterns will not function while SD card is active.
// -----------------------------------------------------------------------------
#define PIN_STATUS_LED  21
// GPIO21 is ALSO the SD card chip-select. Blinking the LED drives the SD card's select line,
// which can upset the card. Leave this 0 unless you accept that risk.
#define LED_ENABLED     0

// -----------------------------------------------------------------------------
// Battery Voltage Monitor
// Wiring: BAT+ -> [100kOhm] -> GPIO43 -> [100kOhm] -> GND
// Use 100kOhm resistors -- NOT 220 Ohm.
// Set PIN_BATT_ADC to -1 to disable if not wired.
// -----------------------------------------------------------------------------
// IMPORTANT: only GPIO1-GPIO20 have an ADC on the ESP32-S3. GPIO43 (the old value, "D6") does NOT,
// and reading it crashed the board. -1 = battery monitor off. To use it, wire the divider to
// D2 (GPIO3, free in this project) and set this to 3.
#define PIN_BATT_ADC    -1
#define BATT_DIVIDER    2.0
#define BATT_MAX_V      4.2
#define BATT_MIN_V      3.2

// -----------------------------------------------------------------------------
// OV3660 Camera -- hardwired on Sense board, do not change
// -----------------------------------------------------------------------------
#define CAM_PIN_PWDN    -1
#define CAM_PIN_RESET   -1
#define CAM_PIN_XCLK    10
#define CAM_PIN_SIOD    40
#define CAM_PIN_SIOC    39
#define CAM_PIN_D7      48
#define CAM_PIN_D6      11
#define CAM_PIN_D5      12
#define CAM_PIN_D4      14
#define CAM_PIN_D3      16
#define CAM_PIN_D2      18
#define CAM_PIN_D1      17
#define CAM_PIN_D0      15
#define CAM_PIN_VSYNC   38
#define CAM_PIN_HREF    47
#define CAM_PIN_PCLK    13

#define CAM_PHOTO_FRAMESIZE   FRAMESIZE_UXGA
#define CAM_VIDEO_FRAMESIZE   FRAMESIZE_VGA
#define CAM_JPEG_QUALITY      10
#define CAM_STREAM_FRAMESIZE  FRAMESIZE_SVGA

// -----------------------------------------------------------------------------
// WiFi -- CloudBoy creates its own hotspot by default
// -----------------------------------------------------------------------------
#define WIFI_AP_MODE    true
#define WIFI_AP_SSID    "CloudBoy"
// Leave the password empty ("") for an OPEN network anyone can join. Set a password to lock it again.
#define WIFI_AP_PASS    ""
// Phone auto-open ("captive portal") and the http://cloudboy name. BOTH ARE OFF because turning them
// on stopped the hotspot from appearing on this board. Try them one at a time:
//   CB_CAPTIVE_DNS 1 -> every web name points at CloudBoy, phones open the page by themselves
//   CB_MDNS        1 -> http://cloudboy.local
#define CB_CAPTIVE_DNS  0
#define CB_MDNS         0
#define WIFI_STA_SSID   "YourNetwork"
#define WIFI_STA_PASS   "YourPassword"
#define WEB_SERVER_PORT 80
#define WS_PORT         81

// -----------------------------------------------------------------------------
// User Accounts
// Change these passwords before deploying.
// GUEST -- view and download pictures (the page logs guests in with this password for them)
// ADMIN -- everything: camera, Game Boy printing, settings, delete, power off
// -----------------------------------------------------------------------------
#define ACCOUNT_VIEWER_PASS   "gallery"
#define ACCOUNT_ADMIN_PASS    "9870036"

#define SESSION_TIMEOUT_MS    (60UL * 60 * 1000)
#define SESSION_TOKEN_LEN     16

// -----------------------------------------------------------------------------
// Storage paths on SD card
// -----------------------------------------------------------------------------
#define PATH_IMAGES     "/images"
#define PATH_PHOTOS     "/photos"
#define PATH_VIDEOS     "/videos"
#define PATH_WWW        "/www"

// -----------------------------------------------------------------------------
// GB image settings
// -----------------------------------------------------------------------------
// The Game Boy Camera prints a FULL 160x144 image (20x18 tiles) including its frame.
// Do not set this back to 128x112: the printer decoder and BMP writer both use these
// values as the row stride, and a mismatch shears the picture and drops the bottom rows.
#define GB_IMG_WIDTH    160
#define GB_IMG_HEIGHT   144
#define MAX_IMAGES      999

#define GB_COLOR_0      0xFFFFFF
#define GB_COLOR_1      0xAAAAAA
#define GB_COLOR_2      0x555555
#define GB_COLOR_3      0x000000

// Export sizes. The BMP is built in PSRAM (24-bit), so keep the largest under ~5 MB:
//   8x = 1280x1152x3 = ~4.4 MB (OK).  13x was 2080x1872x3 = ~11.7 MB (does not fit in 8 MB PSRAM).
#define NUM_EXPORT_SCALES 3
static const uint8_t EXPORT_SCALES[NUM_EXPORT_SCALES] = {1, 4, 8};
static const char* const EXPORT_LABELS[NUM_EXPORT_SCALES] = {
  "Original (160x144)", "4x Scale (640x576)", "8x Scale (1280x1152)"
};
#define DEFAULT_EXPORT_RES  1

// -----------------------------------------------------------------------------
// Video
// -----------------------------------------------------------------------------
#define VIDEO_FPS       10
#define VIDEO_MAX_SECS  300

// -----------------------------------------------------------------------------
// Misc
// -----------------------------------------------------------------------------
#define SERIAL_BAUD     57600

// ---- status LED helpers (no-ops while LED_ENABLED is 0) -------------------------------
static bool g_led_state = false;
static inline void led_write(int v) {
  g_led_state = (v != 0);
#if LED_ENABLED
  digitalWrite(PIN_STATUS_LED, v ? HIGH : LOW);
#endif
}
static inline void led_toggle() { led_write(!g_led_state); }

// number of crashes (panic / watchdog / brown-out) in a row before this boot; set in setup()
static uint32_t g_boot_crashes = 0;
