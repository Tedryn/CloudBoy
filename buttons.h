// =============================================================================
// buttons.h -- Physical button handler
// =============================================================================
// Handles two buttons with debounce and long-press detection.
// Button A (GPIO5) = Photo
// Button B (GPIO6) = Video start/stop
//
// Both buttons use INPUT_PULLUP (no external resistors needed).
// Press = pin reads LOW. Idle = pin reads HIGH.
// =============================================================================

#pragma once
#include <Arduino.h>
#include "config.h"

typedef enum {
  BTN_EVENT_NONE,
  BTN_A_SHORT,   // Button A quick press -> take photo
  BTN_A_LONG,    // Button A held 2s    -> (future use / toggle mode)
  BTN_B_SHORT,   // Button B quick press -> start/stop video
  BTN_B_LONG,    // Button B held 2s    -> (future use)
} ButtonEvent;

void        buttons_init();
ButtonEvent buttons_poll();   // call in loop(), returns event or BTN_EVENT_NONE

// =============================================================================
struct BtnState {
  int      pin;
  bool     last_raw;         // last raw reading
  bool     stable;           // debounced state (true = pressed / LOW)
  uint32_t last_change_ms;   // when state last changed
  bool     long_fired;       // has long-press event fired for this press?
};

static BtnState btn_a = { PIN_BTN_PHOTO, false, false, 0, false };
static BtnState btn_b = { PIN_BTN_VIDEO, false, false, 0, false };

void buttons_init() {
  if (PIN_BTN_PHOTO >= 0) {
    pinMode(PIN_BTN_PHOTO, INPUT_PULLUP);
  }
  if (PIN_BTN_VIDEO >= 0) {
    pinMode(PIN_BTN_VIDEO, INPUT_PULLUP);
  }
}

// Process one button, return event or BTN_EVENT_NONE
static ButtonEvent process_btn(BtnState& b, ButtonEvent short_ev, ButtonEvent long_ev) {
  if (b.pin < 0) return BTN_EVENT_NONE;

  bool raw = (digitalRead(b.pin) == LOW);  // LOW = pressed

  if (raw != b.last_raw) {
    b.last_raw = raw;
    b.last_change_ms = millis();
  }

  // Debounce: state must be stable for BTN_DEBOUNCE_MS
  if ((millis() - b.last_change_ms) < BTN_DEBOUNCE_MS) {
    return BTN_EVENT_NONE;
  }

  bool prev_stable = b.stable;
  b.stable = raw;

  if (b.stable) {
    // Button is held down
    if (!b.long_fired &&
        (millis() - b.last_change_ms) >= BTN_LONG_MS) {
      b.long_fired = true;
      return long_ev;
    }
  } else {
    // Button was just released
    if (prev_stable && !b.long_fired) {
      // Was a short press
      b.long_fired = false;
      return short_ev;
    }
    b.long_fired = false;
  }

  return BTN_EVENT_NONE;
}

ButtonEvent buttons_poll() {
  ButtonEvent e;
  e = process_btn(btn_a, BTN_A_SHORT, BTN_A_LONG);
  if (e != BTN_EVENT_NONE) return e;
  e = process_btn(btn_b, BTN_B_SHORT, BTN_B_LONG);
  return e;
}

