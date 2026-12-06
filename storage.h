// =============================================================================
// storage.h -- SD card image storage and BMP generation
// =============================================================================
// Image size comes from GB_IMG_WIDTH/HEIGHT in config.h (160x144). storage_load()
// also accepts older 128x112 files and reads the real size from the BMP header.
// =============================================================================
#pragma once
#include <Arduino.h>
#include <SD.h>
#include "config.h"

bool     storage_init();
bool     storage_ready();
uint16_t storage_count();
uint16_t storage_next_num();
uint16_t storage_save(const uint8_t* pixels);
bool     storage_load(uint16_t img_num, uint8_t* out_pixels);
bool     storage_delete(uint16_t img_num);
void     storage_path(uint16_t img_num, char* buf);
uint32_t bmp_calc_size(uint8_t scale);
uint32_t bmp_generate(const uint8_t* pixels, uint8_t scale,
                      uint8_t* out_buf, uint32_t buf_size);

// =============================================================================
static bool sd_ok = false;

static void le16(uint8_t* b, uint32_t pos, uint16_t v) {
  b[pos] = v & 0xFF; b[pos+1] = (v >> 8) & 0xFF;
}
static void le32(uint8_t* b, uint32_t pos, uint32_t v) {
  b[pos] = v & 0xFF; b[pos+1] = (v>>8) & 0xFF;
  b[pos+2] = (v>>16) & 0xFF; b[pos+3] = (v>>24) & 0xFF;
}

static const uint8_t PAL_R[4] = {
  (GB_COLOR_0>>16)&0xFF, (GB_COLOR_1>>16)&0xFF,
  (GB_COLOR_2>>16)&0xFF, (GB_COLOR_3>>16)&0xFF
};
static const uint8_t PAL_G[4] = {
  (GB_COLOR_0>>8)&0xFF, (GB_COLOR_1>>8)&0xFF,
  (GB_COLOR_2>>8)&0xFF, (GB_COLOR_3>>8)&0xFF
};
static const uint8_t PAL_B[4] = {
  GB_COLOR_0&0xFF, GB_COLOR_1&0xFF,
  GB_COLOR_2&0xFF, GB_COLOR_3&0xFF
};

inline bool storage_init() {
  delay(500);

  // The correct initialisation for XIAO ESP32S3 Sense is simply SD.begin(21).
  // CS=21, and the board's default SPI handles SCK=7, MISO=8, MOSI=9 internally.
  // Do NOT pass a custom SPIClass -- it fights the board's internal SPI setup.
  // Source: makerguides.com and multiple confirmed working community examples.
  Serial.println("[Storage] Attempting SD.begin...");
  bool sd_started = false;
  for (int attempt = 1; attempt <= 3; attempt++) {
    Serial.printf("[Storage] Attempt %d...\n", attempt);
    if (SD.begin(21)) {
      sd_started = true;
      break;
    }
    SD.end();
    delay(500);
  }

  if (!sd_started) {
    Serial.println("[Storage] SD.begin FAILED - card not found.");
    sd_ok = false;
    return false;
  }

  Serial.println("[Storage] SD.begin OK.");
  Serial.printf("[Storage] Card type: %d\n", SD.cardType());
  Serial.printf("[Storage] Card size: %lluMB\n", SD.cardSize() / (1024*1024));

  // List root directory
  Serial.println("[Storage] Root directory:");
  File root = SD.open("/");
  File entry = root.openNextFile();
  while (entry) {
    Serial.printf("  %s  %s\n",
      entry.isDirectory() ? "[DIR] " : "[FILE]",
      entry.name());
    entry.close();
    entry = root.openNextFile();
  }
  root.close();

  // Check for web UI
  Serial.printf("[Storage] /www exists: %s\n",
    SD.exists("/www") ? "YES" : "NO");
  Serial.printf("[Storage] /www/index.html: %s\n",
    SD.exists("/www/index.html") ? "YES" : "NO");

  // Create required directories
  if (!SD.exists("/images")) SD.mkdir("/images");
  if (!SD.exists("/photos")) SD.mkdir("/photos");
  if (!SD.exists("/videos")) SD.mkdir("/videos");

  sd_ok = true;
  Serial.printf("[Storage] Ready. %u images found.\n", storage_count());
  return true;
}

inline bool storage_ready() { return sd_ok; }

inline void storage_path(uint16_t n, char* buf) {
  snprintf(buf, 24, "/images/IMG%03u.bmp", n);
}

inline uint16_t storage_count() {
  if (!sd_ok) return 0;
  uint16_t n = 0;
  File d = SD.open("/images");
  if (!d) return 0;
  while (File f = d.openNextFile()) {
    if (!f.isDirectory()) n++;
    f.close();
  }
  d.close();
  return n;
}

inline uint16_t storage_next_num() {
  if (!sd_ok) return 0;
  char p[24];
  for (uint16_t n = 1; n <= MAX_IMAGES; n++) {
    storage_path(n, p);
    if (!SD.exists(p)) return n;
  }
  return 0;
}

inline uint32_t bmp_calc_size(uint8_t scale) {
  uint32_t w   = GB_IMG_WIDTH  * scale;
  uint32_t h   = GB_IMG_HEIGHT * scale;
  uint32_t row = ((w * 3 + 3) / 4) * 4;
  return 54 + row * h;
}

inline uint32_t bmp_generate(const uint8_t* pixels, uint8_t scale,
                              uint8_t* out, uint32_t buf_size) {
  uint32_t w   = GB_IMG_WIDTH  * scale;
  uint32_t h   = GB_IMG_HEIGHT * scale;
  uint32_t row = ((w * 3 + 3) / 4) * 4;
  uint32_t fsz = 54 + row * h;
  if (fsz > buf_size) return 0;

  memset(out, 0, fsz);
  out[0] = 'B'; out[1] = 'M';
  le32(out,  2, fsz);
  le32(out, 10, 54);
  le32(out, 14, 40);
  le32(out, 18, w);
  le32(out, 22, h);
  le16(out, 26, 1);
  le16(out, 28, 24);
  le32(out, 34, row * h);

  uint8_t* pdata = out + 54;
  for (int32_t brow = (int32_t)h - 1; brow >= 0; brow--) {
    uint8_t* rptr  = pdata + (uint32_t)brow * row;
    uint32_t src_y = ((h - 1) - (uint32_t)brow) / scale;
    for (uint32_t bcol = 0; bcol < w; bcol++) {
      uint32_t src_x = bcol / scale;
      uint8_t  sh    = pixels[src_y * GB_IMG_WIDTH + src_x] & 3;
      rptr[bcol*3+0] = PAL_B[sh];
      rptr[bcol*3+1] = PAL_G[sh];
      rptr[bcol*3+2] = PAL_R[sh];
    }
  }
  return fsz;
}

inline uint16_t storage_save(const uint8_t* pixels) {
  uint16_t n = storage_next_num();
  if (n == 0) { Serial.println("[Storage] Full!"); return 0; }

  uint32_t bsz = bmp_calc_size(1);
  uint8_t* buf = (uint8_t*)ps_malloc(bsz);
  if (!buf) buf = (uint8_t*)malloc(bsz);
  if (!buf) { Serial.println("[Storage] OOM"); return 0; }

  uint32_t written = bmp_generate(pixels, 1, buf, bsz);
  if (!written) { free(buf); return 0; }

  char p[24];
  storage_path(n, p);
  File f = SD.open(p, FILE_WRITE);
  if (!f) {
    free(buf);
    Serial.printf("[Storage] Cannot write %s\n", p);
    return 0;
  }
  f.write(buf, written);
  f.close();
  free(buf);
  Serial.printf("[Storage] Saved %s (%u bytes)\n", p, written);
  return n;
}

// Index (0-3) of the palette entry closest to an RGB pixel. Works for the grey
// default palette and for coloured GB_COLOR_x values alike.
static inline uint8_t nearest_shade(uint8_t r, uint8_t g, uint8_t b) {
  uint8_t  best = 0;
  uint32_t best_d = 0xFFFFFFFF;
  for (uint8_t i = 0; i < 4; i++) {
    int32_t dr = (int32_t)r - PAL_R[i], dg = (int32_t)g - PAL_G[i], db = (int32_t)b - PAL_B[i];
    uint32_t d = (uint32_t)(dr * dr + dg * dg + db * db);
    if (d < best_d) { best_d = d; best = i; }
  }
  return best;
}

// Loads a stored 24-bit BMP back into 2-bit shades. The size is read from the file,
// so images saved by older firmware (128x112) still load: they are centred inside
// the 160x144 buffer, which is where the camera puts its picture inside the frame.
// Returns false for anything that is not a 24-bit uncompressed BMP that fits.
inline bool storage_load(uint16_t img_num, uint8_t* out_pixels) {
  if (!sd_ok) return false;
  char p[24];
  storage_path(img_num, p);
  File f = SD.open(p, FILE_READ);
  if (!f) return false;

  uint8_t hdr[54];
  if (f.read(hdr, 54) != 54 || hdr[0] != 'B' || hdr[1] != 'M') { f.close(); return false; }
  uint32_t data_off = hdr[10] | (hdr[11] << 8) | (hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
  int32_t  w = (int32_t)(hdr[18] | (hdr[19] << 8) | (hdr[20] << 16) | ((uint32_t)hdr[21] << 24));
  int32_t  h = (int32_t)(hdr[22] | (hdr[23] << 8) | (hdr[24] << 16) | ((uint32_t)hdr[25] << 24));
  uint16_t bpp = hdr[28] | (hdr[29] << 8);
  uint32_t comp = hdr[30] | (hdr[31] << 8) | (hdr[32] << 16) | ((uint32_t)hdr[33] << 24);
  bool top_down = (h < 0);
  if (top_down) h = -h;
  if (bpp != 24 || comp != 0 || w < 1 || h < 1 || w > GB_IMG_WIDTH || h > GB_IMG_HEIGHT) {
    f.close();
    return false;
  }

  uint32_t row_bytes = (((uint32_t)w * 3 + 3) / 4) * 4;
  uint8_t* rbuf = (uint8_t*)malloc(row_bytes);
  if (!rbuf) { f.close(); return false; }

  memset(out_pixels, 0, GB_IMG_WIDTH * GB_IMG_HEIGHT);       // shade 0 (lightest) around smaller images
  int32_t off_x = (GB_IMG_WIDTH  - w) / 2;
  int32_t off_y = (GB_IMG_HEIGHT - h) / 2;

  f.seek(data_off);
  for (int32_t i = 0; i < h; i++) {
    if (f.read(rbuf, row_bytes) != (int)row_bytes) { free(rbuf); f.close(); return false; }
    int32_t r = top_down ? i : (h - 1 - i);                  // BMP rows are normally stored bottom-up
    for (int32_t c = 0; c < w; c++) {
      out_pixels[(r + off_y) * GB_IMG_WIDTH + (c + off_x)] =
        nearest_shade(rbuf[c * 3 + 2], rbuf[c * 3 + 1], rbuf[c * 3 + 0]);
    }
  }
  free(rbuf);
  f.close();
  return true;
}

inline bool storage_delete(uint16_t img_num) {
  char p[24];
  storage_path(img_num, p);
  return SD.remove(p);
}
