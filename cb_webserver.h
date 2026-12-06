// =============================================================================
// webserver.h -- HTTP + WebSocket server with authentication (v4)
// =============================================================================
// All endpoints now require a valid session token except /login and /logout.
// Token is passed as ?token=xxx query parameter on every request.
//
// NEW ENDPOINTS:
//   POST /login    -> { "password": "..." } -> { "token": "...", "role": "..." }
//   POST /logout   -> { "token": "..." }    -> logs out session
//   GET  /whoami   -> returns current role for a token
//
// ACCESS CONTROL SUMMARY:
//   /login, /logout, /whoami       -- no token needed
//   GET  /thumb/*, /img/*          -- VIEWER+
//   GET  /photo/*, /video/*        -- VIEWER+ (photo) / FAMILY+ (download)
//   POST /photo, /video/*          -- FAMILY+
//   GET  /stream                   -- FAMILY+
//   GET  /status, /images, etc.    -- VIEWER+
//   POST /delete/*, /deleteall     -- ADMIN
//   GET  /setres, /setframe, etc.  -- ADMIN
//   POST /shutdown, /reboot        -- ADMIN
//   GET  /upload-www, /upload-bg   -- ADMIN
// =============================================================================

#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <esp_system.h>
#include <Preferences.h>
#include <vector>
#include <algorithm>
#include "config.h"

void webserver_init();
void webserver_start();
void webserver_update();
bool webserver_active();
String webserver_ip();

void webserver_notify_print_start();
void webserver_notify_print_row(uint16_t row_y, const uint8_t* pixels);
void webserver_notify_print_done(uint16_t img_num);
void webserver_notify_photo_saved(uint16_t num, uint32_t size);
void webserver_notify_video_saved(uint16_t num, uint32_t frames, uint32_t size);
void webserver_notify_recording_tick(uint32_t elapsed_ms, uint32_t frames);
void webserver_notify_camera_event(const char* event);
void webserver_notify_camera_error(const char* msg);
void webserver_set_export_res(uint8_t idx);
void webserver_set_frame(bool enabled);
void webserver_shutdown();

// =============================================================================
static WebServer        http(WEB_SERVER_PORT);
static WebSocketsServer ws(WS_PORT);
static bool    srv_active  = false;
static uint8_t export_res  = DEFAULT_EXPORT_RES;
static bool    frame_on    = false;
static uint32_t boot_ms    = 0;
static bool    streaming   = false;
static DNSServer dns;
static bool    dns_on      = false;
static uint32_t diag_ms    = 0;

static void ws_bcast(const String& j) {
  String tmp = j;               // broadcastTXT needs non-const ref in core 2.x
  ws.broadcastTXT(tmp);
}

// ===== CloudBoy additions: file lists, safe deletes, row batching, diagnostics, user data =====

// Numbers of the files that actually exist (IMG005.bmp -> 5). The gallery used to assume
// 1..count, so deleting one image left a hole: a broken card appeared and the last image vanished.
static void collect_nums(const char* dir, const char* prefix, const char* ext, std::vector<uint16_t>& out) {
  out.clear();
  if (!storage_ready()) return;
  File d = SD.open(dir);
  if (!d) return;
  String pre = String(prefix); pre.toUpperCase();
  String ex  = String(ext);    ex.toUpperCase();
  while (File f = d.openNextFile()) {
    if (!f.isDirectory()) {
      String nm = String(f.name());
      int sl = nm.lastIndexOf('/');
      if (sl >= 0) nm = nm.substring(sl + 1);
      nm.toUpperCase();
      if (nm.length() > pre.length() + ex.length() && nm.startsWith(pre) && nm.endsWith(ex)) {
        int n = nm.substring(pre.length(), nm.length() - ex.length()).toInt();
        if (n > 0 && n <= 999) out.push_back((uint16_t)n);
      }
    }
    f.close();
  }
  d.close();
  std::sort(out.begin(), out.end());
}

static String nums_json(const std::vector<uint16_t>& v) {
  String j = "{\"count\":" + String((unsigned)v.size()) + ",\"nums\":[";
  for (size_t i = 0; i < v.size(); i++) { if (i) j += ','; j += String((unsigned)v[i]); }
  j += "]}";
  return j;
}

// Removing a file that is already gone counts as success (the gallery just needs to refresh).
static bool delete_file(const char* path) {
  if (!SD.exists(path)) return true;
  if (SD.remove(path)) return true;
  delay(40);
  return SD.remove(path);
}

// Game Boy print rows: one WebSocket message per 8 pixel rows, 4 pixels per byte as hex.
// (Before: one message per row with 160 decimal numbers. The first burst on a fresh
// connection could overflow the TCP send buffer and the live view stopped after row 0.)
#define RB_ROWS 8
static uint8_t rb_data[RB_ROWS][GB_IMG_WIDTH / 4];
static int16_t rb_first = -1;
static uint8_t rb_n = 0;

static String rows_json(int16_t first, uint8_t n, const uint8_t data[][GB_IMG_WIDTH / 4]) {
  static const char hx[] = "0123456789abcdef";
  String j;
  j.reserve(48 + (size_t)n * (GB_IMG_WIDTH / 2));
  j += "{\"type\":\"print_rows\",\"row\":"; j += String((int)first);
  j += ",\"n\":"; j += String((int)n);
  j += ",\"d\":\"";
  for (uint8_t r = 0; r < n; r++)
    for (int i = 0; i < GB_IMG_WIDTH / 4; i++) { uint8_t b = data[r][i]; j += hx[b >> 4]; j += hx[b & 15]; }
  j += "\"}";
  return j;
}
static void rb_flush() {
  if (rb_n == 0) { rb_first = -1; return; }
  if (ws.connectedClients() > 0) ws_bcast(rows_json(rb_first, rb_n, rb_data));
  rb_n = 0; rb_first = -1;
}
static void rb_add(uint16_t r, const uint8_t* p) {
  if (rb_n > 0 && r != (uint16_t)(rb_first + rb_n)) rb_flush();
  if (rb_n == 0) rb_first = (int16_t)r;
  for (int i = 0; i < GB_IMG_WIDTH / 4; i++)
    rb_data[rb_n][i] = (uint8_t)(((p[4*i] & 3) << 6) | ((p[4*i+1] & 3) << 4) | ((p[4*i+2] & 3) << 2) | (p[4*i+3] & 3));
  rb_n++;
  if (rb_n >= RB_ROWS) rb_flush();
}

// Is this request meant for CloudBoy itself? Anything else (phone connectivity checks,
// typed names such as http://cloudboy/) is redirected to the real address.
static bool host_is_local(String host, const String& ip) {
  host.toLowerCase();
  if (host.length() == 0 || host == ip || host.startsWith(ip + ":")) return true;
  if (host == "cloudboy.local" || host.startsWith("cloudboy.local:")) return true;
  return false;
}


// ---- Internet access through a home router (the hotspot keeps running) ----------------------
// Credentials live in flash (Preferences), never on the SD card, and are never sent back to the page.
static Preferences cb_prefs;
static String   r_ssid, r_pass;
static bool     r_on = false, r_apply_pending = false;
static uint32_t r_last_try = 0;


// ---- remembered routers: up to 8 networks that connected successfully (most recent first) ----
#define KNOWN_MAX 8
static String kn_ssid[KNOWN_MAX], kn_pass[KNOWN_MAX];
static int    kn_n = 0;
static bool   r_recorded = false;
static void known_load() {
  cb_prefs.begin("cloudboy", true);
  kn_n = cb_prefs.getInt("kn", 0); if (kn_n < 0 || kn_n > KNOWN_MAX) kn_n = 0;
  for (int i = 0; i < kn_n; i++) { kn_ssid[i] = cb_prefs.getString((String("ks") + i).c_str(), ""); kn_pass[i] = cb_prefs.getString((String("kp") + i).c_str(), ""); }
  cb_prefs.end();
}
static void known_save() {
  cb_prefs.begin("cloudboy", false);
  cb_prefs.putInt("kn", kn_n);
  for (int i = 0; i < kn_n; i++) { cb_prefs.putString((String("ks") + i).c_str(), kn_ssid[i]); cb_prefs.putString((String("kp") + i).c_str(), kn_pass[i]); }
  cb_prefs.end();
}
static int known_find(const String& s) { for (int i = 0; i < kn_n; i++) if (kn_ssid[i] == s) return i; return -1; }
static void known_remove(const String& s) {
  int k = known_find(s); if (k < 0) return;
  for (int i = k; i < kn_n - 1; i++) { kn_ssid[i] = kn_ssid[i + 1]; kn_pass[i] = kn_pass[i + 1]; }
  kn_n--; kn_ssid[kn_n] = ""; kn_pass[kn_n] = "";
}
static void known_add(const String& s, const String& p) {
  if (!s.length()) return;
  known_remove(s);
  if (kn_n >= KNOWN_MAX) kn_n = KNOWN_MAX - 1;                       // drop the oldest
  for (int i = kn_n; i > 0; i--) { kn_ssid[i] = kn_ssid[i - 1]; kn_pass[i] = kn_pass[i - 1]; }
  kn_ssid[0] = s; kn_pass[0] = p; kn_n++;
  known_save();
}

static void router_load() {
  cb_prefs.begin("cloudboy", true);
  r_ssid = cb_prefs.getString("rs", ""); r_pass = cb_prefs.getString("rp", ""); r_on = cb_prefs.getBool("re", false);
  cb_prefs.end();
  known_load();
}
static void router_save() {
  cb_prefs.begin("cloudboy", false);
  cb_prefs.putString("rs", r_ssid); cb_prefs.putString("rp", r_pass); cb_prefs.putBool("re", r_on);
  cb_prefs.end();
}
static void router_connect() {
  if (!(r_on && r_ssid.length())) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.begin(r_ssid.c_str(), r_pass.c_str());
  r_last_try = millis();
  Serial.printf("[Router] Connecting to '%s'...\n", r_ssid.c_str());
}
static void router_disconnect() {
  WiFi.disconnect(false);
  WiFi.mode(WIFI_AP);
  Serial.println("[Router] Disconnected (hotspot still on)");
}
static void router_poll() {          // called from loop(): apply changes, retry dropped connections
  if (r_apply_pending) { r_apply_pending = false; if (r_on && r_ssid.length()) router_connect(); else router_disconnect(); }
  if (r_on && r_ssid.length() && WiFi.status() != WL_CONNECTED && millis() - r_last_try > 30000) {
    WiFi.reconnect(); r_last_try = millis();
  }
  if (WiFi.status() == WL_CONNECTED) {          // a connection that worked goes into the remembered list
    if (!r_recorded && r_on && r_ssid.length() && WiFi.SSID() == r_ssid) { known_add(r_ssid, r_pass); r_recorded = true; }
  } else r_recorded = false;
}

// minimal JSON helpers for the flat objects the page sends
static String json_str_field(const String& body, const char* key) {
  String pat = String("\"") + key + "\"";
  int k = body.indexOf(pat); if (k < 0) return "";
  k = body.indexOf(':', k + pat.length()); if (k < 0) return "";
  k++; while (k < (int)body.length() && (body[k] == ' ' || body[k] == '\t')) k++;
  if (k >= (int)body.length() || body[k] != '"') return "";
  k++; String out;
  while (k < (int)body.length() && body[k] != '"') {
    char ch = body[k];
    if (ch == '\\' && k + 1 < (int)body.length()) { k++; char e = body[k]; out += (e == 'n') ? '\n' : (e == 't') ? '\t' : e; }
    else out += ch;
    k++;
  }
  return out;
}
static bool json_bool_field(const String& body, const char* key, bool def) {
  String pat = String("\"") + key + "\"";
  int k = body.indexOf(pat); if (k < 0) return def;
  k = body.indexOf(':', k + pat.length()); if (k < 0) return def;
  k++; while (k < (int)body.length() && body[k] == ' ') k++;
  if (body.substring(k, k + 4) == "true") return true;
  if (body.substring(k, k + 5) == "false") return false;
  return def;
}
static String json_escape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) { char ch = s[i]; if (ch == '"' || ch == '\\') { o += '\\'; o += ch; } else if ((uint8_t)ch >= 32) o += ch; }
  return o;
}

static bool wifi_ap_begin() {
  WiFi.mode(WIFI_AP);
  const char* pw = WIFI_AP_PASS;
  bool has_pw = (pw && pw[0]);
  bool ok = has_pw ? WiFi.softAP(WIFI_AP_SSID, pw, 1, 0, 6)
                   : WiFi.softAP(WIFI_AP_SSID, (const char*)nullptr, 1, 0, 6);   // empty password = open network
  if (!ok && !has_pw) {
    Serial.println("[WiFi] Open hotspot failed - falling back to password 'cloudboy1'");
    ok = WiFi.softAP(WIFI_AP_SSID, "cloudboy1", 1, 0, 6);
  }
  Serial.println(ok ? "[WiFi] Hotspot started" : "[WiFi] HOTSPOT FAILED TO START");
  delay(100);
  if (ok) { router_load(); router_connect(); }
  return ok;
}


// ?? Auth helper ??????????????????????????????????????????????????????????????
// Extracts the session token from the current HTTP request.
// Checks the ?token= query parameter first, then Authorization header.
static String get_token() {
  if (http.hasArg("token")) return http.arg("token");
  if (http.hasHeader("Authorization")) {
    String h = http.header("Authorization");
    if (h.startsWith("Bearer ")) return h.substring(7);
  }
  return "";
}

// Returns the role for the current request, or ROLE_NONE.
static UserRole current_role() {
  return auth_check(get_token());
}

// Send a 401 Unauthorized response.
static void send_401(const char* msg = "Login required") {
  http.send(401, "application/json",
    String("{\"ok\":false,\"error\":\"") + msg + "\"}");
}

// Send a 403 Forbidden response.
static void send_403() {
  http.send(403, "application/json",
    "{\"ok\":false,\"error\":\"Insufficient permissions\"}");
}

// ?? Login / logout ???????????????????????????????????????????????????????????
static void h_login() {
  // Accept either JSON body or form parameter
  String password = "";
  if (http.hasArg("plain")) {
    // JSON body -- parse manually (avoid full JSON library overhead)
    String body = http.arg("plain");
    int start = body.indexOf("\"password\"");
    if (start >= 0) {
      int colon = body.indexOf(':', start);
      int q1    = body.indexOf('"', colon + 1);
      int q2    = body.indexOf('"', q1 + 1);
      if (q1 >= 0 && q2 > q1) password = body.substring(q1 + 1, q2);
    }
  }
  if (password.isEmpty() && http.hasArg("password")) {
    password = http.arg("password");
  }

  UserRole role;
  String token = auth_login(password, role);

  if (token.isEmpty()) {
    http.send(401, "application/json",
      "{\"ok\":false,\"error\":\"Wrong password\"}");
    return;
  }

  String j = "{\"ok\":true,\"token\":\"" + token + "\""
             ",\"role\":\"" + auth_role_name(role) + "\""
             ",\"name\":\"" + String(
               role == ROLE_ADMIN  ? "Admin" :
               "Guest") + "\"}";
  http.send(200, "application/json", j);
}

static void h_logout() {
  String token = get_token();
  auth_logout(token);
  http.send(200, "application/json", "{\"ok\":true}");
}

static void h_whoami() {
  UserRole r = current_role();
  String j = "{\"role\":\"" + String(auth_role_name(r)) + "\""
             ",\"name\":\"" + String(
               r == ROLE_ADMIN  ? "Admin" :
               r == ROLE_VIEWER ? "Guest" : "Not logged in") + "\"}";
  http.send(200, "application/json", j);
}

// ?? Status ???????????????????????????????????????????????????????????????????
static void h_status() {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }

  uint8_t batt = battery_available() ? battery_percent() : 255;
  String j = "{";
  j += "\"gb_photos\":"  + String(storage_count())       + ",";
  j += "\"cam_photos\":" + String(camera_count_photos()) + ",";
  j += "\"cam_videos\":" + String(camera_count_videos()) + ",";
  j += "\"battery\":"    + (batt==255?String(-1):String(batt)) + ",";
  j += "\"sd\":"         + String(storage_ready()?"true":"false") + ",";
  j += "\"camera\":"     + String(camera_ready()?"true":"false") + ",";
  j += "\"recording\":"  + String(camera_state()==CAM_RECORDING?"true":"false") + ",";
  j += "\"ip\":\""       + webserver_ip() + "\",";
  j += "\"uptime\":"     + String((millis()-boot_ms)/1000) + ",";
  j += "\"temp_c\":"     + (temp_available() ? String(temp_celsius(), 1) : String(-1)) + ",";
  j += "\"role\":\""     + String(auth_role_name(r)) + "\"";
  j += "}";
  http.sendHeader("Cache-Control","no-cache");
  http.send(200,"application/json",j);
}

static void h_images() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  std::vector<uint16_t> v; collect_nums(PATH_IMAGES, "IMG", ".bmp", v);
  http.send(200, "application/json", nums_json(v));
}
static void h_photos() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  std::vector<uint16_t> v; collect_nums(PATH_PHOTOS, "PHT", ".jpg", v);
  http.send(200, "application/json", nums_json(v));
}
static void h_videos() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  std::vector<uint16_t> v; collect_nums(PATH_VIDEOS, "VID", ".avi", v);
  http.send(200, "application/json", nums_json(v));
}

// ?? GB image serving ?????????????????????????????????????????????????????????
static void serve_gb_image(bool thumb) {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  // Downloads require FAMILY+; thumbnails (gallery view) allow VIEWER+
  if (!thumb && !auth_can_download(r)) { send_403(); return; }

  String uri = http.uri();
  int num = uri.substring(uri.lastIndexOf('/')+1).toInt();
  if (num < 1) { http.send(404,"text/plain","Not found"); return; }

  uint8_t* pixels = (uint8_t*)ps_malloc(GB_IMG_WIDTH*GB_IMG_HEIGHT);
  if (!pixels) pixels = (uint8_t*)malloc(GB_IMG_WIDTH*GB_IMG_HEIGHT);
  if (!pixels || !storage_load(num, pixels)) {
    free(pixels); http.send(500,"text/plain","Load failed"); return;
  }
  uint8_t scale = thumb ? 1 : EXPORT_SCALES[export_res];
  if (!thumb && http.hasArg("res")) {
    uint8_t ri = http.arg("res").toInt();
    if (ri < NUM_EXPORT_SCALES) scale = EXPORT_SCALES[ri];
  }
  uint32_t bsz = bmp_calc_size(scale);
  uint8_t* bmp = (uint8_t*)ps_malloc(bsz);
  if (!bmp) bmp = (uint8_t*)malloc(bsz);
  if (!bmp) { free(pixels); http.send(500,"text/plain","OOM"); return; }
  uint32_t written = bmp_generate(pixels, scale, bmp, bsz);
  free(pixels);
  if (!written) { free(bmp); http.send(500,"text/plain","BMP fail"); return; }
  if (!thumb) {
    char fn[24]; snprintf(fn,24,"IMG%03d.bmp",num);
    http.sendHeader("Content-Disposition",
      String("attachment; filename=\"")+fn+"\"");
  }
  http.sendHeader("Cache-Control", thumb?"max-age=3600":"no-cache");
  http.send_P(200,"image/bmp",(const char*)bmp,written);
  free(bmp);
}

// ?? Camera photo serving ?????????????????????????????????????????????????????
static void serve_cam_photo(bool thumb) {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!thumb && !auth_can_download(r)) { send_403(); return; }

  String uri = http.uri();
  int num = uri.substring(uri.lastIndexOf('/')+1).toInt();
  if (thumb) {   // small thumbnail made when the photo was taken (older photos fall back to the full picture)
    char tp[28]; snprintf(tp, sizeof(tp), "/thumbs/PHT%03d.jpg", num);
    if (SD.exists(tp)) {
      File tf = SD.open(tp, FILE_READ);
      if (tf) { http.sendHeader("Cache-Control", "max-age=86400"); http.streamFile(tf, "image/jpeg"); tf.close(); return; }
    }
  }
  char path[24]; camera_photo_path(num, path);
  if (!SD.exists(path)) { http.send(404,"text/plain","Not found"); return; }
  File f = SD.open(path, FILE_READ);
  if (!f) { http.send(500,"text/plain","Open fail"); return; }
  if (!thumb) {
    char fn[24]; snprintf(fn,24,"PHT%03d.jpg",num);
    http.sendHeader("Content-Disposition",
      String("attachment; filename=\"")+fn+"\"");
  }
  http.sendHeader("Cache-Control","max-age=3600");
  http.streamFile(f,"image/jpeg"); f.close();
}

// ?? Video serving ????????????????????????????????????????????????????????????
static void serve_video() {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!auth_can_download(r)) { send_403(); return; }

  String uri = http.uri();
  int num = uri.substring(uri.lastIndexOf('/')+1).toInt();
  char path[24]; camera_video_path(num, path);
  if (!SD.exists(path)) { http.send(404,"text/plain","Not found"); return; }
  File f = SD.open(path, FILE_READ);
  if (!f) { http.send(500,"text/plain","Open fail"); return; }
  char fn[24]; snprintf(fn,24,"VID%03d.avi",num);
  http.sendHeader("Content-Disposition",
    String("attachment; filename=\"")+fn+"\"");
  http.streamFile(f,"video/avi"); f.close();
}

// ?? MJPEG live stream ?????????????????????????????????????????????????????????
static void h_stream() {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!auth_can_use_camera(r)) { send_403(); return; }
  if (!camera_ready()) { http.send(503,"text/plain","Camera not available"); return; }
  if (camera_state() == CAM_RECORDING) {
    http.send(409,"text/plain","Camera busy: recording in progress"); return;
  }
  sensor_t* s = esp_camera_sensor_get();
  s->set_framesize(s, CAM_STREAM_FRAMESIZE);
  WiFiClient client = http.client();
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: multipart/x-mixed-replace; boundary=frame");
  client.println("Cache-Control: no-cache");
  client.println("Connection: keep-alive");
  client.println();
  streaming = true;
  uint32_t t0 = millis();
  int fb_fail = 0;
  while (client.connected() && streaming && (millis()-t0)<120000) {
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) { printer_update(); if (++fb_fail > 100) break; delay(10); continue; }
    fb_fail = 0;
    client.printf("--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", fb->len);
    client.write(fb->buf, fb->len);
    client.print("\r\n");
    esp_camera_fb_return(fb);
    printer_update();   // keep draining the Game Boy link while the live view runs (this loop can last 120 s)
    delay(1000/VIDEO_FPS);
    yield();
  }
  streaming = false;
  s->set_framesize(s, CAM_PHOTO_FRAMESIZE);
}

// ?? Camera triggers ???????????????????????????????????????????????????????????
static void h_take_photo() {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!auth_can_use_camera(r)) { send_403(); return; }
  if (!camera_ready()) { http.send(503,"application/json","{\"ok\":false,\"msg\":\"Camera not ready\"}"); return; }
  if (camera_state()==CAM_RECORDING) { http.send(409,"application/json","{\"ok\":false,\"msg\":\"Recording in progress\"}"); return; }
  extern void handle_photo_button();
  handle_photo_button();
  http.send(200,"application/json","{\"ok\":true}");
}
static void h_video_start() {
  http.send(410, "application/json", "{\"ok\":false,\"msg\":\"Video recording has been removed\"}"); return;   // feature removed
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!auth_can_use_camera(r)) { send_403(); return; }
  if (!camera_ready()) { http.send(503,"application/json","{\"ok\":false,\"msg\":\"Camera not ready\"}"); return; }
  if (camera_state()==CAM_RECORDING) { http.send(409,"application/json","{\"ok\":false,\"msg\":\"Already recording\"}"); return; }
  extern void handle_video_button();
  handle_video_button();
  http.send(200,"application/json","{\"ok\":true}");
}
static void h_video_stop() {
  UserRole r = current_role();
  if (r == ROLE_NONE) { send_401(); return; }
  if (!auth_can_use_camera(r)) { send_403(); return; }
  if (camera_state()!=CAM_RECORDING) { http.send(400,"application/json","{\"ok\":false,\"msg\":\"Not recording\"}"); return; }
  extern void handle_video_button();
  handle_video_button();
  http.send(200,"application/json","{\"ok\":true}");
}

// ?? Background image ??????????????????????????????????????????????????????????
static void h_bg_get() {
  // public on purpose: the shared look (including the background picture) is shown on the login screen too
  http.sendHeader("Cache-Control", "max-age=3600");
  if (!SD.exists("/www/bg.jpg")) { http.send(404,"text/plain","No BG"); return; }
  File f = SD.open("/www/bg.jpg",FILE_READ);
  http.streamFile(f,"image/jpeg"); f.close();
}
static File upload_file;
static void h_bg_upload_handler() {
  HTTPUpload& u = http.upload();
  if (u.status==UPLOAD_FILE_START) {
    if (!SD.exists("/www")) SD.mkdir("/www");
    SD.remove("/www/bg.jpg");
    upload_file = SD.open("/www/bg.jpg",FILE_WRITE);
  } else if (u.status==UPLOAD_FILE_WRITE && upload_file) {
    upload_file.write(u.buf, u.currentSize);
  } else if (u.status==UPLOAD_FILE_END) {
    if (upload_file) upload_file.close();
    http.send(200,"text/plain","OK");
  }
}
static void h_bg_upload() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
}
static void h_bg_delete() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  SD.remove("/www/bg.jpg"); http.send(200,"text/plain","OK");
}

// ?? Delete handlers ???????????????????????????????????????????????????????????
static void h_delete_gb() {
  if (!auth_can_delete(current_role())) { send_403(); return; }
  int n = http.uri().substring(http.uri().lastIndexOf('/')+1).toInt();
  if (n < 1 || n > 999) { http.send(400,"text/plain","bad number"); return; }
  char p[24]; storage_path(n,p);
  http.send(delete_file(p)?200:500,"text/plain","OK");
}
static void h_deleteall_gb() {
  if (!auth_can_delete(current_role())) { send_403(); return; }
  std::vector<uint16_t> v; collect_nums(PATH_IMAGES, "IMG", ".bmp", v);
  bool ok = true;
  for (uint16_t n : v) { char p[24]; storage_path(n,p); if (!delete_file(p)) ok = false; }
  http.send(ok?200:500,"text/plain",ok?"OK":"Some files could not be deleted");
}
static void h_delete_photo() {
  if (!auth_can_delete(current_role())) { send_403(); return; }
  int n = http.uri().substring(http.uri().lastIndexOf('/')+1).toInt();
  if (n < 1 || n > 999) { http.send(400,"text/plain","bad number"); return; }
  char p[24]; camera_photo_path(n,p); bool ok = delete_file(p);
  { char tp[28]; snprintf(tp, sizeof(tp), "/thumbs/PHT%03d.jpg", n); delete_file(tp); }
  http.send(ok?200:500,"text/plain","OK");
}
static void h_delete_video() {
  if (!auth_can_delete(current_role())) { send_403(); return; }
  int n = http.uri().substring(http.uri().lastIndexOf('/')+1).toInt();
  if (n < 1 || n > 999) { http.send(400,"text/plain","bad number"); return; }
  char p[24]; camera_video_path(n,p); http.send(delete_file(p)?200:500,"text/plain","OK");
}

// ?? www upload ????????????????????????????????????????????????????????????????
static void h_www_upload() {
  HTTPUpload& u = http.upload();
  if (u.status==UPLOAD_FILE_START) {
    if (!SD.exists("/www")) SD.mkdir("/www");
    String path="/www/"+u.filename; SD.remove(path);
    upload_file = SD.open(path,FILE_WRITE);
  } else if (u.status==UPLOAD_FILE_WRITE && upload_file) {
    upload_file.write(u.buf,u.currentSize);
  } else if (u.status==UPLOAD_FILE_END) {
    if (upload_file) upload_file.close();
    http.send(200,"text/plain","Uploaded: "+u.filename);
  }
}

// ?? Settings ??????????????????????????????????????????????????????????????????
static void h_setres() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  if (http.hasArg("v")){uint8_t v=http.arg("v").toInt();if(v<NUM_EXPORT_SCALES)export_res=v;}
  http.send(200,"text/plain","OK");
}
static void h_setframe() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  if (http.hasArg("v")) frame_on=(http.arg("v")=="1");
  http.send(200,"text/plain","OK");
}
static void h_setpalette() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  http.send(200,"text/plain","OK");
}
static void h_reboot() {
  if (!auth_can_shutdown(current_role())) { send_403(); return; }
  http.send(200,"text/plain","Rebooting..."); delay(500); ESP.restart();
}
static void h_setwifi() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  http.send(200,"text/plain","OK"); delay(500); ESP.restart();
}

// ?? Shutdown ??????????????????????????????????????????????????????????????????
static void h_shutdown() {
  if (!auth_can_shutdown(current_role())) { send_403(); return; }
  Serial.println("[Shutdown] Safe shutdown via web UI.");
  if (camera_state()==CAM_RECORDING) {
    Serial.println("[Shutdown] Stopping recording...");
    camera_stop_video(nullptr); delay(200);
  }
  http.send(200,"application/json","{\"ok\":true,\"msg\":\"Safe to power off\"}");
  delay(800);
  Serial.println("[Shutdown] Unmounting SD...");
  SD.end(); delay(100);
  Serial.println("[Shutdown] Stopping WiFi...");
  ws.disconnect(); http.stop();
  if (WIFI_AP_MODE) WiFi.softAPdisconnect(true);
  else              WiFi.disconnect(true);
  delay(200);
  for(int i=0;i<5;i++){
    led_write(1);delay(80);
    led_write(0);delay(80);
  }
  Serial.println("[Shutdown] Entering deep sleep. Safe to cut power.");
  Serial.flush();
  esp_deep_sleep_start();
}

// ===== CloudBoy additions: handlers =====
static void h_diag() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  String j = "{";
  j += "\"uptime_s\":" + String((unsigned long)(millis() / 1000));
  j += ",\"heap_free\":" + String((unsigned)ESP.getFreeHeap());
  j += ",\"heap_min\":" + String((unsigned)ESP.getMinFreeHeap());
  j += ",\"heap_maxblk\":" + String((unsigned)ESP.getMaxAllocHeap());
  j += ",\"psram_free\":" + String((unsigned)ESP.getFreePsram());
  j += ",\"psram_min\":" + String((unsigned)ESP.getMinFreePsram());
  j += ",\"psram_maxblk\":" + String((unsigned)ESP.getMaxAllocPsram());
  j += ",\"reset_reason\":" + String((int)esp_reset_reason());
  j += ",\"boot_crashes\":" + String((unsigned)g_boot_crashes);
  j += ",\"wifi_clients\":" + String((int)WiFi.softAPgetStationNum());
  j += ",\"gb_checksum_errors\":" + String((unsigned long)printer_checksum_errors());
  j += ",\"gb_overflows\":" + String((unsigned long)printer_buffer_overflows());
  j += String(",\"camera_ok\":") + (camera_ready() ? "true" : "false");
  j += String(",\"streaming\":") + (streaming ? "true" : "false");
  j += "}";
  http.send(200, "application/json", j);
}

// Tags, custom palettes and per-image view settings live in one small JSON file.
#define USERDATA_PATH "/www/userdata.json"
#define USERDATA_TMP  "/www/userdata.tmp"
static void h_userdata_get() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  http.sendHeader("Cache-Control", "no-cache");
  if (!storage_ready() || !SD.exists(USERDATA_PATH)) { http.send(200, "application/json", "{}"); return; }
  File f = SD.open(USERDATA_PATH, FILE_READ);
  if (!f) { http.send(200, "application/json", "{}"); return; }
  http.streamFile(f, "application/json");
  f.close();
}
static void h_userdata_post() {
  if (!auth_can_use_gb_printer(current_role())) { send_403(); return; }
  if (!http.hasArg("plain")) { http.send(400, "text/plain", "no body"); return; }
  const String& body = http.arg("plain");
  if (body.length() < 2 || body.length() > 65536 || body[0] != '{') { http.send(400, "text/plain", "bad data"); return; }
  if (!storage_ready()) { http.send(503, "text/plain", "no SD"); return; }
  if (!SD.exists("/www")) SD.mkdir("/www");
  SD.remove(USERDATA_TMP);
  File f = SD.open(USERDATA_TMP, FILE_WRITE);
  if (!f) { http.send(500, "text/plain", "write failed"); return; }
  size_t w = f.print(body);
  f.close();
  if (w != body.length()) { SD.remove(USERDATA_TMP); http.send(500, "text/plain", "short write"); return; }
  SD.remove(USERDATA_PATH);
  if (!SD.rename(USERDATA_TMP, USERDATA_PATH)) { http.send(500, "text/plain", "rename failed"); return; }
  http.send(200, "text/plain", "OK");
}

// Saves a processed picture (e.g. Multiple Exposure) as a new gallery image.
// Body: one character '0'..'3' per pixel (shade), GB_IMG_WIDTH*GB_IMG_HEIGHT characters.
static void h_save_image() {
  if (!auth_can_use_gb_printer(current_role())) { send_403(); return; }
  if (!http.hasArg("plain")) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"no body\"}"); return; }
  const String& b = http.arg("plain");
  const size_t need = (size_t)GB_IMG_WIDTH * GB_IMG_HEIGHT;
  if (b.length() != need) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"bad size\"}"); return; }
  uint8_t* px = (uint8_t*)ps_malloc(need);
  if (!px) px = (uint8_t*)malloc(need);
  if (!px) { http.send(500, "application/json", "{\"ok\":false,\"msg\":\"out of memory\"}"); return; }
  for (size_t i = 0; i < need; i++) px[i] = (uint8_t)((b[i] - '0') & 3);
  uint16_t n = storage_save(px);
  free(px);
  if (n == 0) { http.send(500, "application/json", "{\"ok\":false,\"msg\":\"save failed\"}"); return; }
  http.send(200, "application/json", "{\"ok\":true,\"num\":" + String((unsigned)n) + "}");
}


// ---- Edited copies: PNG (Game Boy pictures) or JPEG (digital photos) made by the page ----
#define EDITS_DIR "/edits"
static int b64_val(int c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}
static size_t b64_decode(const String& in, uint8_t* out, size_t cap) {   // returns bytes written, 0 on error
  size_t n = 0; uint32_t acc = 0; int bits = 0;
  for (size_t i = 0; i < in.length(); i++) {
    char ch = in[i];
    if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ') continue;
    int v = b64_val(ch); if (v < 0) return 0;
    acc = (acc << 6) | (uint32_t)v; bits += 6;
    if (bits >= 8) { bits -= 8; if (n >= cap) return 0; out[n++] = (uint8_t)((acc >> bits) & 0xFF); }
  }
  return n;
}
static void edit_path(int n, const char* ext, char* p, size_t sz) { snprintf(p, sz, EDITS_DIR "/EDT%03d%s", n, ext); }
static bool edit_find(int n, char* p, size_t sz, bool* is_jpg) {      // locate EDT<n>.png or .jpg
  edit_path(n, ".png", p, sz); if (SD.exists(p)) { *is_jpg = false; return true; }
  edit_path(n, ".jpg", p, sz); if (SD.exists(p)) { *is_jpg = true;  return true; }
  return false;
}
static void h_edits() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  std::vector<uint16_t> a, b; collect_nums(EDITS_DIR, "EDT", ".png", a); collect_nums(EDITS_DIR, "EDT", ".jpg", b);
  a.insert(a.end(), b.begin(), b.end()); std::sort(a.begin(), a.end()); a.erase(std::unique(a.begin(), a.end()), a.end());
  http.send(200, "application/json", nums_json(a));
}
static void h_copy_post() {
  if (!auth_can_use_gb_printer(current_role())) { send_403(); return; }
  if (!http.hasArg("plain")) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"no body\"}"); return; }
  const String& b = http.arg("plain");
  if (b.length() < 40 || b.length() > 1400000) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"bad size\"}"); return; }
  if (!storage_ready()) { http.send(503, "application/json", "{\"ok\":false,\"msg\":\"no SD card\"}"); return; }
  size_t cap = b.length() * 3 / 4 + 8;
  uint8_t* buf = (uint8_t*)ps_malloc(cap);
  if (!buf) buf = (uint8_t*)malloc(cap);
  if (!buf) { http.send(500, "application/json", "{\"ok\":false,\"msg\":\"out of memory\"}"); return; }
  size_t n = b64_decode(b, buf, cap);
  bool png = (n >= 33 && buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G');
  bool jpg = (n >= 33 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF);
  if (!png && !jpg) { free(buf); http.send(400, "application/json", "{\"ok\":false,\"msg\":\"not a PNG or JPEG\"}"); return; }
  if (!SD.exists(EDITS_DIR)) SD.mkdir(EDITS_DIR);
  int num = 0; char p[32], q[32]; bool dummy;
  for (int i = 1; i <= 999; i++) { if (!edit_find(i, q, sizeof(q), &dummy)) { num = i; break; } }
  if (!num) { free(buf); http.send(507, "application/json", "{\"ok\":false,\"msg\":\"too many copies\"}"); return; }
  edit_path(num, jpg ? ".jpg" : ".png", p, sizeof(p));
  File f = SD.open(p, FILE_WRITE);
  if (!f) { free(buf); http.send(500, "application/json", "{\"ok\":false,\"msg\":\"cannot write\"}"); return; }
  size_t w = f.write(buf, n); f.close(); free(buf);
  if (w != n) { SD.remove(p); http.send(500, "application/json", "{\"ok\":false,\"msg\":\"short write\"}"); return; }
  http.send(200, "application/json", "{\"ok\":true,\"num\":" + String(num) + "}");
}
static void serve_edit() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  int num = http.uri().substring(http.uri().lastIndexOf('/') + 1).toInt();
  char p[32]; bool jpg = false;
  if (!edit_find(num, p, sizeof(p), &jpg)) { http.send(404, "text/plain", "Not found"); return; }
  File f = SD.open(p, FILE_READ);
  if (!f) { http.send(500, "text/plain", "Open failed"); return; }
  http.sendHeader("Cache-Control", "max-age=86400");
  http.streamFile(f, jpg ? "image/jpeg" : "image/png");
  f.close();
}
static void h_delete_edit() {
  if (!auth_can_delete(current_role())) { send_403(); return; }
  int n = http.uri().substring(http.uri().lastIndexOf('/') + 1).toInt();
  if (n < 1 || n > 999) { http.send(400, "text/plain", "bad number"); return; }
  char p[32]; bool ok = true;
  edit_path(n, ".png", p, sizeof(p)); if (!delete_file(p)) ok = false;
  edit_path(n, ".jpg", p, sizeof(p)); if (!delete_file(p)) ok = false;
  http.send(ok ? 200 : 500, "text/plain", "OK");
}


// ---- Background music: several MP3s on the SD card (/music), the page plays the chosen one ----
#define MUSIC_DIR "/music"
#define MUSIC_LEGACY "/www/music.mp3"
#define MUSIC_MAX_BYTES (12UL * 1024UL * 1024UL)
static File     music_file;
static uint32_t music_bytes = 0;
static bool     music_too_big = false, music_denied = false;
static String   music_name;

static String music_safe_name(const String& in) {       // file names are cleaned so they are safe on the SD card
  String base = in; int a = base.lastIndexOf('/'), b = base.lastIndexOf('\\'); int sl = (a > b) ? a : b;
  if (sl >= 0) base = base.substring(sl + 1);
  String out;
  for (size_t i = 0; i < base.length() && out.length() < 60; i++) {
    char c = base[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_' || c == '.' || c == '(' || c == ')';
    out += ok ? c : '_';
  }
  out.trim();
  while (out.startsWith(".")) out = out.substring(1);
  String low = out; low.toLowerCase();
  if (!low.endsWith(".mp3")) { if (out.length() > 56) out = out.substring(0, 56); out += ".mp3"; }
  if (out == ".mp3") out = "music.mp3";
  return out;
}
static void music_migrate() {                           // the older single-file version stored /www/music.mp3
  if (SD.exists(MUSIC_LEGACY)) { if (!SD.exists(MUSIC_DIR)) SD.mkdir(MUSIC_DIR); SD.rename(MUSIC_LEGACY, MUSIC_DIR "/music.mp3"); }
}
static void h_music_upload_handler() {
  HTTPUpload& u = http.upload();
  if (u.status == UPLOAD_FILE_START) {
    music_bytes = 0; music_too_big = false; music_denied = !auth_can_access_settings(current_role());
    if (music_denied || !storage_ready()) return;
    if (!SD.exists(MUSIC_DIR)) SD.mkdir(MUSIC_DIR);
    music_name = music_safe_name(u.filename);
    String path = String(MUSIC_DIR) + "/" + music_name;
    SD.remove(path.c_str());
    music_file = SD.open(path.c_str(), FILE_WRITE);
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (music_denied || music_too_big || !music_file) return;
    music_bytes += u.currentSize;
    if (music_bytes > MUSIC_MAX_BYTES) { music_too_big = true; music_file.close(); SD.remove((String(MUSIC_DIR) + "/" + music_name).c_str()); return; }
    music_file.write(u.buf, u.currentSize);
  } else if (u.status == UPLOAD_FILE_END) {
    if (music_file) music_file.close();
  }
}
static void h_music_upload() {
  if (music_denied || !auth_can_access_settings(current_role())) { send_403(); return; }
  if (music_too_big) { http.send(413, "application/json", "{\"ok\":false,\"msg\":\"That file is too big (12 MB max)\"}"); return; }
  http.send(200, "application/json", "{\"ok\":true,\"name\":\"" + json_escape(music_name) + "\"}");
}
static void h_music_list() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  http.sendHeader("Cache-Control", "no-cache");
  if (!storage_ready()) { http.send(200, "application/json", "{\"files\":[]}"); return; }
  music_migrate();
  File d = SD.open(MUSIC_DIR);
  if (!d) { http.send(200, "application/json", "{\"files\":[]}"); return; }
  String j = "{\"files\":["; bool first = true;
  while (File f = d.openNextFile()) {
    if (!f.isDirectory()) {
      String nm = String(f.name()); int sl = nm.lastIndexOf('/'); if (sl >= 0) nm = nm.substring(sl + 1);
      String low = nm; low.toLowerCase();
      if (low.endsWith(".mp3")) { if (!first) j += ','; first = false; j += "{\"n\":\"" + json_escape(nm) + "\",\"s\":" + String((unsigned long)f.size()) + "}"; }
    }
    f.close();
  }
  d.close(); j += "]}";
  http.send(200, "application/json", j);
}
static void h_music_get() {
  if (current_role() == ROLE_NONE) { send_401(); return; }
  String path = String(MUSIC_DIR) + "/" + music_safe_name(http.arg("f"));
  if (!storage_ready() || !SD.exists(path.c_str())) { http.send(404, "text/plain", "No such track"); return; }
  File f = SD.open(path.c_str(), FILE_READ);
  if (!f) { http.send(500, "text/plain", "Open failed"); return; }
  http.sendHeader("Cache-Control", "max-age=3600");
  http.streamFile(f, "audio/mpeg");
  f.close();
}
static void h_music_delete() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  String path = String(MUSIC_DIR) + "/" + music_safe_name(http.arg("f"));
  delete_file(path.c_str()); http.send(200, "text/plain", "OK");
}

// ---- Shared look (theme, overlay, background flag): readable before login so every device matches ----
#define PUB_PATH "/www/pub.json"
#define PUB_TMP  "/www/pub.tmp"
static void h_pub_get() {
  http.sendHeader("Cache-Control", "no-cache");
  if (!storage_ready() || !SD.exists(PUB_PATH)) { http.send(200, "application/json", "{}"); return; }
  File f = SD.open(PUB_PATH, FILE_READ);
  if (!f) { http.send(200, "application/json", "{}"); return; }
  http.streamFile(f, "application/json"); f.close();
}
static void h_pub_post() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  if (!http.hasArg("plain")) { http.send(400, "text/plain", "no body"); return; }
  const String& body = http.arg("plain");
  if (body.length() < 2 || body.length() > 4096 || body[0] != '{') { http.send(400, "text/plain", "bad data"); return; }
  if (!storage_ready()) { http.send(503, "text/plain", "no SD"); return; }
  if (!SD.exists("/www")) SD.mkdir("/www");
  SD.remove(PUB_TMP);
  File f = SD.open(PUB_TMP, FILE_WRITE);
  if (!f) { http.send(500, "text/plain", "write failed"); return; }
  size_t w = f.print(body); f.close();
  if (w != body.length()) { SD.remove(PUB_TMP); http.send(500, "text/plain", "short write"); return; }
  SD.remove(PUB_PATH);
  if (!SD.rename(PUB_TMP, PUB_PATH)) { http.send(500, "text/plain", "rename failed"); return; }
  http.send(200, "text/plain", "OK");
}

// ---- Router (internet access) and SD usage ----
static void h_router_get() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  bool conn = (WiFi.status() == WL_CONNECTED);
  String j = String("{\"enabled\":") + (r_on ? "true" : "false") + ",\"ssid\":\"" + json_escape(r_ssid) + "\"";
  j += String(",\"has_pass\":") + (r_pass.length() ? "true" : "false");
  j += String(",\"connected\":") + (conn ? "true" : "false");
  j += ",\"ip\":\"" + (conn ? WiFi.localIP().toString() : String("")) + "\"";
  j += ",\"rssi\":" + String(conn ? (int)WiFi.RSSI() : 0);
  j += ",\"known\":[";
  for (int i = 0; i < kn_n; i++) { if (i) j += ','; j += "\"" + json_escape(kn_ssid[i]) + "\""; }
  j += "]}";
  http.send(200, "application/json", j);
}
static void h_router_post() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  if (!http.hasArg("plain")) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"no data\"}"); return; }
  const String& body = http.arg("plain");
  String ssid = json_str_field(body, "ssid"), pass = json_str_field(body, "pass");
  bool keep = json_bool_field(body, "keep_pass", false), en = json_bool_field(body, "enabled", false);
  String forget = json_str_field(body, "forget");
  if (forget.length()) { known_remove(forget); known_save(); http.send(200, "application/json", "{\"ok\":true}"); return; }
  if (ssid.length() > 32) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"Network name is too long (32 max)\"}"); return; }
  if (en && ssid.length() == 0) { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"Enter the router's network name\"}"); return; }
  if (pass.length() && (pass.length() < 8 || pass.length() > 63)) {
    http.send(400, "application/json", "{\"ok\":false,\"msg\":\"Password must be 8-63 characters\"}"); return;
  }
  String newpass = pass;
  if (!pass.length() && keep) {                  // blank password = use the one already saved for this network
    int k = known_find(ssid);
    if (k >= 0) newpass = kn_pass[k];
    else if (ssid == r_ssid) newpass = r_pass;
    else { http.send(400, "application/json", "{\"ok\":false,\"msg\":\"No saved password for that network - type it in\"}"); return; }
  }
  r_ssid = ssid; r_pass = newpass; r_on = en; r_recorded = false;
  router_save(); r_apply_pending = true;        // applied from loop() after this reply is sent
  http.send(200, "application/json", "{\"ok\":true}");
}
static void h_sdinfo() {
  if (!auth_can_access_settings(current_role())) { send_403(); return; }
  static uint32_t t0 = 0; static uint64_t tot = 0, used = 0;
  if (!storage_ready()) { http.send(200, "application/json", "{\"ok\":false}"); return; }
  if (t0 == 0 || millis() - t0 > 60000) { tot = SD.totalBytes(); used = SD.usedBytes(); t0 = millis(); }   // slow on big cards, so cached
  http.send(200, "application/json", String("{\"ok\":true,\"total_mb\":") + String((unsigned long)(tot / 1048576ULL)) + ",\"used_mb\":" + String((unsigned long)(used / 1048576ULL)) + "}");
}

// -- Root / www ----------------------------------------------------------------
static void h_root() {
  // Serve index.html from SD card at /www/index.html
  if (storage_ready() && SD.exists("/www/index.html")) {
    File f = SD.open("/www/index.html", FILE_READ);
    if (f) {
      http.streamFile(f, "text/html");
      f.close();
      return;
    }
  }
  // SD not ready or file not found
  http.send(200, "text/html",
    "<html><body style='background:#060809;color:#50c878;"
    "font-family:monospace;padding:40px'>"
    "<h2>CloudBoy</h2>"
    "<p>SD card: " + String(storage_ready() ? "mounted" : "NOT MOUNTED") + "</p>"
    "<p>Copy index.html to /www/index.html on the SD card.</p>"
    "</body></html>");
}

// ?? WebSocket event ???????????????????????????????????????????????????????????
static void ws_event(uint8_t num, WStype_t type, uint8_t* payload, size_t len) {
  if (type == WStype_CONNECTED) {
    // Require token in connect URL query: ws://ip:81/?token=xxx
    // WebSocketsServer doesn't expose query params easily, so we send
    // an auth challenge and the client responds.
    ws.sendTXT(num, "{\"type\":\"auth_required\"}");
  } else if (type == WStype_TEXT) {
    String msg = String((char*)payload);
    // First message must be { "token": "xxx" }
    // Subsequent messages are commands: "photo", "video_start", etc.
    if (msg.startsWith("{\"token\"")) {
      int q1 = msg.indexOf('"', msg.indexOf(':'));
      int q2 = msg.indexOf('"', q1+1);
      int q3 = msg.indexOf('"', q2+1);
      if (q1>=0 && q2>q1 && q3>q2) {
        String token = msg.substring(q2+1, q3);
        UserRole r = auth_check(token);
        if (r != ROLE_NONE) {
          String j = "{\"type\":\"auth_ok\",\"role\":\""+String(auth_role_name(r))+"\"}";
          ws.sendTXT(num, j);
          // Send current status
          String s = "{\"type\":\"status\",\"gb_photos\":"+String(storage_count())+
                     ",\"cam_photos\":"+String(camera_count_photos())+
                     ",\"cam_videos\":"+String(camera_count_videos())+
                     ",\"battery\":"+String(battery_available()?(int)battery_percent():-1)+
                     ",\"temp_c\":"+String(temp_available()?temp_celsius():-1.0f,1)+
                     ",\"sd\":"+String(storage_ready()?"true":"false")+
                     ",\"camera\":"+String(camera_ready()?"true":"false")+
                     ",\"ip\":\""+webserver_ip()+"\"}";
          ws.sendTXT(num, s);
        } else {
          ws.sendTXT(num, "{\"type\":\"auth_failed\"}");
          ws.disconnect(num);
        }
      }
    } else if (msg=="photo") {
      extern void handle_photo_button(); handle_photo_button();
    } else if (msg=="video_start"||msg=="video_stop") {
      extern void handle_video_button(); handle_video_button();
    }
  }
}

// =============================================================================
inline void webserver_init() { boot_ms = millis(); auth_init(); }

inline void webserver_start() {
  if (srv_active) return;
  if (WIFI_AP_MODE) {
    wifi_ap_begin();
    Serial.printf("[WiFi] AP: %s  IP: %s\n",
      WIFI_AP_SSID, WiFi.softAPIP().toString().c_str());
  } else {
    WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);
    int t=0; while(WiFi.status()!=WL_CONNECTED&&t++<40){delay(500);Serial.print(".");}
    if(WiFi.status()!=WL_CONNECTED) wifi_ap_begin();
    else Serial.printf("\n[WiFi] %s\n",WiFi.localIP().toString().c_str());
  }
  // Tell WebServer to collect these headers from incoming requests
  // Core 2.x requires an array pointer + count (not variadic arguments)
  const char* headers[] = { "Authorization", "Content-Type" };
  http.collectHeaders(headers, 2);
  http.on("/",             HTTP_GET,  h_root);
  http.on("/login",        HTTP_POST, h_login);
  http.on("/logout",       HTTP_POST, h_logout);
  http.on("/whoami",       HTTP_GET,  h_whoami);
  http.on("/status",       HTTP_GET,  h_status);
  http.on("/images",       HTTP_GET,  h_images);
  http.on("/photos",       HTTP_GET,  h_photos);
  http.on("/videos",       HTTP_GET,  h_videos);
  http.on("/stream",       HTTP_GET,  h_stream);
  http.on("/photo",        HTTP_POST, h_take_photo);
  http.on("/video/start",  HTTP_POST, h_video_start);
  http.on("/video/stop",   HTTP_POST, h_video_stop);
  http.on("/bg",           HTTP_GET,  h_bg_get);
  http.on("/delete-bg",    HTTP_POST, h_bg_delete);
  http.on("/deleteall",    HTTP_POST, h_deleteall_gb);
  http.on("/setres",       HTTP_GET,  h_setres);
  http.on("/setframe",     HTTP_GET,  h_setframe);
  http.on("/setpalette",   HTTP_GET,  h_setpalette);
  http.on("/reboot",       HTTP_POST, h_reboot);
  http.on("/shutdown",     HTTP_POST, h_shutdown);
  http.on("/setwifi",      HTTP_POST, h_setwifi);
  http.on("/diag",         HTTP_GET,  h_diag);
  http.on("/edits",        HTTP_GET,  h_edits);
  http.on("/copy",         HTTP_POST, h_copy_post);
  http.on("/router",       HTTP_GET,  h_router_get);
  http.on("/router",       HTTP_POST, h_router_post);
  http.on("/sdinfo",       HTTP_GET,  h_sdinfo);
  http.on("/music",        HTTP_GET,  h_music_get);
  http.on("/musiclist",    HTTP_GET,  h_music_list);
  http.on("/music/delete", HTTP_POST, h_music_delete);
  http.on("/music/upload", HTTP_POST, h_music_upload, h_music_upload_handler);
  http.on("/pub",          HTTP_GET,  h_pub_get);
  http.on("/pub",          HTTP_POST, h_pub_post);
  http.on("/userdata",     HTTP_GET,  h_userdata_get);
  http.on("/userdata",     HTTP_POST, h_userdata_post);
  http.on("/save",         HTTP_POST, h_save_image);
  http.on("/upload-bg",    HTTP_POST,
    [](){if(!auth_can_access_settings(current_role())){send_403();return;}http.send(200,"text/plain","OK");},
    h_bg_upload_handler);
  http.on("/upload-www",   HTTP_POST,
    [](){if(!auth_can_access_settings(current_role())){send_403();return;}},
    h_www_upload);
  http.onNotFound([](){
    // Phone connectivity checks and unknown host names -> send to the real page
    String ip = WiFi.softAPIP().toString();
    if (dns_on && !host_is_local(http.hostHeader(), ip)) {
      http.sendHeader("Location", "http://" + ip + "/", true);
      http.send(302, "text/plain", "");
      return;
    }
    String u=http.uri();
    if      (u.startsWith("/thumb/photo/")) serve_cam_photo(true);
    else if (u.startsWith("/photo/"))       serve_cam_photo(false);
    else if (u.startsWith("/video/") && http.method()==HTTP_GET) serve_video();
    else if (u.startsWith("/thumb/"))       serve_gb_image(true);
    else if (u.startsWith("/img/"))         serve_gb_image(false);
    else if (u.startsWith("/edit/") && http.method()==HTTP_GET)        serve_edit();
    else if (u.startsWith("/delete/edit/")&&http.method()==HTTP_POST)  h_delete_edit();
    else if (u.startsWith("/delete/photo/")&&http.method()==HTTP_POST) h_delete_photo();
    else if (u.startsWith("/delete/video/")&&http.method()==HTTP_POST) h_delete_video();
    else if (u.startsWith("/delete/")&&http.method()==HTTP_POST)       h_delete_gb();
    else http.send(404,"text/plain","404");
  });
  http.begin();
  ws.begin(); ws.onEvent(ws_event);
  srv_active = true;
  Serial.printf("[Web] http://%s/\n", webserver_ip().c_str());
#if CB_CAPTIVE_DNS
  // Every name resolves to this device, so phones open the CloudBoy page by themselves
  // and typing http://cloudboy/ works. Started last, after the hotspot and page are up.
  Serial.println("[Web] Starting captive portal DNS...");
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns_on = dns.start(53, "*", WiFi.softAPIP());
  Serial.println(dns_on ? "[Web] DNS ready" : "[Web] DNS failed (page still works at the IP address)");
#endif
#if CB_MDNS
  Serial.println("[Web] Starting mDNS...");
  if (MDNS.begin("cloudboy")) { MDNS.addService("http", "tcp", WEB_SERVER_PORT); Serial.println("[Web] mDNS ready: cloudboy.local"); }
  else Serial.println("[Web] mDNS failed");
#endif
}

inline void webserver_update() {
  if (!srv_active) return;
  http.handleClient(); ws.loop();
  if (dns_on) dns.processNextRequest();
  router_poll();
  if (millis() - diag_ms > 60000) {      // one health line a minute, to catch slow memory leaks
    diag_ms = millis();
    Serial.printf("[Health] heap=%u (min %u, block %u)  psram=%u (min %u)  wifi=%d  gb_bad=%lu  gb_lost=%lu\n",
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
      (unsigned)ESP.getFreePsram(), (unsigned)ESP.getMinFreePsram(), (int)WiFi.softAPgetStationNum(),
      (unsigned long)printer_checksum_errors(), (unsigned long)printer_buffer_overflows());
  }
}

inline bool   webserver_active() { return srv_active; }
inline String webserver_ip() {
  return (WIFI_AP_MODE||WiFi.status()!=WL_CONNECTED)
    ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
}

inline void webserver_notify_print_start() { rb_n = 0; rb_first = -1; ws_bcast("{\"type\":\"print_start\"}"); }
inline void webserver_notify_print_row(uint16_t r, const uint8_t* p) { rb_add(r, p); }
inline void webserver_notify_print_done(uint16_t n)  { rb_flush(); ws_bcast("{\"type\":\"print_done\",\"num\":"+String(n)+"}"); }
inline void webserver_notify_photo_saved(uint16_t n, uint32_t sz) { ws_bcast("{\"type\":\"photo_saved\",\"num\":"+String(n)+",\"size\":"+String(sz)+"}"); }
inline void webserver_notify_video_saved(uint16_t n, uint32_t f, uint32_t sz) { ws_bcast("{\"type\":\"video_saved\",\"num\":"+String(n)+",\"frames\":"+String(f)+",\"size\":"+String(sz)+"}"); }
inline void webserver_notify_recording_tick(uint32_t ms, uint32_t f) { ws_bcast("{\"type\":\"rec_tick\",\"elapsed\":"+String(ms)+",\"frames\":"+String(f)+"}"); }
inline void webserver_notify_camera_event(const char* ev) { ws_bcast(String("{\"type\":\"camera_event\",\"event\":\"")+ev+"\"}"); }
inline void webserver_notify_camera_error(const char* msg) { ws_bcast(String("{\"type\":\"camera_error\",\"msg\":\"")+msg+"\"}"); }
inline void webserver_set_export_res(uint8_t i) { export_res=i; }
inline void webserver_set_frame(bool v) { frame_on=v; }
inline void webserver_shutdown() { h_shutdown(); }

