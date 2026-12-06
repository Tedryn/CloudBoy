// =============================================================================
// auth.h -- User accounts and session management
// =============================================================================
// Two accounts: GUEST (viewer) and ADMIN. (ROLE_FAMILY is no longer used.)
//   GUEST  -- view and download pictures.
//   ADMIN  -- everything: camera, Game Boy printing, settings, delete, power off.
//
// (old text:) Three roles:
//
//   ROLE_VIEWER  -- read-only gallery. Cannot download, delete, or change settings.
//   ROLE_FAMILY  -- gallery (with downloads) + camera tab + GB live print tab.
//   ROLE_ADMIN   -- full access: all tabs + settings + delete + power off.
//
// Session flow:
//   1. Browser POSTs to /login with { "password": "..." }
//   2. Server matches password -> assigns role -> generates random token
//   3. Token returned as JSON: { "token": "abc123", "role": "admin" }
//   4. Browser stores token in sessionStorage, sends it in every request
//      as a query param: /img/1?token=abc123
//      or as a header:   Authorization: Bearer abc123
//   5. Server calls auth_check(token) -> returns role or ROLE_NONE
//   6. Sessions expire after SESSION_TIMEOUT_MS of inactivity
//
// Tokens are stored in RAM -- they are lost on reboot (users must log in again).
// This is intentional and fine for a local device.
// =============================================================================

#pragma once
#include <Arduino.h>
#include "config.h"

typedef enum {
  ROLE_NONE   = 0,  // Not logged in / invalid token
  ROLE_VIEWER = 1,  // Public read-only gallery
  ROLE_FAMILY = 2,  // Camera + GB + gallery with downloads
  ROLE_ADMIN  = 3,  // Full access
} UserRole;

// Initialise the auth system. Call once in setup().
void auth_init();

// Attempt login with a password. Returns a session token on success,
// or an empty string if the password is wrong.
// role_out receives the granted role.
String auth_login(const String& password, UserRole& role_out);

// Validate a token. Returns the role, or ROLE_NONE if invalid/expired.
// Also resets the inactivity timer for this session.
UserRole auth_check(const String& token);

// Revoke a session (logout).
void auth_logout(const String& token);

// Role capability checks -- use these to gate endpoints cleanly.
bool auth_can_view_gallery(UserRole r);    // VIEWER+
bool auth_can_download(UserRole r);        // FAMILY+
bool auth_can_use_camera(UserRole r);      // FAMILY+
bool auth_can_use_gb_printer(UserRole r);  // FAMILY+
bool auth_can_access_settings(UserRole r); // ADMIN only
bool auth_can_delete(UserRole r);          // ADMIN only
bool auth_can_shutdown(UserRole r);        // ADMIN only

// Human-readable role name for JSON responses
const char* auth_role_name(UserRole r);

// =============================================================================
#include <esp_random.h>  // for esp_random() -- hardware RNG on ESP32

// Max concurrent sessions (one per connected browser tab)
#define MAX_SESSIONS 8

struct Session {
  char     token[SESSION_TOKEN_LEN * 2 + 1];  // hex string
  UserRole role;
  uint32_t last_active_ms;
  bool     active;
};

static Session sessions[MAX_SESSIONS];

void auth_init() {
  memset(sessions, 0, sizeof(sessions));
}

static String make_token() {
  // Generate SESSION_TOKEN_LEN random bytes, encode as hex
  String t = "";
  t.reserve(SESSION_TOKEN_LEN * 2);
  for (int i = 0; i < SESSION_TOKEN_LEN; i++) {
    uint8_t b = (uint8_t)(esp_random() & 0xFF);
    if (b < 16) t += '0';
    t += String(b, HEX);
  }
  return t;
}

static void expire_old_sessions() {
  uint32_t now = millis();
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (sessions[i].active) {
      if (now - sessions[i].last_active_ms > SESSION_TIMEOUT_MS) {
        sessions[i].active = false;
        Serial.printf("[Auth] Session expired: %s\n", sessions[i].token);
      }
    }
  }
}

String auth_login(const String& password, UserRole& role_out) {
  expire_old_sessions();

  // Match password to role
  UserRole role = ROLE_NONE;
  if      (password == ACCOUNT_VIEWER_PASS) role = ROLE_VIEWER;
  else if (password == ACCOUNT_ADMIN_PASS)  role = ROLE_ADMIN;

  if (role == ROLE_NONE) {
    Serial.println("[Auth] Login failed -- wrong password.");
    role_out = ROLE_NONE;
    return "";
  }

  // Find a free session slot
  int slot = -1;
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (!sessions[i].active) { slot = i; break; }
  }
  if (slot < 0) {
    // All slots full -- evict the oldest session
    uint32_t oldest_t = UINT32_MAX;
    for (int i = 0; i < MAX_SESSIONS; i++) {
      if (sessions[i].last_active_ms < oldest_t) {
        oldest_t = sessions[i].last_active_ms;
        slot = i;
      }
    }
  }

  String token = make_token();
  strncpy(sessions[slot].token, token.c_str(), sizeof(sessions[slot].token) - 1);
  sessions[slot].role           = role;
  sessions[slot].last_active_ms = millis();
  sessions[slot].active         = true;

  Serial.printf("[Auth] Login OK -- role: %s\n", auth_role_name(role));
  role_out = role;
  return token;
}

UserRole auth_check(const String& token) {
  if (token.length() == 0) return ROLE_NONE;
  expire_old_sessions();
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (sessions[i].active &&
        token.equals(sessions[i].token)) {
      sessions[i].last_active_ms = millis();  // refresh timeout
      return sessions[i].role;
    }
  }
  return ROLE_NONE;
}

void auth_logout(const String& token) {
  for (int i = 0; i < MAX_SESSIONS; i++) {
    if (sessions[i].active && token.equals(sessions[i].token)) {
      sessions[i].active = false;
      Serial.println("[Auth] Logged out.");
      return;
    }
  }
}

// Role capability checks
bool auth_can_view_gallery(UserRole r)    { return r >= ROLE_VIEWER; }
bool auth_can_download(UserRole r)        { return r >= ROLE_VIEWER; }   // guests may download
bool auth_can_use_camera(UserRole r)      { return r >= ROLE_ADMIN;  }
bool auth_can_use_gb_printer(UserRole r)  { return r >= ROLE_ADMIN;  }
bool auth_can_access_settings(UserRole r) { return r >= ROLE_ADMIN;  }
bool auth_can_delete(UserRole r)          { return r >= ROLE_ADMIN;  }
bool auth_can_shutdown(UserRole r)        { return r >= ROLE_ADMIN;  }

const char* auth_role_name(UserRole r) {
  switch (r) {
    case ROLE_VIEWER: return "viewer";
    case ROLE_FAMILY: return "family";
    case ROLE_ADMIN:  return "admin";
    default:          return "none";
  }
}

