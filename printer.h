// =============================================================================
// printer.h -- Game Boy Printer protocol emulator
// =============================================================================
// Based on arduino-gameboy-printer-emulator by Brian Khuu (GPL-3.0)
// https://github.com/mofosyne/arduino-gameboy-printer-emulator
//
// The ISR protocol engine below is the one verified on XIAO ESP32S3 Sense
// (INIT, DATA, PRINT and INQUIRY without Error #02). Changes in this revision:
//
//  1. IMAGE SIZE   Tile layout follows GB_IMG_WIDTH/HEIGHT (160x144 = 20x18
//                  tiles). Before, a 20-tile row was written into a 128-pixel
//                  stride, which sheared the picture and lost the bottom rows.
//  2. RX BUFFER    650-byte counted buffer (exactly one camera DATA packet, no
//                  headroom, shared with the ISR without protection) replaced
//                  by a 4 KB single-producer/single-consumer ring: only the ISR
//                  moves `head`, only loop() moves `tail`. Overflows are counted.
//  3. CHECKSUM     The packet checksum (16-bit sum of command, compression,
//                  length bytes and data) is now verified. A bad packet sets
//                  status bit 0 in the reply (so the Game Boy resends) and is
//                  discarded instead of being drawn into the image.
//  4. RLE          Compressed DATA packets (compression flag 1) are decoded.
//                  The Game Boy Camera never uses this; other games do.
//  5. SAFETY       Timeout resync is requested from loop() but performed by the
//                  ISR, so loop() never writes ISR-owned state. Helpers called
//                  from the ISR are IRAM_ATTR.
//
// NOT VERIFIED ON HARDWARE. Host tests cover the protocol, ring, checksum,
// RLE and decode paths. If prints start failing after this change, set
// GBP_ENFORCE_CHECKSUM to 0 and watch printer_checksum_errors().
// =============================================================================

#pragma once
#include <Arduino.h>
#include <atomic>
#include "config.h"

typedef void (*RowReadyCallback)(const uint8_t* row_pixels, uint16_t row_y);
typedef void (*ImageReadyCallback)(const uint8_t* pixel_data);

typedef void (*PrintStartCallback)();
void     printer_init(ImageReadyCallback on_image, RowReadyCallback on_row);
void     printer_set_start_callback(PrintStartCallback cb);   // fires when the first image data of a print arrives
bool     printer_update();                 // call every loop(); true when an image just completed
bool     printer_receiving();              // true while the Game Boy is talking
void     printer_reset();                  // discard buffered bytes and the partial image
uint32_t printer_checksum_errors();        // packets dropped for a bad checksum / oversize
uint32_t printer_buffer_overflows();       // bytes lost because loop() was too slow

// =============================================================================

#define GBP_ENFORCE_CHECKSUM   1      // 1 = verify checksums, report/discard bad packets
#define GBP_SUPPORT_RLE        1      // 1 = decode compressed DATA packets

#define GBP_SYNC_WORD_0        0x88
#define GBP_SYNC_WORD_1        0x33
#define GBP_DEVICE_ID          0x81
#define GBP_BUSY_PACKET_COUNT  20
#define GBP_PKT10_TIMEOUT_MS   500
#define GBP_RING_SIZE          4096   // must be a power of two
#define GBP_MAX_PAYLOAD        1024   // largest DATA payload we will stage
#define GBP_TILE_SIZE_IN_BYTE  16
#define GBP_TILES_WIDE         (GB_IMG_WIDTH  / 8)
#define GBP_TILES_HIGH         (GB_IMG_HEIGHT / 8)

static_assert(GB_IMG_WIDTH % 8 == 0 && GB_IMG_HEIGHT % 8 == 0, "GB_IMG size must be a multiple of 8");
static_assert((GBP_RING_SIZE & (GBP_RING_SIZE - 1)) == 0, "GBP_RING_SIZE must be a power of two");

// Commands
#define GBP_CMD_INIT    0x01
#define GBP_CMD_PRINT   0x02
#define GBP_CMD_DATA    0x04
#define GBP_CMD_BREAK   0x08
#define GBP_CMD_INQUIRY 0x0F

// Status byte bits
#define GBP_ST_SUM_ERR  (1 << 0)   // checksum error
#define GBP_ST_BUSY     (1 << 1)   // printer busy
#define GBP_ST_FULL     (1 << 2)   // image data full
#define GBP_ST_UNTRANS  (1 << 3)   // unprocessed data

// SIO modes
typedef enum {
  GBP_SIO_MODE_RESET = 0,
  GBP_SIO_MODE_8BITS,
  GBP_SIO_MODE_16BITS_BIG_ENDIAN,
  GBP_SIO_MODE_16BITS_LITTLE_ENDIAN,
} gpb_sio_mode_t;

// Packet parse states (ISR side)
typedef enum {
  GBP_PKT10_PARSE_HEADER_COMMAND_AND_COMPRESSION = 0,
  GBP_PKT10_PARSE_HEADER_DATA_LENGTH,
  GBP_PKT10_PARSE_DATA_PAYLOAD,
  GBP_PKT10_PARSE_CHECKSUM,
  GBP_PKT10_PARSE_DUMMY
} gbp_pktIO_parse_state_t;

// ---- ISR-owned state (only the ISR writes these) ----------------------------
static struct {
  bool           SINOutputPinState;
  bool           syncronised;
  uint16_t       preamble;
  uint16_t       bitMaskMap;
  gpb_sio_mode_t mode;
  uint16_t       rx_buff;
  uint16_t       tx_buff;
} gbp_sio;

static struct {
  uint16_t                statusBuffer;
  gbp_pktIO_parse_state_t packetState;
  uint8_t                 command;
  uint8_t                 compression;
  uint16_t                data_length;
  uint16_t                data_i;
  uint16_t                checksum;
  uint16_t                checksumCalc;
  int                     busyPacketCountdown;
  int                     untransPacketCountdown;
  int                     dataPacketCountdown;
} gbp_pktIO;

// ---- ISR <-> loop() shared ---------------------------------------------------
static uint8_t           gbp_ring[GBP_RING_SIZE];
static volatile uint16_t gbp_ring_head = 0;      // written by ISR only
static volatile uint16_t gbp_ring_tail = 0;      // written by loop() only
static volatile uint32_t gbp_overflows = 0;
static volatile uint32_t gbp_last_byte_ms = 0;
static volatile bool     gbp_active = false;
static volatile bool     gbp_resync_req = false; // loop() asks, ISR performs

// ---- Callbacks / image accumulation (loop() only) ----------------------------
static ImageReadyCallback gbp_on_image = nullptr;
static RowReadyCallback   gbp_on_row   = nullptr;
static PrintStartCallback gbp_on_start = nullptr;
static bool               gbp_job_started = false;

static uint8_t  gbp_tile_buf[GBP_TILE_SIZE_IN_BYTE];
static uint8_t  gbp_tile_pos   = 0;
static uint32_t gbp_tile_count = 0;
static uint8_t  gbp_pixel_buf[GB_IMG_WIDTH * GB_IMG_HEIGHT];
static bool     gbp_image_ready = false;
static uint32_t gbp_csum_errors = 0;
static uint32_t gbp_tiles_dropped = 0;
static uint32_t gbp_overflow_seen = 0;

// ---- Ring buffer -------------------------------------------------------------
static inline void IRAM_ATTR gbp_ring_push(uint8_t b) {
  uint16_t h = gbp_ring_head;
  uint16_t n = (uint16_t)((h + 1) & (GBP_RING_SIZE - 1));
  if (n == gbp_ring_tail) { gbp_overflows = gbp_overflows + 1; return; }   // full: drop, count
  gbp_ring[h] = b;
  std::atomic_thread_fence(std::memory_order_release);   // data visible before head moves
  gbp_ring_head = n;
}
static inline bool gbp_ring_pop(uint8_t* b) {
  uint16_t t = gbp_ring_tail;
  if (t == gbp_ring_head) return false;
  std::atomic_thread_fence(std::memory_order_acquire);
  *b = gbp_ring[t];
  gbp_ring_tail = (uint16_t)((t + 1) & (GBP_RING_SIZE - 1));
  return true;
}

// ---- SIO helpers (ISR) -------------------------------------------------------
static void IRAM_ATTR gbp_sio_next(gpb_sio_mode_t mode, uint16_t txdata) {
  gbp_sio.rx_buff = 0;
  gbp_sio.mode    = mode;
  switch (mode) {
    case GBP_SIO_MODE_RESET:
      gbp_sio.bitMaskMap        = 0;
      gbp_sio.SINOutputPinState = false;
      gbp_sio.tx_buff           = 0xFFFF;
      gbp_sio.syncronised       = false;
      break;
    case GBP_SIO_MODE_8BITS:
      gbp_sio.bitMaskMap = (uint16_t)1 << 7;
      gbp_sio.tx_buff    = txdata;
      break;
    case GBP_SIO_MODE_16BITS_BIG_ENDIAN:
      gbp_sio.bitMaskMap = (uint16_t)1 << 15;
      gbp_sio.tx_buff    = txdata;
      break;
    case GBP_SIO_MODE_16BITS_LITTLE_ENDIAN:
      gbp_sio.bitMaskMap = (uint16_t)1 << 15;
      gbp_sio.tx_buff = ((txdata >> 8) & 0x00FF) | ((txdata << 8) & 0xFF00);
      break;
  }
}

static uint8_t IRAM_ATTR gbp_sio_get_byte(int pos) {
  return (pos == 0) ? (gbp_sio.rx_buff & 0xFF) : ((gbp_sio.rx_buff >> 8) & 0xFF);
}
static uint16_t IRAM_ATTR gbp_sio_get_word() {
  switch (gbp_sio.mode) {
    case GBP_SIO_MODE_8BITS:
      return gbp_sio.rx_buff & 0x00FF;
    case GBP_SIO_MODE_16BITS_BIG_ENDIAN:
      return gbp_sio.rx_buff & 0xFFFF;
    case GBP_SIO_MODE_16BITS_LITTLE_ENDIAN:
      return ((gbp_sio.rx_buff >> 8) & 0x00FF) | ((gbp_sio.rx_buff << 8) & 0xFF00);
    default: return 0;
  }
}

// ---- ISR -- port of gbp_serial_io_OnRising_ISR -------------------------------
static void IRAM_ATTR gbp_serialClock_ISR() {
  // loop() timed out: drop sync so we hunt for the next 0x88 0x33
  if (gbp_resync_req) {
    gbp_resync_req      = false;
    gbp_sio.syncronised = false;
    gbp_sio.preamble    = 0;
  }

  const bool GBP_SOUT = digitalRead(PIN_GB_SOUT);

  // Scan for preamble
  if (!gbp_sio.syncronised) {
    gbp_sio.preamble |= GBP_SOUT ? 1 : 0;
    if ((gbp_sio.preamble & 0xFFFF) !=
        (((uint16_t)GBP_SYNC_WORD_0 << 8) | GBP_SYNC_WORD_1)) {
      gbp_sio.preamble <<= 1;
      digitalWrite(PIN_GB_SIN, LOW);
      return;
    }
    gbp_pktIO.packetState = GBP_PKT10_PARSE_HEADER_COMMAND_AND_COMPRESSION;
    gbp_sio.preamble      = 0;
    gbp_sio.syncronised   = true;
    gbp_sio_next(GBP_SIO_MODE_16BITS_BIG_ENDIAN, 0);
    digitalWrite(PIN_GB_SIN, LOW);
    return;
  }

  // Pseudo-SPI engine
  if (gbp_sio.bitMaskMap > 0) {
    gbp_sio.rx_buff |= GBP_SOUT ? (gbp_sio.bitMaskMap & 0xFFFF) : 0;
    gbp_sio.bitMaskMap >>= 1;
    gbp_sio.SINOutputPinState = (gbp_sio.bitMaskMap & gbp_sio.tx_buff) > 0;
    if (gbp_sio.bitMaskMap > 0) {
      digitalWrite(PIN_GB_SIN, gbp_sio.SINOutputPinState ? HIGH : LOW);
      return;
    }
  }

  // Push completed byte(s) to the ring
  if (gbp_pktIO.packetState == GBP_PKT10_PARSE_HEADER_COMMAND_AND_COMPRESSION) {
    gbp_ring_push(GBP_SYNC_WORD_0);
    gbp_ring_push(GBP_SYNC_WORD_1);
  }
  switch (gbp_sio.mode) {
    case GBP_SIO_MODE_8BITS:
      gbp_ring_push((uint8_t)(gbp_sio.rx_buff & 0xFF));
      break;
    case GBP_SIO_MODE_16BITS_BIG_ENDIAN:
    case GBP_SIO_MODE_16BITS_LITTLE_ENDIAN:
      if (gbp_pktIO.packetState == GBP_PKT10_PARSE_DUMMY) {
        gbp_ring_push((uint8_t)((gbp_sio.tx_buff >> 8) & 0xFF));
        gbp_ring_push((uint8_t)((gbp_sio.tx_buff >> 0) & 0xFF));
      } else {
        gbp_ring_push((uint8_t)((gbp_sio.rx_buff >> 8) & 0xFF));
        gbp_ring_push((uint8_t)((gbp_sio.rx_buff >> 0) & 0xFF));
      }
      break;
    default: break;
  }

  gbp_last_byte_ms = millis();
  gbp_active       = true;

  // Packet state machine
  switch (gbp_pktIO.packetState) {

    case GBP_PKT10_PARSE_HEADER_COMMAND_AND_COMPRESSION:
      gbp_pktIO.command      = gbp_sio_get_byte(1);
      gbp_pktIO.compression  = gbp_sio_get_byte(0);
      gbp_pktIO.checksumCalc = 0;
      gbp_pktIO.packetState  = GBP_PKT10_PARSE_HEADER_DATA_LENGTH;
      gbp_sio_next(GBP_SIO_MODE_16BITS_LITTLE_ENDIAN, 0);
      break;

    case GBP_PKT10_PARSE_HEADER_DATA_LENGTH:
      gbp_pktIO.data_length = gbp_sio_get_word();
      gbp_pktIO.data_i      = 0;
      if ((gbp_pktIO.command == GBP_CMD_DATA && gbp_pktIO.data_length > 0) ||
           gbp_pktIO.command == GBP_CMD_PRINT) {
        if (gbp_pktIO.command == GBP_CMD_PRINT && gbp_pktIO.data_length > 4)
          gbp_pktIO.data_length = 4;
        gbp_pktIO.packetState = GBP_PKT10_PARSE_DATA_PAYLOAD;
        gbp_sio_next(GBP_SIO_MODE_8BITS, 0);
      } else {
        gbp_pktIO.packetState = GBP_PKT10_PARSE_CHECKSUM;
        gbp_sio_next(GBP_SIO_MODE_16BITS_LITTLE_ENDIAN, 0);
      }
      break;

    case GBP_PKT10_PARSE_DATA_PAYLOAD:
      gbp_pktIO.checksumCalc += (uint16_t)gbp_sio_get_byte(0);
      gbp_pktIO.data_i++;
      if (gbp_pktIO.data_i >= gbp_pktIO.data_length) {
        gbp_pktIO.packetState = GBP_PKT10_PARSE_CHECKSUM;
        gbp_sio_next(GBP_SIO_MODE_16BITS_LITTLE_ENDIAN, 0);
      } else {
        gbp_sio_next(GBP_SIO_MODE_8BITS, 0);
      }
      break;

    case GBP_PKT10_PARSE_CHECKSUM:
      gbp_pktIO.checksum = gbp_sio_get_word();
      gbp_pktIO.checksumCalc += gbp_pktIO.command;
      gbp_pktIO.checksumCalc += gbp_pktIO.compression;
      gbp_pktIO.checksumCalc += (gbp_pktIO.data_length >> 8) & 0xFF;
      gbp_pktIO.checksumCalc += (gbp_pktIO.data_length >> 0) & 0xFF;
#if GBP_ENFORCE_CHECKSUM
      // Tell the Game Boy when the packet was corrupt (it will resend)
      if (gbp_pktIO.checksum != gbp_pktIO.checksumCalc)
        gbp_pktIO.statusBuffer |= GBP_ST_SUM_ERR;
      else
        gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_SUM_ERR;
#endif

      switch (gbp_pktIO.command) {
        case GBP_CMD_INIT:
          gbp_pktIO.dataPacketCountdown    = 6;
          gbp_pktIO.untransPacketCountdown = 0;
          gbp_pktIO.busyPacketCountdown    = 0;
          gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_FULL;
          gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_BUSY;
          break;
        case GBP_CMD_PRINT:
          gbp_pktIO.busyPacketCountdown = GBP_BUSY_PACKET_COUNT;
          break;
        case GBP_CMD_DATA:
          gbp_pktIO.untransPacketCountdown = 3;
          break;
        case GBP_CMD_INQUIRY:
          if (gbp_pktIO.untransPacketCountdown > 0) {
            gbp_pktIO.untransPacketCountdown--;
            if (gbp_pktIO.untransPacketCountdown == 0) {
              gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_UNTRANS;
              if (gbp_pktIO.busyPacketCountdown > 0) {
                gbp_pktIO.statusBuffer |= GBP_ST_BUSY;
                gbp_pktIO.statusBuffer |= GBP_ST_FULL;
              }
            }
          } else if (gbp_pktIO.busyPacketCountdown > 0) {
            gbp_pktIO.busyPacketCountdown--;
            if (gbp_pktIO.busyPacketCountdown == 0)
              gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_BUSY;
          }
          break;
      }

      gbp_pktIO.packetState = GBP_PKT10_PARSE_DUMMY;
      gbp_sio_next(GBP_SIO_MODE_16BITS_BIG_ENDIAN,
                   ((uint16_t)GBP_DEVICE_ID << 8) | gbp_pktIO.statusBuffer);
      break;

    case GBP_PKT10_PARSE_DUMMY:
      switch (gbp_pktIO.command) {
        case GBP_CMD_DATA:
          gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_FULL;
          gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_UNTRANS;
          if (gbp_pktIO.data_length == 0) {
            gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_UNTRANS;
            gbp_pktIO.statusBuffer |=  GBP_ST_FULL;
          }
          break;
        case GBP_CMD_INQUIRY:
          gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_UNTRANS;
          if (gbp_pktIO.untransPacketCountdown == 0 &&
              gbp_pktIO.busyPacketCountdown == 0)
            gbp_pktIO.statusBuffer &= (uint16_t)~GBP_ST_FULL;
          break;
      }
      gbp_pktIO.packetState = GBP_PKT10_PARSE_HEADER_COMMAND_AND_COMPRESSION;
      gbp_sio_next(GBP_SIO_MODE_RESET, 0);
      gbp_sio.SINOutputPinState = false;
      break;
  }

  gbp_sio.SINOutputPinState = (gbp_sio.bitMaskMap & gbp_sio.tx_buff) > 0;
  digitalWrite(PIN_GB_SIN, gbp_sio.SINOutputPinState ? HIGH : LOW);
}

// ---- Image / tile decoder (loop() side) ---------------------------------------
static void gbp_image_reset() {
  gbp_job_started = false;
  gbp_tile_pos   = 0;
  gbp_tile_count = 0;
  memset(gbp_pixel_buf, 0, sizeof(gbp_pixel_buf));
}

static void gbp_decode_tile() {
  uint16_t tile_x = gbp_tile_count % GBP_TILES_WIDE;
  uint16_t tile_y = gbp_tile_count / GBP_TILES_WIDE;
  gbp_tile_count++;
  if (tile_y >= GBP_TILES_HIGH) { gbp_tiles_dropped++; return; }   // more data than the image holds

  for (int row = 0; row < 8; row++) {
    uint8_t  lo      = gbp_tile_buf[row * 2];
    uint8_t  hi      = gbp_tile_buf[row * 2 + 1];
    uint16_t pixel_y = tile_y * 8 + row;
    for (int col = 0; col < 8; col++) {
      uint8_t shade = ((hi >> (7 - col)) & 1) << 1 | ((lo >> (7 - col)) & 1);
      gbp_pixel_buf[pixel_y * GB_IMG_WIDTH + tile_x * 8 + col] = shade;
    }
    // Last tile of this tile-row: the 8 pixel rows are complete
    if (tile_x == GBP_TILES_WIDE - 1 && gbp_on_row) {
      uint8_t row_px[GB_IMG_WIDTH];
      memcpy(row_px, &gbp_pixel_buf[pixel_y * GB_IMG_WIDTH], GB_IMG_WIDTH);
      gbp_on_row(row_px, pixel_y);
    }
  }
}

static inline void gbp_feed_tile_byte(uint8_t b) {
  gbp_tile_buf[gbp_tile_pos++] = b;
  if (gbp_tile_pos >= GBP_TILE_SIZE_IN_BYTE) {
    gbp_tile_pos = 0;
    gbp_decode_tile();
  }
}

static void gbp_feed_payload(const uint8_t* p, uint16_t n, uint8_t compression) {
#if GBP_SUPPORT_RLE
  if (compression) {
    // control < 0x80: copy (ctrl+1) literal bytes; control >= 0x80: repeat next byte (ctrl&0x7F)+2 times
    uint16_t i = 0;
    while (i < n) {
      uint8_t c = p[i++];
      if (c & 0x80) {
        if (i >= n) break;
        uint8_t v = p[i++];
        for (uint16_t k = 0; k < (uint16_t)((c & 0x7F) + 2); k++) gbp_feed_tile_byte(v);
      } else {
        for (uint16_t k = 0; k < (uint16_t)(c + 1) && i < n; k++) gbp_feed_tile_byte(p[i++]);
      }
    }
    return;
  }
#endif
  (void)compression;
  for (uint16_t i = 0; i < n; i++) gbp_feed_tile_byte(p[i]);
}

// ---- loop() packet parser -------------------------------------------------------
// Consumes the ring: [88 33] cmd comp lenL lenH data... csumL csumH dev status
enum { LP_SYNC = 0, LP_HEADER, LP_PAYLOAD, LP_CHECKSUM, LP_STATUS };
static uint8_t  lp_state = LP_SYNC;
static uint8_t  lp_sync0 = 0, lp_sync1 = 0;
static uint8_t  lp_hdr[4];
static uint8_t  lp_hdr_i = 0, lp_cmd = 0, lp_comp = 0, lp_csum_i = 0, lp_csum_lo = 0, lp_stat_i = 0;
static uint16_t lp_dlen = 0, lp_data_i = 0, lp_sum = 0, lp_csum = 0;
static bool     lp_oversize = false;
static uint8_t  gbp_payload[GBP_MAX_PAYLOAD];

static void gbp_lp_reset() {
  lp_state = LP_SYNC;
  lp_sync0 = lp_sync1 = 0;
}

static void gbp_lp_packet_done() {
  lp_state = LP_SYNC;                       // set first: callbacks below may call printer_reset()
  lp_sync0 = lp_sync1 = 0;

  bool ok = !lp_oversize;
#if GBP_ENFORCE_CHECKSUM
  if (lp_sum != lp_csum) ok = false;
#endif
  if (!ok) {
    gbp_csum_errors++;
    Serial.printf("[Printer] Dropped packet cmd=0x%02X len=%u (checksum got 0x%04X expected 0x%04X%s)\n",
                  lp_cmd, (unsigned)lp_dlen, (unsigned)lp_csum, (unsigned)lp_sum,
                  lp_oversize ? ", oversize" : "");
    return;
  }

  switch (lp_cmd) {
    case GBP_CMD_INIT:
      gbp_image_reset();                    // new print job
      break;
    case GBP_CMD_DATA:
      if (lp_dlen > 0) {
        if (!gbp_job_started) { gbp_job_started = true; if (gbp_on_start) gbp_on_start(); }
        gbp_feed_payload(gbp_payload, lp_dlen, lp_comp);
      }
      break;
    case GBP_CMD_PRINT:
      if (gbp_tile_count > 0) {
        if (gbp_on_image) gbp_on_image(gbp_pixel_buf);
        gbp_image_ready = true;
        gbp_image_reset();
      }
      break;
    default: break;
  }
}

static void gbp_lp_feed(uint8_t b) {
  switch (lp_state) {
    case LP_SYNC:
      lp_sync0 = lp_sync1;
      lp_sync1 = b;
      if (lp_sync0 == GBP_SYNC_WORD_0 && lp_sync1 == GBP_SYNC_WORD_1) {
        lp_state = LP_HEADER;
        lp_hdr_i = 0;
        lp_sync0 = lp_sync1 = 0;
      }
      break;

    case LP_HEADER:
      lp_hdr[lp_hdr_i++] = b;
      if (lp_hdr_i < 4) break;
      lp_cmd  = lp_hdr[0];
      lp_comp = lp_hdr[1];
      lp_sum  = (uint16_t)(lp_hdr[0] + lp_hdr[1] + lp_hdr[2] + lp_hdr[3]);
      {
        uint16_t len = lp_hdr[2] | ((uint16_t)lp_hdr[3] << 8);
        // mirror the ISR: only DATA (len>0) and PRINT carry a payload; PRINT is clamped to 4
        if (lp_cmd == GBP_CMD_PRINT)               lp_dlen = (len > 4) ? 4 : len;
        else if (lp_cmd == GBP_CMD_DATA && len > 0) lp_dlen = len;
        else                                        lp_dlen = 0;
        if (lp_cmd == GBP_CMD_PRINT && len == 0)    lp_dlen = 0;
      }
      lp_oversize = (lp_dlen > GBP_MAX_PAYLOAD);
      lp_data_i = 0;
      lp_csum_i = 0;
      lp_state  = (lp_dlen > 0) ? LP_PAYLOAD : LP_CHECKSUM;
      break;

    case LP_PAYLOAD:
      if (!lp_oversize) gbp_payload[lp_data_i] = b;
      lp_data_i++;
      lp_sum = (uint16_t)(lp_sum + b);
      if (lp_data_i >= lp_dlen) { lp_state = LP_CHECKSUM; lp_csum_i = 0; }
      break;

    case LP_CHECKSUM:
      if (lp_csum_i == 0) { lp_csum_lo = b; lp_csum_i = 1; }
      else { lp_csum = (uint16_t)(lp_csum_lo | ((uint16_t)b << 8)); lp_state = LP_STATUS; lp_stat_i = 0; }
      break;

    case LP_STATUS:                          // device id + status bytes echoed by the ISR
      if (++lp_stat_i >= 2) gbp_lp_packet_done();
      break;
  }
}

bool printer_update() {
  // Idle timeout: abandon a half-received packet and make the ISR hunt for sync again
  if (gbp_active && (millis() - gbp_last_byte_ms) > GBP_PKT10_TIMEOUT_MS) {
    gbp_active     = false;
    gbp_resync_req = true;
    gbp_lp_reset();
    gbp_ring_tail  = gbp_ring_head;          // discard stale bytes (consumer-side reset)
  }

  uint32_t o = gbp_overflows;
  if (o < gbp_overflow_seen) gbp_overflow_seen = 0;          // counter was reset by printer_init()
  if (o != gbp_overflow_seen) {
    Serial.printf("[Printer] WARNING: %lu bytes lost - loop() is too slow while the Game Boy is printing\n",
                  (unsigned long)(o - gbp_overflow_seen));
    gbp_overflow_seen = o;
  }

  uint8_t b;
  while (gbp_ring_pop(&b)) gbp_lp_feed(b);

  if (gbp_image_ready) {
    gbp_image_ready = false;
    return true;
  }
  return false;
}

// ---- Public functions -----------------------------------------------------------
void printer_init(ImageReadyCallback on_image, RowReadyCallback on_row) {
  gbp_on_image = on_image;
  gbp_on_row   = on_row;

  memset(&gbp_sio,   0, sizeof(gbp_sio));
  memset(&gbp_pktIO, 0, sizeof(gbp_pktIO));
  gbp_ring_head = gbp_ring_tail = 0;
  gbp_overflows = 0;
  gbp_overflow_seen = 0;
  gbp_active = false;
  gbp_resync_req = false;
  gbp_lp_reset();
  gbp_image_reset();

  pinMode(PIN_GB_SOUT, INPUT);
  pinMode(PIN_GB_CLK,  INPUT);
  pinMode(PIN_GB_SIN,  OUTPUT);
  digitalWrite(PIN_GB_SIN, LOW);

  attachInterrupt(digitalPinToInterrupt(PIN_GB_CLK),
                  gbp_serialClock_ISR, RISING);

  Serial.println("[Printer] Ready. Waiting for Game Boy...");
}

bool printer_receiving() {
  return gbp_active && (millis() - gbp_last_byte_ms) <= GBP_PKT10_TIMEOUT_MS;
}

// Safe to call from inside the image callback. Touches loop()-side state only;
// the ISR keeps its own sync so the Game Boy's INQUIRY polling is not disturbed.
void printer_reset() {
  gbp_ring_tail = gbp_ring_head;
  gbp_lp_reset();
  gbp_image_reset();
  gbp_image_ready = false;
}

void printer_set_start_callback(PrintStartCallback cb) { gbp_on_start = cb; }
uint32_t printer_checksum_errors()  { return gbp_csum_errors; }
uint32_t printer_buffer_overflows() { return gbp_overflows; }
