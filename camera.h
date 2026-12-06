// =============================================================================
// camera.h -- OV3660 camera: init, still photos, MJPEG video, live stream
// =============================================================================
// Three modes:
//   1. Still photo  -- capture one JPEG frame, save to /photos/PHT###.jpg
//   2. Video record -- capture frames continuously, save as AVI to /videos/
//   3. Live stream  -- serve MJPEG frames over HTTP (for web preview)
//
// WHY AVI FORMAT FOR VIDEO?
//   The ESP32 doesn't have enough RAM or processing power for H.264 encoding.
//   AVI with Motion-JPEG (MJPEG) frames is much simpler: each frame is already
//   a JPEG from the camera, so we just write them sequentially with headers.
//   AVI files play fine in VLC, QuickTime, Windows Media Player, and browsers.
//
// IMPORTANT LIBRARY NOTE:
//   This uses the ESP32 Arduino core's built-in esp_camera driver.
//   No extra library needed for the camera itself.
//   Make sure "PSRAM: OPI PSRAM" is set in Arduino IDE Tools menu.
// =============================================================================

#pragma once
#include <Arduino.h>
#include <SD.h>
#include "esp_camera.h"
#include "config.h"

// Camera state
typedef enum {
  CAM_IDLE,
  CAM_RECORDING,
} CamState;

// Callbacks
typedef void (*PhotoSavedCallback)(uint16_t num, uint32_t size_bytes);
typedef void (*VideoSavedCallback)(uint16_t num, uint32_t frames, uint32_t size_bytes);
typedef void (*RecordingTickCallback)(uint32_t elapsed_ms, uint32_t frames);

// --- Public API ---
bool    camera_init();
bool    camera_ready();
CamState camera_state();

// Take one still photo. Returns photo number (1-based), 0 on fail.
uint16_t camera_take_photo(PhotoSavedCallback cb = nullptr);

// Start video recording. Returns true if started.
bool camera_start_video(RecordingTickCallback tick_cb = nullptr);

// Stop video recording. Returns video number, 0 on fail.
uint16_t camera_stop_video(VideoSavedCallback cb = nullptr);

// Call in loop() during recording -- captures frames, returns false when done/stopped.
bool camera_record_tick();

// Get a JPEG frame for live streaming (caller must call esp_camera_fb_return after)
camera_fb_t* camera_get_frame();

// Count saved photos / videos
uint16_t camera_count_photos();
uint16_t camera_count_videos();

// Build file paths
void camera_photo_path(uint16_t n, char* buf);  // needs 24 bytes
void camera_video_path(uint16_t n, char* buf);  // needs 24 bytes

// =============================================================================
// Implementation
// =============================================================================
static bool    cam_ok        = false;
static CamState cam_state    = CAM_IDLE;

// ---- AVI video file state ----
// AVI file format overview (simplified RIFF AVI):
//   RIFF header -> LIST hdrl -> avih + strl + strh + strf
//   LIST movi   -> 00dc chunks (each is one JPEG frame)
//   idx1 index  -> offsets of each frame (written at end)
//
// We build a minimal AVI with just enough headers for playback.
// Frame index is stored in RAM during recording, then written to file at end.

static File    avi_file;
static uint32_t avi_frame_count  = 0;
static uint32_t avi_start_ms     = 0;
static uint32_t avi_file_pos     = 0;   // bytes written so far
static uint32_t* avi_frame_offsets = nullptr; // offset of each frame in movi
static uint32_t* avi_frame_sizes   = nullptr; // size of each frame
static uint16_t  avi_video_num   = 0;
static RecordingTickCallback avi_tick_cb = nullptr;

// Placeholder positions in AVI header that need updating at end:
static uint32_t pos_riff_size    = 0;
static uint32_t pos_avih_frames  = 0;
static uint32_t pos_movi_size    = 0;
static uint32_t pos_movi_start   = 0;

// AVI write helpers
static void avi_write_u32le(File& f, uint32_t v) {
  uint8_t b[4] = {(uint8_t)(v), (uint8_t)(v>>8), (uint8_t)(v>>16), (uint8_t)(v>>24)};
  f.write(b, 4);
}
static void avi_write_u16le(File& f, uint16_t v) {
  uint8_t b[2] = {(uint8_t)(v), (uint8_t)(v>>8)};
  f.write(b, 2);
}
static void avi_write_fourcc(File& f, const char* cc) {
  f.write((const uint8_t*)cc, 4);
}
static void avi_patch_u32le(File& f, uint32_t pos, uint32_t v) {
  uint32_t cur = f.position();
  f.seek(pos);
  avi_write_u32le(f, v);
  f.seek(cur);
}

// Get dimensions for the current video frame size
static void get_frame_dims(uint16_t* w, uint16_t* h) {
  switch (CAM_VIDEO_FRAMESIZE) {
    case FRAMESIZE_QVGA:  *w=320;  *h=240;  break;
    case FRAMESIZE_VGA:   *w=640;  *h=480;  break;
    case FRAMESIZE_SVGA:  *w=800;  *h=600;  break;
    case FRAMESIZE_XGA:   *w=1024; *h=768;  break;
    case FRAMESIZE_SXGA:  *w=1280; *h=1024; break;
    case FRAMESIZE_UXGA:  *w=1600; *h=1200; break;
    default:              *w=640;  *h=480;  break;
  }
}

// Write the AVI file header (before any frames)
static void avi_write_header(File& f) {
  uint16_t w, h;
  get_frame_dims(&w, &h);
  uint32_t us_per_frame = 1000000 / VIDEO_FPS;

  // RIFF AVI header
  avi_write_fourcc(f, "RIFF");
  pos_riff_size = f.position();
  avi_write_u32le(f, 0);          // file size - 8 (patched at end)
  avi_write_fourcc(f, "AVI ");

  // LIST hdrl
  avi_write_fourcc(f, "LIST");
  avi_write_u32le(f, 192);        // hdrl size (fixed for our simple format)
  avi_write_fourcc(f, "hdrl");

  // avih (main AVI header)
  avi_write_fourcc(f, "avih");
  avi_write_u32le(f, 56);         // avih size
  avi_write_u32le(f, us_per_frame); // microseconds per frame
  avi_write_u32le(f, 0);          // max bytes per second (0 = unknown)
  avi_write_u32le(f, 0);          // padding granularity
  avi_write_u32le(f, 0x10);       // flags: AVIF_HASINDEX
  pos_avih_frames = f.position();
  avi_write_u32le(f, 0);          // total frames (patched at end)
  avi_write_u32le(f, 0);          // initial frames
  avi_write_u32le(f, 1);          // streams
  avi_write_u32le(f, 0);          // suggested buffer size
  avi_write_u32le(f, w);          // width
  avi_write_u32le(f, h);          // height
  avi_write_u32le(f, 0);          // reserved x4
  avi_write_u32le(f, 0);
  avi_write_u32le(f, 0);
  avi_write_u32le(f, 0);

  // LIST strl (stream list)
  avi_write_fourcc(f, "LIST");
  avi_write_u32le(f, 116);        // strl size
  avi_write_fourcc(f, "strl");

  // strh (stream header)
  avi_write_fourcc(f, "strh");
  avi_write_u32le(f, 56);
  avi_write_fourcc(f, "vids");    // video stream
  avi_write_fourcc(f, "MJPG");    // MJPEG codec
  avi_write_u32le(f, 0);          // flags
  avi_write_u16le(f, 0);          // priority
  avi_write_u16le(f, 0);          // language
  avi_write_u32le(f, 0);          // initial frames
  avi_write_u32le(f, 1);          // scale (time base denominator)
  avi_write_u32le(f, VIDEO_FPS);  // rate = fps
  avi_write_u32le(f, 0);          // start
  avi_write_u32le(f, 0);          // length (frames, patched? optional)
  avi_write_u32le(f, 0);          // suggested buffer size
  avi_write_u32le(f, 0);          // quality
  avi_write_u32le(f, 0);          // sample size
  avi_write_u16le(f, 0);          // frame left
  avi_write_u16le(f, 0);          // frame top
  avi_write_u16le(f, w);          // frame right
  avi_write_u16le(f, h);          // frame bottom

  // strf (stream format = BITMAPINFOHEADER for MJPEG)
  avi_write_fourcc(f, "strf");
  avi_write_u32le(f, 40);
  avi_write_u32le(f, 40);         // biSize
  avi_write_u32le(f, w);          // biWidth
  avi_write_u32le(f, h);          // biHeight
  avi_write_u16le(f, 1);          // biPlanes
  avi_write_u16le(f, 24);         // biBitCount
  avi_write_fourcc(f, "MJPG");    // biCompression
  avi_write_u32le(f, w * h * 3);  // biSizeImage
  avi_write_u32le(f, 0);          // biXPelsPerMeter
  avi_write_u32le(f, 0);          // biYPelsPerMeter
  avi_write_u32le(f, 0);          // biClrUsed
  avi_write_u32le(f, 0);          // biClrImportant

  // LIST movi (movie data follows)
  avi_write_fourcc(f, "LIST");
  pos_movi_size = f.position();
  avi_write_u32le(f, 0);          // size (patched at end)
  avi_write_fourcc(f, "movi");
  pos_movi_start = f.position();  // remember where movi data starts
}

// Finalise AVI: write index, patch sizes
static void avi_finalise(File& f) {
  uint32_t movi_data_size = f.position() - pos_movi_start;

  // Write idx1 (frame index)
  avi_write_fourcc(f, "idx1");
  avi_write_u32le(f, avi_frame_count * 16);
  for (uint32_t i = 0; i < avi_frame_count; i++) {
    avi_write_fourcc(f, "00dc");  // video frame chunk
    avi_write_u32le(f, 0x10);    // AVIIF_KEYFRAME
    avi_write_u32le(f, avi_frame_offsets[i]);
    avi_write_u32le(f, avi_frame_sizes[i]);
  }

  // Patch sizes in header
  uint32_t total_size = f.position() - 8;
  avi_patch_u32le(f, pos_riff_size,   total_size);
  avi_patch_u32le(f, pos_avih_frames, avi_frame_count);
  avi_patch_u32le(f, pos_movi_size,   movi_data_size + 4); // +4 for "movi"
}

// =============================================================================
// Public implementation
// =============================================================================

bool camera_init() {
  camera_config_t cfg;
  cfg.ledc_channel = LEDC_CHANNEL_0;
  cfg.ledc_timer   = LEDC_TIMER_0;
  cfg.pin_d0       = CAM_PIN_D0;
  cfg.pin_d1       = CAM_PIN_D1;
  cfg.pin_d2       = CAM_PIN_D2;
  cfg.pin_d3       = CAM_PIN_D3;
  cfg.pin_d4       = CAM_PIN_D4;
  cfg.pin_d5       = CAM_PIN_D5;
  cfg.pin_d6       = CAM_PIN_D6;
  cfg.pin_d7       = CAM_PIN_D7;
  cfg.pin_xclk     = CAM_PIN_XCLK;
  cfg.pin_pclk     = CAM_PIN_PCLK;
  cfg.pin_vsync    = CAM_PIN_VSYNC;
  cfg.pin_href     = CAM_PIN_HREF;
  cfg.pin_sscb_sda = CAM_PIN_SIOD;
  cfg.pin_sscb_scl = CAM_PIN_SIOC;
  cfg.pin_pwdn     = CAM_PIN_PWDN;
  cfg.pin_reset    = CAM_PIN_RESET;
  cfg.xclk_freq_hz = 20000000;
  cfg.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    cfg.frame_size   = CAM_PHOTO_FRAMESIZE;
    cfg.jpeg_quality = CAM_JPEG_QUALITY;
    cfg.fb_count     = 2;
    cfg.grab_mode    = CAMERA_GRAB_LATEST;
    cfg.fb_location  = CAMERA_FB_IN_PSRAM;
  } else {
    // No PSRAM -- fall back to smaller resolution
    cfg.frame_size   = FRAMESIZE_SVGA;
    cfg.jpeg_quality = 15;
    cfg.fb_count     = 1;
    cfg.fb_location  = CAMERA_FB_IN_DRAM;
    Serial.println("[Camera] WARNING: No PSRAM. Using reduced resolution.");
  }

  esp_err_t err = esp_camera_init(&cfg);
  if (err != ESP_OK) {
    Serial.printf("[Camera] Init failed: 0x%x\n", err);
    cam_ok = false;
    return false;
  }

  // OV3660 specific tuning (from Seeed wiki)
  sensor_t* s = esp_camera_sensor_get();
  if (s->id.PID == OV3660_PID) {
    s->set_vflip(s, 1);       // flip vertically (sensor is mounted upside-down)
    s->set_brightness(s, 1);  // slight brightness boost
    s->set_saturation(s, -2); // reduce oversaturation
  }

  cam_ok = true;
  Serial.println("[Camera] OV3660 ready.");
  return true;
}

bool camera_ready() { return cam_ok; }
CamState camera_state() { return cam_state; }

void camera_photo_path(uint16_t n, char* buf) {
  snprintf(buf, 24, "%s/PHT%03u.jpg", PATH_PHOTOS, n);
}
void camera_video_path(uint16_t n, char* buf) {
  snprintf(buf, 24, "%s/VID%03u.avi", PATH_VIDEOS, n);
}

uint16_t camera_count_photos() {
  uint16_t n = 0;
  File d = SD.open(PATH_PHOTOS);
  if (!d) return 0;
  while (File f = d.openNextFile()) { if (!f.isDirectory()) n++; f.close(); }
  d.close(); return n;
}
uint16_t camera_count_videos() {
  uint16_t n = 0;
  File d = SD.open(PATH_VIDEOS);
  if (!d) return 0;
  while (File f = d.openNextFile()) { if (!f.isDirectory()) n++; f.close(); }
  d.close(); return n;
}

static uint16_t next_photo_num() {
  char p[24];
  for (uint16_t n = 1; n <= 999; n++) {
    camera_photo_path(n, p); if (!SD.exists(p)) return n;
  }
  return 0;
}
static uint16_t next_video_num() {
  char p[24];
  for (uint16_t n = 1; n <= 999; n++) {
    camera_video_path(n, p); if (!SD.exists(p)) return n;
  }
  return 0;
}

// Saves a small (320x240) copy in /thumbs so the gallery does not have to load full-size pictures.
static void camera_save_thumb(uint16_t num) {
  sensor_t* s = esp_camera_sensor_get();
  if (!s) return;
  s->set_framesize(s, FRAMESIZE_QVGA);
  delay(120);
  camera_fb_t* stale = esp_camera_fb_get();       // first frame after a size change can be stale
  if (stale) esp_camera_fb_return(stale);
  camera_fb_t* t = esp_camera_fb_get();
  if (!t) return;
  if (!SD.exists("/thumbs")) SD.mkdir("/thumbs");
  char tp[28]; snprintf(tp, sizeof(tp), "/thumbs/PHT%03u.jpg", (unsigned)num);
  File f = SD.open(tp, FILE_WRITE);
  if (f) { f.write(t->buf, t->len); f.close(); }
  esp_camera_fb_return(t);
}

uint16_t camera_take_photo(PhotoSavedCallback cb) {
  if (!cam_ok || cam_state == CAM_RECORDING) return 0;

  // Switch to photo resolution
  sensor_t* s = esp_camera_sensor_get();
  s->set_framesize(s, CAM_PHOTO_FRAMESIZE);
  delay(100); // let sensor adjust

  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    // The driver sometimes gets stuck after a long live view: restart it once and retry.
    Serial.println("[Camera] Capture failed - restarting camera driver and retrying once");
    esp_camera_deinit();
    cam_ok = false;
    delay(100);
    if (!camera_init()) { Serial.println("[Camera] Restart failed"); return 0; }
    s = esp_camera_sensor_get();
    s->set_framesize(s, CAM_PHOTO_FRAMESIZE);
    delay(150);
    fb = esp_camera_fb_get();
    if (!fb) { Serial.println("[Camera] Failed to capture frame"); return 0; }
  }

  uint16_t num = next_photo_num();
  if (num == 0) { esp_camera_fb_return(fb); return 0; }

  if (!SD.exists(PATH_PHOTOS)) SD.mkdir(PATH_PHOTOS);

  char path[24];
  camera_photo_path(num, path);
  File f = SD.open(path, FILE_WRITE);
  if (!f) { esp_camera_fb_return(fb); return 0; }

  f.write(fb->buf, fb->len);
  uint32_t sz = fb->len;
  f.close();
  esp_camera_fb_return(fb);

  Serial.printf("[Camera] Photo saved: %s (%u bytes)\n", path, sz);
  camera_save_thumb(num);
  if (cb) cb(num, sz);
  return num;
}

bool camera_start_video(RecordingTickCallback tick_cb) {
  if (!cam_ok || cam_state == CAM_RECORDING) return false;

  uint16_t num = next_video_num();
  if (num == 0) return false;

  if (!SD.exists(PATH_VIDEOS)) SD.mkdir(PATH_VIDEOS);

  // Switch to video resolution
  sensor_t* s = esp_camera_sensor_get();
  s->set_framesize(s, CAM_VIDEO_FRAMESIZE);
  delay(100);

  char path[24];
  camera_video_path(num, path);
  avi_file = SD.open(path, FILE_WRITE);
  if (!avi_file) return false;

  // Allocate frame index arrays (max frames = VIDEO_MAX_SECS * VIDEO_FPS)
  uint32_t max_frames = (uint32_t)VIDEO_MAX_SECS * VIDEO_FPS;
  avi_frame_offsets = (uint32_t*)ps_malloc(max_frames * sizeof(uint32_t));
  avi_frame_sizes   = (uint32_t*)ps_malloc(max_frames * sizeof(uint32_t));
  if (!avi_frame_offsets || !avi_frame_sizes) {
    // Fall back to heap if no PSRAM
    free(avi_frame_offsets);
    free(avi_frame_sizes);
    avi_frame_offsets = (uint32_t*)malloc(max_frames * sizeof(uint32_t));
    avi_frame_sizes   = (uint32_t*)malloc(max_frames * sizeof(uint32_t));
    if (!avi_frame_offsets || !avi_frame_sizes) {
      avi_file.close();
      Serial.println("[Camera] OOM for frame index");
      return false;
    }
  }

  avi_write_header(avi_file);
  avi_frame_count = 0;
  avi_start_ms    = millis();
  avi_video_num   = num;
  avi_tick_cb     = tick_cb;
  cam_state       = CAM_RECORDING;

  Serial.printf("[Camera] Recording started -> %s\n", path);
  return true;
}

// Call in loop() while recording
bool camera_record_tick() {
  if (cam_state != CAM_RECORDING) return false;

  uint32_t elapsed = millis() - avi_start_ms;

  // Stop automatically at max duration
  if (elapsed >= (uint32_t)VIDEO_MAX_SECS * 1000) {
    Serial.println("[Camera] Max recording duration reached.");
    return false;
  }

  uint32_t max_frames = (uint32_t)VIDEO_MAX_SECS * VIDEO_FPS;
  if (avi_frame_count >= max_frames) return false;

  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return true;  // skip this tick, don't stop

  // Record frame offset relative to start of movi data
  uint32_t frame_offset = avi_file.position() - pos_movi_start;
  avi_frame_offsets[avi_frame_count] = frame_offset;
  avi_frame_sizes[avi_frame_count]   = fb->len;
  avi_frame_count++;

  // Write chunk: "00dc" + size + data (padded to even)
  avi_write_fourcc(avi_file, "00dc");
  avi_write_u32le(avi_file, fb->len);
  avi_file.write(fb->buf, fb->len);
  if (fb->len & 1) avi_file.write((uint8_t)0); // padding byte

  esp_camera_fb_return(fb);

  if (avi_tick_cb) avi_tick_cb(elapsed, avi_frame_count);
  return true;
}

uint16_t camera_stop_video(VideoSavedCallback cb) {
  if (cam_state != CAM_RECORDING) return 0;
  cam_state = CAM_IDLE;

  avi_finalise(avi_file);
  uint32_t file_size = avi_file.size();
  avi_file.close();

  free(avi_frame_offsets);
  free(avi_frame_sizes);
  avi_frame_offsets = nullptr;
  avi_frame_sizes   = nullptr;

  uint32_t elapsed = millis() - avi_start_ms;
  Serial.printf("[Camera] Recording stopped: VID%03u, %u frames, %.1fs, %u bytes\n",
                avi_video_num, avi_frame_count,
                elapsed / 1000.0f, file_size);

  // Switch back to photo resolution
  sensor_t* s = esp_camera_sensor_get();
  s->set_framesize(s, CAM_PHOTO_FRAMESIZE);

  if (cb) cb(avi_video_num, avi_frame_count, file_size);
  return avi_video_num;
}

camera_fb_t* camera_get_frame() {
  if (!cam_ok) return nullptr;
  return esp_camera_fb_get();
}

