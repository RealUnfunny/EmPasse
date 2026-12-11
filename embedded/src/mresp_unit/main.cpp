/*
 * ============================================================================
 * Project: THE GREEN CORRIDOR — "Mister ESP" Dedicated Host & Relay (ESP32 #3)
 * Hardware: Standalone ESP32 DevKit (No external wiring required)
 * Features:
 *   - Reliable Simultaneous Wi-Fi AP + STA Mode (WIFI_AP_STA):
 *       * Scans for upstream network ("Prasanth's Pixel") to lock onto its
 * exact 2.4 GHz RF channel so SoftAP & STA never fight over radio channels
 *       * Hosts dedicated hotspot SSID: ".xlsx" | Password: "welcomee"
 *       * Fixed Gateway IP: http://192.168.4.1/ (and http://mister-esp.local)
 *       * Connects as STA client to upstream Wi-Fi ("Prasanth's Pixel" /
 * "PasSWorD") with non-starving reconnect logic so ".xlsx" stays 100% visible
 *   - Unified Central Broker & Relay between OBU (ESP32 #1) and Signal RSU
 * (ESP32 #2):
 *       * POST /api/rsu/sync  -> Receives live RSU telemetry & returns commands
 *       * GET  /api/stuck     -> Receives OBU Stuck / route updates & relays to
 * RSU
 *       * POST /api/telemetry -> Receives full OBU JSON telemetry
 *       * GET  /api/state     -> Unified JSON state for Frontend / Phones /
 * Consoles
 *       * GET  /api/cmd       -> CLI bridge (force green, phase auto, wifi
 * connect, scan)
 *       * GET/POST /api/relay -> HTTP bus bridge to upstream network web
 * servers
 *   - Hosts Dark Liquid Glass Phone/Laptop TMC Dashboard at http://192.168.4.1/
 * ============================================================================
 */

#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>

#define STATUS_LED_PIN 2

Preferences prefs;
WebServer server(80);

// Dedicated Hotspot Credentials (Matches OBU & RSU firmwares)
const char *MISTER_AP_SSID = ".xlsx";
const char *MISTER_AP_PASS = "welcomee";
uint8_t activeApChannel = 1;

// Default Upstream Wi-Fi Network
const char *DEFAULT_STA_SSID = "Prasanth's Pixel";
const char *DEFAULT_STA_PASS = "PasSWorD";

struct MisterConfig {
  String staSsid;
  String staPass;
  String rsuKnownIp;
  String obuKnownIp;
} cfg;

// Unified Live Fleet & Signal State
String ambId = "KA-01-ALS-01";
String ambLocation = "HAL Old Airport Rd, Marathahalli";
String ambDestination = "Manipal Hospital, Old Airport Road";
String ambOriginCoords = "12.9562, 77.7011";
String ambDestCoords = "12.9582, 77.6485";
uint8_t ambSeverity = 4;
String ambSos = "STANDBY";
bool isStuckActive = false;

String rsuId = "RSU-HAL-01";
String rsuPhase = "NORMAL_RED";
bool rsuInsidePerim = false;
bool rsuRpdHigh = false;
uint32_t rsuNonce = 0;
uint32_t rsuSeq = 0;
unsigned long lastRsuSeenMs = 0;
unsigned long lastObuSeenMs = 0;

// Command flags returned to Signal RSU on its next /api/rsu/sync poll
bool pendingForceGreen = false;
bool pendingRestoreAuto = false;
bool stuckEnteredPerim = false;

unsigned long lastStaCheckMs = 0;
unsigned long lastStaReconnectMs = 0;
bool prevStaConnected = false;
String serialRxBuf = "";

void loadConfig() {
  prefs.begin("gcor_mr", false);
  cfg.staSsid = prefs.isKey("ssid") ? prefs.getString("ssid", DEFAULT_STA_SSID)
                                    : String(DEFAULT_STA_SSID);
  cfg.staPass = prefs.isKey("pass") ? prefs.getString("pass", DEFAULT_STA_PASS)
                                    : String(DEFAULT_STA_PASS);
  if (cfg.staSsid.length() == 0) {
    cfg.staSsid = DEFAULT_STA_SSID;
    cfg.staPass = DEFAULT_STA_PASS;
  }
  cfg.rsuKnownIp = prefs.isKey("rsuip") ? prefs.getString("rsuip", "") : "";
  cfg.obuKnownIp = prefs.isKey("obuip") ? prefs.getString("obuip", "") : "";
  prefs.end();
}

void saveConfig() {
  prefs.begin("gcor_mr", false);
  prefs.putString("ssid", cfg.staSsid);
  prefs.putString("pass", cfg.staPass);
  prefs.putString("rsuip", cfg.rsuKnownIp);
  prefs.putString("obuip", cfg.obuKnownIp);
  prefs.end();
}

String sanitizeJson(String s) {
  s.replace("\"", "'");
  s.replace("\n", " ");
  s.replace("\r", " ");
  return s;
}

String extractJsonStr(const String &json, const String &key) {
  String k = "\"" + key + "\":\"";
  int s = json.indexOf(k);
  if (s == -1)
    return "";
  s += k.length();
  int e = json.indexOf("\"", s);
  return (e == -1) ? "" : json.substring(s, e);
}

int extractJsonInt(const String &json, const String &key, int fallbackVal) {
  String k = "\"" + key + "\":";
  int s = json.indexOf(k);
  if (s == -1)
    return fallbackVal;
  s += k.length();
  while (s < (int)json.length() && json.charAt(s) == ' ')
    s++;
  if (s >= (int)json.length() || !isdigit(json.charAt(s)))
    return fallbackVal;
  return json.substring(s).toInt();
}

String buildUnifiedStateJson() {
  String staIp =
      (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0";
  bool rsuOnline = (lastRsuSeenMs > 0 && (millis() - lastRsuSeenMs < 5000));
  bool obuOnline = (lastObuSeenMs > 0 && (millis() - lastObuSeenMs < 6000));

  char buf[920];
  snprintf(
      buf, sizeof(buf),
      "{\"type\":\"MISTER_ESP_STATE\",\"ap_ssid\":\"%s\",\"ap_ip\":\"192.168.4."
      "1\",\"ap_ch\":%u,"
      "\"sta_ssid\":\"%s\",\"sta_connected\":%s,\"sta_ip\":\"%s\",\"clients\":%"
      "u,"
      "\"rsu_online\":%s,\"rsu_id\":\"%s\",\"rsu_ip\":\"%s\",\"phase\":\"%s\","
      "\"rpd_high\":%s,\"inside_perimeter\":%s,\"nonce\":%lu,\"seq\":%lu,"
      "\"obu_online\":%s,\"ambulance_id\":\"%s\",\"obu_ip\":\"%s\","
      "\"location\":\"%s\",\"destination\":\"%s\",\"origin_coords\":\"%s\","
      "\"dest_coords\":\"%s\","
      "\"severity\":%u,\"sos\":\"%s\",\"is_stuck\":%s,"
      "\"force_green\":%s,\"restore_auto\":%s}",
      MISTER_AP_SSID, (unsigned int)activeApChannel,
      sanitizeJson(cfg.staSsid).c_str(),
      (WiFi.status() == WL_CONNECTED) ? "true" : "false", staIp.c_str(),
      (unsigned int)WiFi.softAPgetStationNum(), rsuOnline ? "true" : "false",
      sanitizeJson(rsuId).c_str(), sanitizeJson(cfg.rsuKnownIp).c_str(),
      sanitizeJson(rsuPhase).c_str(), rsuRpdHigh ? "true" : "false",
      rsuInsidePerim ? "true" : "false", (unsigned long)rsuNonce,
      (unsigned long)rsuSeq, obuOnline ? "true" : "false",
      sanitizeJson(ambId).c_str(), sanitizeJson(cfg.obuKnownIp).c_str(),
      sanitizeJson(ambLocation).c_str(), sanitizeJson(ambDestination).c_str(),
      sanitizeJson(ambOriginCoords).c_str(),
      sanitizeJson(ambDestCoords).c_str(), ambSeverity,
      sanitizeJson(ambSos).c_str(), isStuckActive ? "true" : "false",
      pendingForceGreen ? "true" : "false",
      pendingRestoreAuto ? "true" : "false");
  return String(buf);
}

void sendCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

// ============================================================================
// RELIABLE DUAL-MODE WIFI (AP + STA) INITIALIZER
// ============================================================================
void startMisterWifiDualMode() {
  Serial.println(F("\n[WIFI-INIT] Resetting Wi-Fi subsystem..."));
  WiFi.persistent(false);
  WiFi.disconnect(false, true);
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  delay(200);

  // Enable simultaneous AP + STA mode
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  // Disable aggressive auto-reconnect so failed STA scans never starve SoftAP
  // beacons
  WiFi.setAutoReconnect(false);
  delay(150);

  // Step 1: Scan 2.4 GHz networks to find upstream hotspot's exact RF channel
  uint8_t targetChannel = 1;
  bool foundUpstream = false;
  Serial.printf("[WIFI-SCAN] Scanning 2.4 GHz band for '%s'...\n",
                cfg.staSsid.c_str());
  int n = WiFi.scanNetworks(false, false);
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      String foundSsid = WiFi.SSID(i);
      int32_t ch = WiFi.channel(i);
      int32_t rssi = WiFi.RSSI(i);
      Serial.printf("  [%d] '%s' (CH %d, %d dBm)\n", i + 1, foundSsid.c_str(),
                    ch, rssi);
      if (foundSsid == cfg.staSsid && ch >= 1 && ch <= 13) {
        targetChannel = (uint8_t)ch;
        foundUpstream = true;
      }
    }
  } else {
    Serial.println(F("  (No 2.4 GHz networks found in initial scan)"));
  }
  WiFi.scanDelete();

  activeApChannel = targetChannel;

  // Step 2: Start SoftAP FIRST, then apply softAPConfig (critical on ESP32
  // Arduino Core)
  bool apOk =
      WiFi.softAP(MISTER_AP_SSID, MISTER_AP_PASS, activeApChannel, 0, 8);
  delay(150);

  IPAddress apIp(192, 168, 4, 1);
  IPAddress apGw(192, 168, 4, 1);
  IPAddress apMask(255, 255, 255, 0);
  bool cfgOk = WiFi.softAPConfig(apIp, apGw, apMask);
  delay(100);

  Serial.printf("[MISTER-AP] Start:%s | IP-Cfg:%s | SSID:'%s' | Pass:'%s' | "
                "IP:%s | CH:%u\n",
                apOk ? "OK" : "FAIL", cfgOk ? "OK" : "FAIL",
                WiFi.softAPSSID().c_str(), MISTER_AP_PASS,
                WiFi.softAPIP().toString().c_str(), activeApChannel);

  // Step 3: Connect STA to upstream Wi-Fi on the matched channel
  if (cfg.staSsid.length() > 0) {
    if (foundUpstream) {
      Serial.printf("[MISTER-STA] Found '%s' on CH %u -> Connecting...\n",
                    cfg.staSsid.c_str(), activeApChannel);
    } else {
      Serial.printf("[MISTER-STA] '%s' not seen in scan (ensure 2.4GHz hotspot "
                    "is ON) -> Attempting connect...\n",
                    cfg.staSsid.c_str());
    }
    WiFi.begin(cfg.staSsid.c_str(), cfg.staPass.c_str());

    // Wait up to 6 seconds on boot so STA locks in cleanly before loop starts
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0 < 6000)) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      prevStaConnected = true;
      Serial.printf("[MISTER-STA] CONNECTED to '%s' | STA IP: %s | Gateway: %s "
                    "| CH: %d\n",
                    cfg.staSsid.c_str(), WiFi.localIP().toString().c_str(),
                    WiFi.gatewayIP().toString().c_str(), WiFi.channel());
    } else {
      // Stop runaway STA scan so SoftAP ".xlsx" stays rock-solid; loop() will
      // retry every 20s
      WiFi.disconnect(false, false);
      lastStaReconnectMs = millis();
      Serial.printf("[MISTER-STA] Pending ('%s' unreachable right now, "
                    "status=%d). SoftAP '%s' active; will retry in 20s.\n",
                    cfg.staSsid.c_str(), WiFi.status(), MISTER_AP_SSID);
    }
  }
}

// Forward stuck/override immediately to RSU IP if known (in addition to sync
// poll)
void pushDirectToRsu(bool activeFlag) {
  if (cfg.rsuKnownIp.length() == 0 || cfg.rsuKnownIp == "0.0.0.0")
    return;
  HTTPClient http;
  http.setTimeout(450);
  String url = "http://" + cfg.rsuKnownIp + "/api/cmd?c=" +
               String(activeFlag ? "phase%20green" : "phase%20auto");
  if (http.begin(url)) {
    http.GET();
    http.end();
  }
}

void handleRootDashboard() {
  String html = F(
      "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>Mister ESP — Green Corridor Host</title><style>"
      "*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,'"
      "Segoe UI',sans-serif}"
      "body{margin:0;padding:16px;min-height:100vh;background:radial-gradient("
      "circle at 15% 20%,#141417 0%,#0b0b0e 50%,#050507 100%);color:#f4f4f5}"
      ".wrap{max-width:500px;margin:auto;display:flex;flex-direction:column;"
      "gap:12px}"
      ".glass{background:linear-gradient(145deg,rgba(24,24,29,0.74),rgba(10,10,"
      "14,0.86));backdrop-filter:blur(24px);"
      "border:1px solid "
      "rgba(255,255,255,0.16);border-radius:18px;padding:15px;box-shadow:0 "
      "20px 44px rgba(0,0,0,0.75)}"
      ".hdr{display:flex;justify-content:space-between;align-items:center}"
      ".pill{font-size:10px;font-family:monospace;padding:4px "
      "9px;border-radius:999px;background:rgba(255,255,255,0.08);border:1px "
      "solid rgba(255,255,255,0.16);color:#38bdf8}"
      ".grid{display:grid;grid-template-columns:1fr "
      "1fr;gap:8px;margin-top:10px}"
      ".tile{background:rgba(255,255,255,0.04);border:1px solid "
      "rgba(255,255,255,0.1);border-radius:12px;padding:9px}"
      ".lbl{font-size:10px;color:#a1a1aa;text-transform:uppercase;font-family:"
      "monospace}"
      ".val{font-size:13px;font-weight:700;margin-top:3px;color:#fff;word-"
      "break:break-word}"
      "button{width:100%;padding:12px;border:none;border-radius:12px;font-"
      "weight:700;font-size:13px;cursor:pointer;margin-top:8px}"
      ".btn-grn{background:linear-gradient(135deg,#059669,#10b981);color:#fff}"
      ".btn-red{background:linear-gradient(135deg,#dc2626,#b91c1c);color:#fff}"
      "</style></head><body><div class='wrap'>"
      "<div class='glass'><div class='hdr'><div><div "
      "style='font-weight:800;font-size:16px'>MISTER ESP — V2X HOST</div>"
      "<div style='font-size:11px;color:#a1a1aa'>Hotspot: <b>.xlsx</b> • "
      "Gateway: <b>192.168.4.1</b></div>"
      "<div style='font-size:11px;color:#38bdf8;margin-top:2px' "
      "id='uplinkTxt'>Upstream: Connecting...</div></div>"
      "<span class='pill' id='cliBadge'>0 CLIENTS</span></div></div>"
      "<div class='glass'><div class='lbl'>Live Node Mesh Status</div>"
      "<div class='grid'>"
      "<div class='tile'><div class='lbl'>Signal RSU</div><div class='val' "
      "id='rsuSt'>WAITING...</div></div>"
      "<div class='tile'><div class='lbl'>Signal Phase</div><div class='val' "
      "id='sigPh'>--</div></div>"
      "<div class='tile'><div class='lbl'>Ambulance OBU</div><div class='val' "
      "id='obuSt'>WAITING...</div></div>"
      "<div class='tile'><div class='lbl'>Stuck Alert</div><div class='val' "
      "id='stkSt'>NORMAL</div></div>"
      "<div class='tile'><div class='lbl'>Source Location</div><div "
      "class='val' id='locVal'>--</div></div>"
      "<div class='tile'><div class='lbl'>Destination</div><div class='val' "
      "id='dstVal'>--</div></div>"
      "</div></div>"
      "<div class='glass'><div class='lbl'>Intersection Preemption "
      "Controls</div>"
      "<button class='btn-grn' onclick=\"cmd('force green')\">Approve Stuck "
      "&amp; Force Signal GREEN</button>"
      "<button class='btn-red' onclick=\"cmd('phase auto')\">Clear Stuck &amp; "
      "Restore Auto Cycle</button>"
      "</div></div>"
      "<script>"
      "async function refresh(){"
      "try{const r=await fetch('/api/state');const d=await r.json();"
      "document.getElementById('cliBadge').textContent=d.clients+' CLIENTS';"
      "document.getElementById('uplinkTxt').textContent='Upstream "
      "('+d.sta_ssid+'): '+(d.sta_connected?d.sta_ip:'WAITING FOR HOTSPOT...');"
      "document.getElementById('rsuSt').textContent=d.rsu_online?('ONLINE "
      "('+d.rsu_ip+')'):'OFFLINE';"
      "document.getElementById('sigPh').textContent=d.phase;"
      "document.getElementById('obuSt').textContent=d.obu_online?d.ambulance_"
      "id:'STANDBY';"
      "document.getElementById('stkSt').textContent=d.is_stuck?'STUCK "
      "ACTIVE':'NORMAL';"
      "document.getElementById('locVal').textContent=d.location;"
      "document.getElementById('dstVal').textContent=d.destination;"
      "}catch(e){}}"
      "async function cmd(c){await "
      "fetch('/api/cmd?c='+encodeURIComponent(c));refresh();}"
      "setInterval(refresh,1000);refresh();"
      "</script></body></html>");
  server.send(200, "text/html", html);
}

void handleApiState() {
  sendCors();
  server.send(200, "application/json", buildUnifiedStateJson());
}

// Called by Signal RSU every ~1.5s to push telemetry & fetch pending overrides
void handleApiRsuSync() {
  sendCors();
  lastRsuSeenMs = millis();
  digitalWrite(STATUS_LED_PIN, HIGH);

  if (server.hasArg("plain")) {
    String j = server.arg("plain");
    String id = extractJsonStr(j, "rsu_id");
    String ph = extractJsonStr(j, "phase");
    String ip = extractJsonStr(j, "rsu_ip");
    String loc = extractJsonStr(j, "location");
    String dst = extractJsonStr(j, "destination");
    int n = extractJsonInt(j, "nonce", -1);
    int s = extractJsonInt(j, "seq", -1);

    if (id.length())
      rsuId = id;
    if (ph.length())
      rsuPhase = ph;
    if (ip.length() && ip != "0.0.0.0") {
      cfg.rsuKnownIp = ip;
    }
    if (loc.length() && (millis() - lastObuSeenMs > 4000))
      ambLocation = loc;
    if (dst.length() && (millis() - lastObuSeenMs > 4000))
      ambDestination = dst;
    if (n >= 0)
      rsuNonce = (uint32_t)n;
    if (s >= 0)
      rsuSeq = (uint32_t)s;

    bool inPerim = (j.indexOf("\"inside_perimeter\":true") >= 0);
    bool stuckEntered = (j.indexOf("\"stuck_entered\":true") >= 0);
    rsuRpdHigh = (j.indexOf("\"rpd_high\":true") >= 0);

    // RSU is the sole authority on perimeter entry & exit; Mister ESP only mirrors completion
    if (isStuckActive) {
      if (stuckEntered || inPerim) {
        stuckEnteredPerim = true;
      } else if (stuckEnteredPerim && rsuPhase != "BACKEND_GREEN") {
        isStuckActive = false;
        stuckEnteredPerim = false;
        pendingForceGreen = false;
        pendingRestoreAuto = false;
        Serial.println(F("[MISTER-ESP] RSU confirmed stuck ambulance passed & "
                         "exited -> Synced NORMAL!"));
      }
    }
    rsuInsidePerim = inPerim;
  }

  String resp = buildUnifiedStateJson();
  if (rsuPhase == "BACKEND_GREEN")
    pendingForceGreen = false;
  if (rsuPhase != "BACKEND_GREEN" && !isStuckActive)
    pendingRestoreAuto = false;

  digitalWrite(STATUS_LED_PIN, LOW);
  server.send(200, "application/json", resp);
}

// Called by Ambulance OBU (ESP32 or Web UI) on Stuck toggle & telemetry sync
void handleApiStuck() {
  sendCors();
  lastObuSeenMs = millis();

  if (server.hasArg("amb_id"))
    ambId = server.arg("amb_id");
  if (server.hasArg("loc"))
    ambLocation = server.arg("loc");
  if (server.hasArg("dest"))
    ambDestination = server.arg("dest");
  if (server.hasArg("orig"))
    ambOriginCoords = server.arg("orig");
  if (server.hasArg("dst"))
    ambDestCoords = server.arg("dst");
  if (server.hasArg("sev"))
    ambSeverity = (uint8_t)constrain(server.arg("sev").toInt(), 1, 5);
  if (server.hasArg("sos"))
    ambSos = server.arg("sos");

  String clientIp = server.client().remoteIP().toString();
  if (clientIp.startsWith("192.168.4.") && clientIp != cfg.rsuKnownIp) {
    cfg.obuKnownIp = clientIp;
  }

  bool syncOnly = server.hasArg("sync_only") && server.arg("sync_only") == "1";
  if (!syncOnly) {
    String act = server.hasArg("active") ? server.arg("active") : "1";
    if (act == "1" || act == "true") {
      isStuckActive = true;
      stuckEnteredPerim = false;
      pendingForceGreen = true;
      pendingRestoreAuto = false;
      Serial.println("[MISTER-ESP] STUCK alert received from " + ambId +
                     " -> Preempting RSU GREEN!");
      pushDirectToRsu(true);
    } else {
      isStuckActive = false;
      stuckEnteredPerim = false;
      pendingForceGreen = false;
      pendingRestoreAuto = true;
      Serial.println(
          F("[MISTER-ESP] STUCK cleared -> Restoring RSU auto cycle."));
      pushDirectToRsu(false);
    }
  }

  server.send(200, "application/json", buildUnifiedStateJson());
}

void handleApiTelemetry() {
  sendCors();
  lastObuSeenMs = millis();
  if (server.hasArg("plain")) {
    String j = server.arg("plain");
    String id = extractJsonStr(j, "ambulance_id");
    String loc = extractJsonStr(j, "location");
    String dst = extractJsonStr(j, "destination");
    String oc = extractJsonStr(j, "origin_coords");
    String dc = extractJsonStr(j, "dest_coords");
    int sev = extractJsonInt(j, "severity", -1);
    if (id.length())
      ambId = id;
    if (loc.length())
      ambLocation = loc;
    if (dst.length())
      ambDestination = dst;
    if (oc.length())
      ambOriginCoords = oc;
    if (dc.length())
      ambDestCoords = dc;
    if (sev >= 1 && sev <= 5)
      ambSeverity = (uint8_t)sev;
  }
  server.send(200, "application/json", buildUnifiedStateJson());
}

// HTTP Bus Relay: Allows ESPs/clients on ".xlsx" to forward GET/POST to web
// servers on "Prasanth's Pixel"
void handleApiRelay() {
  sendCors();
  if (WiFi.status() != WL_CONNECTED) {
    server.send(503, "application/json",
                "{\"error\":\"Upstream Wi-Fi not connected\",\"sta_ssid\":\"" +
                    sanitizeJson(cfg.staSsid) + "\"}");
    return;
  }
  String targetUrl = server.hasArg("url") ? server.arg("url") : "";
  if (!targetUrl.startsWith("http://") && !targetUrl.startsWith("https://")) {
    server.send(400, "application/json",
                "{\"error\":\"Missing valid url parameter\"}");
    return;
  }

  HTTPClient http;
  http.setTimeout(2500);
  if (http.begin(targetUrl)) {
    int code = 0;
    if (server.method() == HTTP_POST && server.hasArg("plain")) {
      http.addHeader("Content-Type", "application/json");
      code = http.POST(server.arg("plain"));
    } else {
      code = http.GET();
    }
    if (code > 0) {
      String payload = http.getString();
      http.end();
      server.send(code, "application/json", payload);
      return;
    }
    String err = http.errorToString(code);
    http.end();
    server.send(502, "application/json",
                "{\"error\":\"" + sanitizeJson(err) + "\"}");
    return;
  }
  server.send(500, "application/json", "{\"error\":\"HTTP begin failed\"}");
}

String executeMisterCli(String raw) {
  raw.trim();
  if (!raw.length())
    return "";
  String lower = raw;
  lower.toLowerCase();

  if (lower == "help") {
    return "Mister ESP CLI Commands:\n"
           "  status       - Show AP (.xlsx @ 192.168.4.1), STA IP (Prasanth's "
           "Pixel), OBU & RSU links\n"
           "  scan         - Scan nearby 2.4GHz Wi-Fi networks & channels\n"
           "  force green  - Force Signal RSU GREEN immediately\n"
           "  phase auto   - Clear Stuck & restore RSU normal signal cycle\n"
           "  wifi default - Reset upstream Wi-Fi to Prasanth's Pixel / "
           "PasSWorD\n"
           "  set ssid <WIFI> | set pass <PASS> | save | wifi connect";
  }
  if (lower == "scan") {
    int n = WiFi.scanNetworks(false, false);
    String out = "Found " + String(n) + " 2.4GHz networks:\n";
    for (int i = 0; i < n; i++) {
      out += "  " + WiFi.SSID(i) + " (CH " + String(WiFi.channel(i)) + ", " +
             String(WiFi.RSSI(i)) + " dBm)\n";
    }
    WiFi.scanDelete();
    return out;
  }
  if (lower == "force green" || lower == "phase green") {
    isStuckActive = true;
    stuckEnteredPerim = false;
    pendingForceGreen = true;
    pendingRestoreAuto = false;
    pushDirectToRsu(true);
    return "OK: Mister ESP forcing RSU GREEN";
  }
  if (lower == "phase auto" || lower == "reset") {
    isStuckActive = false;
    stuckEnteredPerim = false;
    pendingForceGreen = false;
    pendingRestoreAuto = true;
    pushDirectToRsu(false);
    return "OK: Mister ESP restoring RSU auto cycle";
  }
  if (lower == "wifi default") {
    cfg.staSsid = DEFAULT_STA_SSID;
    cfg.staPass = DEFAULT_STA_PASS;
    saveConfig();
    startMisterWifiDualMode();
    return "OK: Upstream Wi-Fi reset to '" + cfg.staSsid + "'";
  }
  if (lower.startsWith("set ")) {
    String rest = raw.substring(4);
    rest.trim();
    int sp = rest.indexOf(' ');
    if (sp > 0) {
      String k = rest.substring(0, sp);
      k.toLowerCase();
      String v = rest.substring(sp + 1);
      v.trim();
      if (k == "ssid") {
        cfg.staSsid = v;
        return "OK: upstream ssid=" + cfg.staSsid;
      }
      if (k == "pass") {
        cfg.staPass = v;
        return "OK: upstream pass updated";
      }
    }
    return "Usage: set <ssid|pass> <value>";
  }
  if (lower == "save") {
    saveConfig();
    return "OK: Saved to Mister ESP NVS";
  }
  if (lower == "wifi connect") {
    startMisterWifiDualMode();
    return "OK: Re-initialized Dual AP+STA for '" + cfg.staSsid + "'";
  }
  if (lower == "status") {
    String staStr = (WiFi.status() == WL_CONNECTED)
                        ? (cfg.staSsid + " @ " + WiFi.localIP().toString() +
                           " (CH " + String(WiFi.channel()) + ")")
                        : ("WAITING (" + cfg.staSsid +
                           ", status=" + String(WiFi.status()) + ")");
    return "AP='" + WiFi.softAPSSID() + "' @ " + WiFi.softAPIP().toString() +
           " [CH " + String(activeApChannel) +
           ", Clients:" + String(WiFi.softAPgetStationNum()) +
           "] | STA=" + staStr + " | RSU=" + rsuPhase + " (" + cfg.rsuKnownIp +
           ") | Stuck=" + String(isStuckActive ? "YES" : "NO");
  }
  return "Unknown command: " + raw;
}

void handleApiCmd() {
  sendCors();
  String c = server.hasArg("c") ? server.arg("c") : "";
  server.send(200, "text/plain", executeMisterCli(c));
}

void setup() {
  pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(STATUS_LED_PIN, LOW);

  Serial.begin(115200);
  delay(250);
  loadConfig();

  startMisterWifiDualMode();

  MDNS.begin("mister-esp");
  MDNS.addService("http", "tcp", 80);

  server.on("/", HTTP_GET, handleRootDashboard);
  server.on("/api/state", HTTP_GET, handleApiState);
  server.on("/api/state", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.on("/api/rsu/sync", HTTP_POST, handleApiRsuSync);
  server.on("/api/rsu/sync", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.on("/api/stuck", HTTP_GET, handleApiStuck);
  server.on("/api/stuck", HTTP_POST, handleApiStuck);
  server.on("/api/stuck", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.on("/api/telemetry", HTTP_POST, handleApiTelemetry);
  server.on("/api/telemetry", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.on("/api/relay", HTTP_GET, handleApiRelay);
  server.on("/api/relay", HTTP_POST, handleApiRelay);
  server.on("/api/relay", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.on("/api/cmd", HTTP_GET, handleApiCmd);
  server.on("/api/cmd", HTTP_OPTIONS, []() {
    sendCors();
    server.send(204);
  });
  server.begin();

  Serial.println(
      F("[MISTER-ESP] HTTP Server listening on port 80 (http://192.168.4.1/)"));
}

void loop() {
  server.handleClient();

  unsigned long now = millis();
  if (now - lastStaCheckMs >= 3000) {
    lastStaCheckMs = now;
    bool connectedNow = (WiFi.status() == WL_CONNECTED);
    if (connectedNow && !prevStaConnected) {
      Serial.printf(
          "[MISTER-STA] Uplink restored to '%s' | STA IP: %s | CH: %d\n",
          cfg.staSsid.c_str(), WiFi.localIP().toString().c_str(),
          WiFi.channel());
      // Re-sync SoftAP channel if upstream router hopped channels
      uint8_t newCh = (uint8_t)WiFi.channel();
      if (newCh >= 1 && newCh <= 13 && newCh != activeApChannel) {
        activeApChannel = newCh;
        WiFi.softAP(MISTER_AP_SSID, MISTER_AP_PASS, activeApChannel, 0, 8);
      }
    } else if (!connectedNow && prevStaConnected) {
      Serial.println(F("[MISTER-STA] Upstream disconnected; pausing STA scan "
                       "to protect SoftAP '.xlsx'"));
      WiFi.disconnect(false, false);
      lastStaReconnectMs = now;
    }
    prevStaConnected = connectedNow;

    // Gentle 20-second retry when disconnected (only when no AP clients are
    // mid-handshake)
    if (!connectedNow && cfg.staSsid.length() > 0 &&
        (now - lastStaReconnectMs >= 20000)) {
      lastStaReconnectMs = now;
      Serial.printf("[MISTER-STA] Retrying uplink to '%s'...\n",
                    cfg.staSsid.c_str());
      WiFi.begin(cfg.staSsid.c_str(), cfg.staPass.c_str());
    }
  }

  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (serialRxBuf.length() > 0) {
        Serial.println(executeMisterCli(serialRxBuf));
        serialRxBuf = "";
      }
    } else if (serialRxBuf.length() < 256) {
      serialRxBuf += c;
    }
  }
}
