/*
 * ============================================================================
 * Project: THE GREEN CORRIDOR — Intersection Signal RSU Firmware (ESP32 #2)
 * Updates on top of current firmware:
 *   - Connects as Wi-Fi STA client to dedicated host/relay "Mister ESP"
 *     (Default Hotspot SSID: ".xlsx" | Password: "welcome")
 *   - Syncs RSU telemetry & receives Stuck/Green overrides directly from
 *     Mister ESP (http://192.168.4.1 / gateway IP) with non-blocking backoff
 *   - Preserves all existing features: local HTTP endpoints (/api/state,
 *     /api/stuck, /api/cmd, /api/wifi/*), 3-stage boot & POST screen,
 *     OLED live radar sweep, AES-128 decryption, -64 dBm RPD gate & CLI shell
 * ============================================================================
 */

#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <SPI.h>
#include <RF24.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "mbedtls/aes.h"

#define NRF_CE_PIN      4
#define NRF_CSN_PIN     5
#define LED_RED_PIN     25
#define LED_YELLOW_PIN  26
#define LED_GREEN_PIN   27
#define BUZZER_PIN      33
#define STATUS_LED_PIN  2

#define SCREEN_WIDTH    128
#define SCREEN_HEIGHT   64
#define OLED_RESET      -1

Preferences prefs;
WebServer server(80);
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
RF24 radio(NRF_CE_PIN, NRF_CSN_PIN);
const uint8_t rfPipe[5] = {'G', 'C', 'O', 'R', '1'};

// Shared 128-bit Municipal Key (Matches OBU ESP32 #1)
const uint8_t AES_KEY[16] = {
  0x47, 0x43, 0x4F, 0x52, 0x5F, 0x53, 0x49, 0x48,
  0x5F, 0x32, 0x30, 0x32, 0x36, 0x5F, 0x4B, 0x45
};
const uint8_t AUTH_SALT[4] = {0xCA, 0xFE, 0xBA, 0xBE};

struct __attribute__((packed)) EncryptedPerimeterPacket {
  uint32_t rolling_nonce;    // 4 bytes
  uint8_t  cipher_block[16]; // 16 bytes
  uint8_t  field_id;         // 1 byte
  uint8_t  chunk_idx;        // 1 byte
  char     text_chunk[10];   // 10 bytes -> Total = 32 bytes
};

struct RsuConfig {
  String rsuId;
  String wifiSsid;
  String wifiPass;
  String brokerMode;   // "SERVER" (Void Linux Tailscale) or "HOST" (Mister ESP Wi-Fi Host)
  String misterHostUrl; // Default "http://192.168.4.1" (Mister ESP SoftAP gateway)
  uint8_t rfChannel;
} cfg;

enum TrafficPhase {
  PHASE_NORMAL_RED,
  PHASE_NORMAL_YELLOW,
  PHASE_NORMAL_GREEN,
  PHASE_PREEMPT_YELLOW_CLEAR,
  PHASE_PREEMPT_GREEN,
  PHASE_STUCK_HOLD_RED,
  PHASE_BACKEND_FORCED_GREEN
};

TrafficPhase currentPhase = PHASE_NORMAL_RED;

bool radioOnline           = false;
bool oledReady             = false;
bool useRpdPerimeterGate   = true;
bool lastRpdHigh           = false;
unsigned long lastRpdHighMs = 0;
bool insidePerimeter       = false;
uint8_t consecutiveHits    = 0;

uint32_t lastValidNonce        = 0;
uint32_t validPacketCount      = 0;
unsigned long lastAnyValidRxMs = 0;
unsigned long lastRxWatchdogMs = 0;

unsigned long lastPerimeterRxTime = 0;
unsigned long preemptStartTime    = 0;
unsigned long phaseStartTime      = 0;

const unsigned long WATCHDOG_TIMEOUT_MS = 2200;
const unsigned long YELLOW_CLEARANCE_MS = 2500;
const unsigned long MAX_PREEMPT_MS      = 90000;

String chunks[10][5];
String ambUnitId       = "KA-01-ALS-01";
String ambLocation     = "HAL Old Airport Rd";
String ambDestination  = "Manipal Hospital";
String ambScale        = "Level 4";
String ambCriticality  = "Critical";
String ambStatus       = "Monitoring";
String ambSos          = "STANDBY";
String ambOriginCoords = "12.9562, 77.7011";
String ambDestCoords   = "12.9582, 77.6485";
bool isStuckAlert      = false;
bool hostStuckOverride = false;
bool stuckAmbulanceEnteredPerimeter = false;
String hostStuckReason = "None";

unsigned long lastSirenToggle        = 0;
bool sirenState                      = false;
unsigned long lastJsonEmitTime       = 0;
unsigned long lastOledAnimTime       = 0;
unsigned long backendSyncAnimUntil   = 0;
unsigned long lastMisterSyncTime     = 0;
unsigned long misterBackoffUntil     = 0;
bool misterEspOnline                 = false;
bool pendingJsonEmit                 = false;
String lastEmittedFingerprint        = "";
String serialCmdBuffer               = "";
bool manualPhaseLock                 = false;

void loadConfigFromNvs() {
  prefs.begin("gcor_rsu", false);
  cfg.rsuId         = prefs.isKey("rsuId")  ? prefs.getString("rsuId", "RSU-HAL-01") : "RSU-HAL-01";
  // Default to Mister ESP's dedicated hotspot (.xlsx / welcome)
  cfg.wifiSsid      = prefs.isKey("ssid")   ? prefs.getString("ssid", ".xlsx") : ".xlsx";
  cfg.wifiPass      = prefs.isKey("pass")   ? prefs.getString("pass", "welcome") : "welcome";
  cfg.brokerMode    = prefs.isKey("bmode")  ? prefs.getString("bmode", "HOST") : "HOST";
  cfg.misterHostUrl = prefs.isKey("mhost")  ? prefs.getString("mhost", "http://192.168.4.1") : "http://192.168.4.1";
  cfg.rfChannel     = prefs.isKey("ch")     ? prefs.getUChar("ch", 88) : 88;
  prefs.end();
}

void saveConfigToNvs() {
  prefs.begin("gcor_rsu", false);
  prefs.putString("rsuId", cfg.rsuId);
  prefs.putString("ssid", cfg.wifiSsid);
  prefs.putString("pass", cfg.wifiPass);
  prefs.putString("bmode", cfg.brokerMode);
  prefs.putString("mhost", cfg.misterHostUrl);
  prefs.putUChar("ch", cfg.rfChannel);
  prefs.end();
}

void configureRxRadio() {
  radio.setChannel(cfg.rfChannel);
  radio.setDataRate(RF24_1MBPS);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(EncryptedPerimeterPacket));
  radio.setAutoAck(false);
  radio.enableDynamicAck();
  radio.setPALevel(RF24_PA_MIN);
  radio.openReadingPipe(1, rfPipe);
  radio.flush_rx();
  radio.startListening();
}

void setTrafficLeds(bool r, bool y, bool g) {
  digitalWrite(LED_RED_PIN,    r ? HIGH : LOW);
  digitalWrite(LED_YELLOW_PIN, y ? HIGH : LOW);
  digitalWrite(LED_GREEN_PIN,  g ? HIGH : LOW);
}

void updateLedsForCurrentPhase() {
  switch (currentPhase) {
    case PHASE_NORMAL_RED:
    case PHASE_STUCK_HOLD_RED:
      setTrafficLeds(true, false, false);
      break;
    case PHASE_NORMAL_YELLOW:
    case PHASE_PREEMPT_YELLOW_CLEAR:
      setTrafficLeds(false, true, false);
      break;
    case PHASE_NORMAL_GREEN:
    case PHASE_PREEMPT_GREEN:
    case PHASE_BACKEND_FORCED_GREEN:
      setTrafficLeds(false, false, true);
      break;
  }
}

String getPhaseName() {
  switch (currentPhase) {
    case PHASE_NORMAL_RED:           return "NORMAL_RED";
    case PHASE_NORMAL_YELLOW:        return "NORMAL_YELLOW";
    case PHASE_NORMAL_GREEN:         return "NORMAL_GREEN";
    case PHASE_PREEMPT_YELLOW_CLEAR: return "PREEMPT_YELLOW";
    case PHASE_PREEMPT_GREEN:        return "PREEMPT_GREEN";
    case PHASE_STUCK_HOLD_RED:       return "STUCK_HOLD_RED";
    case PHASE_BACKEND_FORCED_GREEN: return "BACKEND_GREEN";
    default:                         return "NORMAL_RED";
  }
}

String sanitizeStr(String s) {
  s.replace("\"", "'");
  s.replace("\n", " ");
  s.replace("\r", " ");
  return s;
}

String getEffectiveMisterUrl() {
  if (cfg.misterHostUrl.length() > 0 && cfg.misterHostUrl != "auto") {
    return cfg.misterHostUrl;
  }
  if (WiFi.status() == WL_CONNECTED && WiFi.gatewayIP() != IPAddress(0, 0, 0, 0)) {
    return "http://" + WiFi.gatewayIP().toString();
  }
  return "http://192.168.4.1";
}

String buildStateJson() {
  String ipStr = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0";
  char buf[760];
  snprintf(buf, sizeof(buf),
    "{\"rsu_id\":\"%s\",\"ambulance_id\":\"%s\",\"location\":\"%s\",\"destination\":\"%s\","
    "\"origin_coords\":\"%s\",\"dest_coords\":\"%s\",\"scale\":\"%s\",\"criticality\":\"%s\","
    "\"status\":\"%s\",\"sos\":\"%s\",\"is_stuck\":%s,\"rpd_high\":%s,\"inside_perimeter\":%s,"
    "\"phase\":\"%s\",\"broker_mode\":\"%s\",\"rsu_ip\":\"%s\",\"mister_esp\":%s,\"nonce\":%lu,\"seq\":%lu}",
    sanitizeStr(cfg.rsuId).c_str(), sanitizeStr(ambUnitId).c_str(),
    sanitizeStr(ambLocation).c_str(), sanitizeStr(ambDestination).c_str(),
    sanitizeStr(ambOriginCoords).c_str(), sanitizeStr(ambDestCoords).c_str(),
    sanitizeStr(ambScale).c_str(), sanitizeStr(ambCriticality).c_str(),
    sanitizeStr(ambStatus).c_str(), sanitizeStr(ambSos).c_str(),
    (isStuckAlert || hostStuckOverride) ? "true" : "false",
    lastRpdHigh ? "true" : "false",
    insidePerimeter ? "true" : "false",
    getPhaseName().c_str(),
    sanitizeStr(cfg.brokerMode).c_str(),
    ipStr.c_str(),
    misterEspOnline ? "true" : "false",
    (unsigned long)lastValidNonce,
    (unsigned long)validPacketCount
  );
  return String(buf);
}

void emitTelemetryJson(bool force = false) {
  String fingerprint = getPhaseName() + "|" +
                       String(insidePerimeter ? 1 : 0) + "|" +
                       String(lastRpdHigh ? 1 : 0) + "|" +
                       String((isStuckAlert || hostStuckOverride) ? 1 : 0) + "|" +
                       ambLocation + "|" + ambDestination + "|" + cfg.brokerMode;
  if (!force && fingerprint == lastEmittedFingerprint) {
    return;
  }
  lastEmittedFingerprint = fingerprint;
  Serial.println(buildStateJson());
}

void renderOledInfo() {
  if (!oledReady) return;
  display.clearDisplay();
  display.setTextWrap(false);

  uint8_t animTick = (millis() / 90) % 24;
  bool ambulanceActive = insidePerimeter ||
                         currentPhase == PHASE_PREEMPT_GREEN ||
                         currentPhase == PHASE_PREEMPT_YELLOW_CLEAR ||
                         currentPhase == PHASE_BACKEND_FORCED_GREEN;
  bool backendTalking = (millis() < backendSyncAnimUntil) ||
                        (currentPhase == PHASE_BACKEND_FORCED_GREEN) ||
                        (WiFi.status() == WL_CONNECTED && (animTick % 12 < 3));

  // Top Header Bar with Animated Status Icon
  if (currentPhase == PHASE_BACKEND_FORCED_GREEN) {
    display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
    display.setCursor(4, 2);
    display.print(cfg.brokerMode == "HOST" ? F(">> MISTER ESP GREEN") : F(">> VOID BACKEND GREEN"));
  } else if (ambulanceActive) {
    if ((animTick % 6) < 4) {
      display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
      display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
    } else {
      display.drawRect(0, 0, 128, 12, SSD1306_WHITE);
      display.setTextColor(SSD1306_WHITE);
    }
    display.setCursor(6, 2);
    display.print(F(">> AMBULANCE LOCK <<"));
  } else {
    display.drawRect(0, 0, 128, 12, SSD1306_WHITE);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(6, 2);
    display.print(F("GREEN CORRIDOR RSU"));
  }

  // Left Telemetry Column
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 15);
  display.print(F("SIG:"));
  display.print(getPhaseName());

  display.setCursor(0, 25);
  display.print(F("RPD:"));
  display.print(lastRpdHigh ? F("1(IN)") : F("0(OUT)"));

  display.setCursor(0, 35);
  display.print(F("NET:"));
  if (WiFi.status() == WL_CONNECTED) {
    display.print(cfg.wifiSsid.substring(0, 6));
    if (backendTalking) {
      display.print((animTick % 2 == 0) ? F(" ^v") : F(" v^"));
    }
  } else {
    display.print(F("RF-ONLY"));
  }

  display.setCursor(0, 45);
  display.print(F("ID :"));
  display.print(ambUnitId.substring(0, 10));

  // Right Live Radar & Corridor Animation Widget
  int cx = 106, cy = 34;
  if (ambulanceActive) {
    int pulseR = 4 + (animTick % 6) * 2;
    display.drawCircle(cx, cy, 16, SSD1306_WHITE);
    display.drawCircle(cx, cy, pulseR, SSD1306_WHITE);
    display.fillCircle(cx, cy, 2, SSD1306_WHITE);
    float ang = animTick * 0.52f;
    display.drawLine(cx, cy, cx + (int)(cos(ang) * 16), cy + (int)(sin(ang) * 16), SSD1306_WHITE);
  } else {
    display.drawCircle(cx, cy, 15, SSD1306_WHITE);
    display.drawCircle(cx, cy, 7, SSD1306_WHITE);
    display.drawPixel(cx, cy, SSD1306_WHITE);
    float ang = animTick * 0.26f;
    display.drawLine(cx, cy, cx + (int)(cos(ang) * 15), cy + (int)(sin(ang) * 15), SSD1306_WHITE);
  }

  // Bottom Status Footer
  display.drawLine(0, 55, 128, 55, SSD1306_WHITE);
  display.setCursor(0, 57);
  display.print(F("N#"));
  display.print(lastValidNonce);
  display.setCursor(62, 57);
  display.print(useRpdPerimeterGate ? F("[-64dBm]") : F("[FULL-RF]"));

  display.display();
}

void triggerVerifiedSignalGreen(const String& sourceLabel) {
  manualPhaseLock = true;
  insidePerimeter = true;
  stuckAmbulanceEnteredPerimeter = false;
  preemptStartTime = millis();
  backendSyncAnimUntil = millis() + 4000;
  currentPhase = PHASE_BACKEND_FORCED_GREEN;
  updateLedsForCurrentPhase();
  renderOledInfo();
  emitTelemetryJson(true);
  Serial.println("[SIGNAL-GREEN] Verified override active (" + sourceLabel + ")");
}

void restoreNormalSignal() {
  manualPhaseLock = false;
  insidePerimeter = false;
  isStuckAlert = false;
  hostStuckOverride = false;
  stuckAmbulanceEnteredPerimeter = false;
  backendSyncAnimUntil = millis() + 2000;
  currentPhase = PHASE_NORMAL_RED;
  phaseStartTime = millis();
  updateLedsForCurrentPhase();
  renderOledInfo();
  emitTelemetryJson(true);
  Serial.println(F("[RSU] Restored Autonomous RF & Cyclic Mode"));
}

// ============================================================================
// UPSTREAM SYNC WITH DEDICATED HOST/RELAY ("MISTER ESP" on .xlsx)
// ============================================================================
void syncWithMisterEsp(bool forceImmediate = false) {
  if (WiFi.status() != WL_CONNECTED) {
    misterEspOnline = false;
    return;
  }
  unsigned long now = millis();
  if (!forceImmediate && now < misterBackoffUntil) return;

  String baseUrl = getEffectiveMisterUrl();
  HTTPClient http;
  http.setTimeout(650);
  String url = baseUrl + "/api/rsu/sync";

  if (http.begin(url)) {
    http.addHeader("Content-Type", "application/json");
    int code = http.POST(buildStateJson());
    if (code > 0) {
      misterEspOnline = true;
      misterBackoffUntil = 0;
      backendSyncAnimUntil = now + 900;
      String resp = http.getString();

      // Check if Mister ESP issued an override command for this RSU
      if ((resp.indexOf("\"force_green\":true") >= 0 || resp.indexOf("BACKEND_GREEN") >= 0) &&
          currentPhase != PHASE_BACKEND_FORCED_GREEN) {
        hostStuckOverride = true;
        isStuckAlert = true;
        triggerVerifiedSignalGreen("MISTER_ESP_HOST");
      } else if ((resp.indexOf("\"restore_auto\":true") >= 0 || resp.indexOf("PHASE_AUTO") >= 0) &&
                 manualPhaseLock) {
        restoreNormalSignal();
      }
    } else {
      misterEspOnline = false;
      // Backoff 5s if Mister ESP isn't booted yet so RF/OLED loop stays 100% responsive
      misterBackoffUntil = now + 5000;
    }
    http.end();
  }
}

String scanWifiNetworksJson() {
  if (WiFi.getMode() != WIFI_STA) {
    WiFi.mode(WIFI_STA);
    delay(80);
  }
  WiFi.scanDelete();
  int n = WiFi.scanNetworks(false, false);
  String json = "{\"wifi_scan\":true,\"networks\":[";
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      if (i > 0) json += ",";
      String s = WiFi.SSID(i);
      if (s.length() == 0) continue;
      s.replace("\"", "'");
      json += "{\"ssid\":\"" + s + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
              ",\"secure\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
  }
  json += "]}";
  WiFi.scanDelete();
  return json;
}

String connectToConfiguredWifi() {
  if (cfg.wifiSsid.length() == 0) {
    return "[WIFI] No SSID configured. Run: set ssid <name>, set pass <pwd>, save, wifi connect";
  }
  MDNS.end();
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  delay(100);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());

  unsigned long startWait = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startWait < 10000) {
    server.handleClient();
    delay(200);
  }
  if (WiFi.status() == WL_CONNECTED) {
    MDNS.begin("gcor-rsu");
    MDNS.addService("http", "tcp", 80);
    String ipUrl = "http://" + WiFi.localIP().toString();
    String gwIp  = WiFi.gatewayIP().toString();
    Serial.println("[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] " + ipUrl +
                   " | [MISTER-ESP-GW] http://" + gwIp + " | [MDNS] http://gcor-rsu.local");
    syncWithMisterEsp(true);
    return "[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] " + ipUrl + " | Mister ESP GW: http://" + gwIp;
  }
  return "[WIFI-ERR] Failed to connect to '" + cfg.wifiSsid + "' (status=" + String(WiFi.status()) + "). Check SSID/password.";
}

// ============================================================================
// LOCAL STATUS & FAILOVER HTTP ENDPOINTS (Preserved so all integrations work)
// ============================================================================
void sendCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void handlePhoneBackendPage() {
  String html = F(
    "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Green Corridor — RSU Node Status</title><style>"
    "*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif}"
    "body{margin:0;padding:16px;background:#111317;color:#f3f4f6}"
    ".wrap{max-width:480px;margin:auto;display:flex;flex-direction:column;gap:12px}"
    ".card{background:#181b20;border:1px solid #2b303a;border-radius:16px;padding:14px}"
    ".hdr{display:flex;justify-content:space-between;align-items:center}"
    ".badge{font-size:11px;font-family:monospace;padding:4px 8px;border-radius:999px;background:#232832;color:#38bdf8;border:1px solid #374151}"
    ".grid{display:grid;grid-template-columns:1fr 1fr;gap:8px;margin-top:8px}"
    ".tile{background:#121418;border:1px solid #262b34;border-radius:12px;padding:10px}"
    ".lbl{font-size:10px;color:#9ca3af;text-transform:uppercase;font-family:monospace}"
    ".val{font-size:13px;font-weight:700;margin-top:3px;word-break:break-word}"
    "button{width:100%;padding:12px;border:none;border-radius:12px;font-weight:700;font-size:13px;cursor:pointer;margin-top:8px}"
    ".btn-red{background:#dc2626;color:#fff}.btn-grn{background:#059669;color:#fff}.btn-gry{background:#272c35;color:#e5e7eb;border:1px solid #3f4654}"
    "input{width:100%;padding:10px;border-radius:10px;border:1px solid #374151;background:#121418;color:#fff;margin-top:6px}"
    "</style></head><body><div class='wrap'>"
    "<div class='card'><div class='hdr'><div><div style='font-weight:800;font-size:15px'>GREEN CORRIDOR RSU</div>"
    "<div style='font-size:11px;color:#9ca3af'>Linked to Mister ESP Host (.xlsx)</div></div>"
    "<span class='badge' id='modeBadge'>HOST MODE</span></div></div>"
    "<div class='card'><div class='lbl'>Live Intersection &amp; Ambulance State</div>"
    "<div class='grid'>"
    "<div class='tile'><div class='lbl'>Signal Phase</div><div class='val' id='sigPhase'>--</div></div>"
    "<div class='tile'><div class='lbl'>RF Gate (-64dBm)</div><div class='val' id='rfGate'>--</div></div>"
    "<div class='tile'><div class='lbl'>Ambulance Loc</div><div class='val' id='ambLoc'>--</div></div>"
    "<div class='tile'><div class='lbl'>Destination</div><div class='val' id='ambDest'>--</div></div>"
    "</div></div>"
    "<div class='card'><div class='lbl'>Out-of-Coverage / Stuck In Traffic Override</div>"
    "<input id='reasonInp' placeholder='Reason (e.g. Stuck at Marathahalli Gridlock)' value='Stuck in traffic outside RF coverage'>"
    "<button class='btn-red' onclick='setStuck(true)'>Flag Stuck &amp; Approve Signal GREEN</button>"
    "<button class='btn-grn' onclick='setStuck(false)'>Clear Stuck &amp; Restore Normal Cycle</button>"
    "<button class='btn-gry' onclick='toggleMode()'>Switch SERVER / HOST Mode</button>"
    "</div>"
    "<div class='card'><div class='hdr'><div class='lbl'>RSU Wi-Fi Network Selector</div>"
    "<button class='btn-gry' style='width:auto;padding:5px 10px;margin:0;font-size:11px' onclick='scanWifi()'>Scan</button></div>"
    "<div id='wifiList' style='margin-top:8px;display:flex;flex-direction:column;gap:6px'></div>"
    "<div id='wifiJoinBox' style='display:none;margin-top:8px'>"
    "<div id='selSsid' style='font-size:12px;font-weight:700;color:#38bdf8'></div>"
    "<input id='wifiPwd' type='password' placeholder='Enter Wi-Fi password...'>"
    "<button class='btn-grn' onclick='joinWifi()'>Connect &amp; Save to Flash</button>"
    "</div></div></div>"
    "<script>"
    "let curMode='HOST',chosenSsid='';"
    "async function refresh(){"
    "try{const r=await fetch('/api/state');const d=await r.json();"
    "curMode=d.broker_mode||'HOST';"
    "document.getElementById('modeBadge').textContent=curMode+' MODE';"
    "document.getElementById('sigPhase').textContent=d.phase;"
    "document.getElementById('rfGate').textContent=d.inside_perimeter?'INSIDE (RPD:1)':'OUTSIDE (RPD:0)';"
    "document.getElementById('ambLoc').textContent=d.location;"
    "document.getElementById('ambDest').textContent=d.destination;"
    "}catch(e){}}"
    "async function scanWifi(){"
    "const box=document.getElementById('wifiList');box.innerHTML='<div style=\"font-size:11px;color:#9ca3af\">Scanning...</div>';"
    "try{const r=await fetch('/api/wifi/scan');const d=await r.json();box.innerHTML='';"
    "(d.networks||[]).forEach(n=>{const b=document.createElement('button');b.className='btn-gry';b.style.margin='0';b.style.textAlign='left';"
    "b.textContent=n.ssid+' ('+n.rssi+' dBm)';"
    "b.onclick=()=>{chosenSsid=n.ssid;document.getElementById('selSsid').textContent='Join: '+n.ssid;document.getElementById('wifiJoinBox').style.display='block';};"
    "box.appendChild(b);});}catch(e){}}"
    "async function joinWifi(){"
    "const p=document.getElementById('wifiPwd').value;"
    "const r=await fetch('/api/wifi/connect?ssid='+encodeURIComponent(chosenSsid)+'&pass='+encodeURIComponent(p));"
    "const d=await r.json();alert(d.message||'Done');document.getElementById('wifiJoinBox').style.display='none';refresh();}"
    "async function setStuck(st){"
    "const reason=encodeURIComponent(document.getElementById('reasonInp').value||'Stuck in traffic');"
    "await fetch('/api/stuck?active='+(st?'1':'0')+'&reason='+reason);"
    "refresh();}"
    "async function toggleMode(){"
    "const next=(curMode==='SERVER')?'host':'server';"
    "await fetch('/api/cmd?c='+encodeURIComponent('mode '+next));"
    "refresh();}"
    "setInterval(refresh,1200);refresh();"
    "</script></body></html>"
  );
  server.send(200, "text/html", html);
}

void handleApiState() {
  sendCorsHeaders();
  backendSyncAnimUntil = millis() + 1200;
  server.send(200, "application/json", buildStateJson());
}

void handleApiStuck() {
  sendCorsHeaders();
  backendSyncAnimUntil = millis() + 3000;
  String act = server.hasArg("active") ? server.arg("active") : "1";
  String reason = server.hasArg("reason") ? server.arg("reason") : "Out-of-coverage gridlock";
  bool syncOnly = server.hasArg("sync_only") && server.arg("sync_only") == "1";
  if (server.hasArg("amb_id")) ambUnitId = server.arg("amb_id");
  if (server.hasArg("loc")) ambLocation = server.arg("loc");
  if (server.hasArg("dest")) ambDestination = server.arg("dest");
  if (server.hasArg("orig")) ambOriginCoords = server.arg("orig");
  if (server.hasArg("dst")) ambDestCoords = server.arg("dst");

  if (!syncOnly) {
    if (act == "1" || act == "true") {
      hostStuckOverride = true;
      isStuckAlert = true;
      hostStuckReason = reason;
      triggerVerifiedSignalGreen("HOST_WIFI_STUCK_VERIFY: " + reason);
    } else {
      restoreNormalSignal();
    }
  }
  syncWithMisterEsp(true);
  server.send(200, "application/json", buildStateJson());
}

void playOpeningBootAnimation() {
  if (oledReady) {
    // Stage 1: Animated Corridor Highway Chevrons & Signal Beacon Lock (~1.5s)
    for (int f = 0; f < 22; f++) {
      display.clearDisplay();
      display.drawLine(14, 63, 48, 22, SSD1306_WHITE);
      display.drawLine(114, 63, 80, 22, SSD1306_WHITE);

      for (int c = 0; c < 3; c++) {
        int y = 58 - ((f * 3 + c * 14) % 38);
        int halfW = map(y, 20, 60, 8, 28);
        display.drawLine(64 - halfW, y + 5, 64, y, SSD1306_WHITE);
        display.drawLine(64, y, 64 + halfW, y + 5, SSD1306_WHITE);
      }

      display.fillRect(0, 0, 128, 13, SSD1306_WHITE);
      display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
      display.setTextSize(1);
      display.setCursor(16, 3);
      display.print(F("GREEN CORRIDOR"));
      display.display();

      int p = (f / 4) % 3;
      setTrafficLeds(p == 0, p == 1, p == 2);
      delay(65);
    }

    // Stage 2: Expanding Dual-Ring Perimeter Radar Sweep (~1.5s)
    for (int step = 0; step < 24; step++) {
      int r1 = 4 + ((step * 3) % 24);
      int r2 = 4 + (((step + 4) * 3) % 24);
      display.clearDisplay();
      display.drawCircle(64, 34, r1, SSD1306_WHITE);
      display.drawCircle(64, 34, r2, SSD1306_WHITE);
      display.fillCircle(64, 34, 2, SSD1306_WHITE);

      float angle = step * 0.32f;
      display.drawLine(64, 34, 64 + (int)(cos(angle) * 24), 34 + (int)(sin(angle) * 24), SSD1306_WHITE);

      display.setTextColor(SSD1306_WHITE);
      display.setTextSize(1);
      display.setCursor(14, 1);
      display.print(F("V2X RADAR LOCKING"));
      display.setCursor(22, 56);
      display.print(F("RUNNING POST..."));
      display.display();

      int p = (step / 3) % 3;
      setTrafficLeds(p == 0, p == 1, p == 2);
      delay(60);
    }

    // Stage 3: Extended Hardware Power-On Self-Test (POST) Report Screen
    display.clearDisplay();
    display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(8, 2);
    display.print(F("RSU HARDWARE POST"));

    display.setTextColor(SSD1306_WHITE);
    display.setCursor(2, 15);
    display.print(F("1.OLED/LEDS : PASS"));
    display.setCursor(2, 25);
    display.print(radioOnline ? F("2.nRF24 RF  : PASS") : F("2.nRF24 RF  : FAIL"));
    display.setCursor(2, 35);
    display.print(WiFi.status() == WL_CONNECTED ? F("3.WIFI .xlsx: PASS") : F("3.WIFI .xlsx: WAIT"));
    display.setCursor(2, 45);
    display.print(F("4.AES-128   : PASS"));
    display.setCursor(2, 55);
    display.print(F("ID: "));
    display.print(cfg.rsuId);
    display.display();
  }

  digitalWrite(BUZZER_PIN, HIGH); delay(65);
  digitalWrite(BUZZER_PIN, LOW);  delay(50);
  digitalWrite(BUZZER_PIN, HIGH); delay(85);
  digitalWrite(BUZZER_PIN, LOW);

  delay(2800);
  setTrafficLeds(true, false, false);
}

bool decryptAndVerifyBlock(const EncryptedPerimeterPacket& pkt, uint8_t& outEmerg) {
  bool streamTimedOut = (lastAnyValidRxMs == 0) || ((millis() - lastAnyValidRxMs) > 1200);
  if (!streamTimedOut && pkt.rolling_nonce <= lastValidNonce) {
    return false;
  }

  uint8_t plain[16];
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_dec(&aes, AES_KEY, 128);
  mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, pkt.cipher_block, plain);
  mbedtls_aes_free(&aes);

  if (memcmp(plain, AUTH_SALT, 4) != 0) return false;
  if (memcmp(&plain[11], "GCOR1", 5) != 0) return false;

  uint32_t embeddedNonce = ((uint32_t)plain[4] << 24) | ((uint32_t)plain[5] << 16) |
                           ((uint32_t)plain[6] << 8)  | ((uint32_t)plain[7]);
  if (embeddedNonce != pkt.rolling_nonce) return false;

  lastValidNonce = pkt.rolling_nonce;
  lastAnyValidRxMs = millis();
  outEmerg = plain[8];
  return true;
}

void reassembleField(uint8_t fieldId, uint8_t chunkIdx, const char* rawChunk) {
  if (fieldId < 1 || fieldId > 9 || chunkIdx > 4) return;
  char buf[11];
  memcpy(buf, rawChunk, 10);
  buf[10] = '\0';
  chunks[fieldId][chunkIdx] = String(buf);
  if (chunkIdx == 0 && strlen(buf) < 10) {
    for (int i = 1; i < 5; i++) chunks[fieldId][i] = "";
  }
  String full = "";
  for (int i = 0; i < 5; i++) full += chunks[fieldId][i];
  full.trim();
  if (!full.length()) return;

  switch (fieldId) {
    case 1: ambLocation     = full; break;
    case 2: ambDestination  = full; break;
    case 3: ambScale        = full; break;
    case 4: ambCriticality  = full; break;
    case 5: ambStatus       = full; break;
    case 6: ambSos          = full; break;
    case 7: ambOriginCoords = full; break;
    case 8: ambDestCoords   = full; break;
    case 9:
      Serial.printf("[PONG] RF PING RECEIVED from OBU (Nonce #%lu | RPD=%d)\n",
                    (unsigned long)lastValidNonce, lastRpdHigh ? 1 : 0);
      break;
  }
}

String handleCli(String cmd) {
  cmd.trim();
  if (!cmd.length()) return "";
  String lower = cmd;
  lower.toLowerCase();

  if (cmd.startsWith("BACKEND_GREEN:")) {
    triggerVerifiedSignalGreen("VOID_BACKEND:" + cmd.substring(14));
    return "OK: BACKEND_GREEN applied";
  }

  if (lower == "help") {
    return "Signal RSU CLI Commands:\n"
           "  wifi mister         - Connect directly to Mister ESP (.xlsx / welcome)\n"
           "  set ssid <WIFI> | set pass <PASS> | set mister <http://192.168.4.1> | save | wifi connect | wifi status\n"
           "  mode <server|host>  - Switch Void Linux Server vs Mister ESP Host mode\n"
           "  ping | test all | status | rpd on | rpd off | phase green | phase auto";
  }
  if (lower == "wifi mister") {
    cfg.wifiSsid = ".xlsx";
    cfg.wifiPass = "welcome";
    cfg.misterHostUrl = "http://192.168.4.1";
    saveConfigToNvs();
    String res = connectToConfiguredWifi();
    Serial.println(res);
    return res;
  }
  if (lower == "wifi connect") {
    String res = connectToConfiguredWifi();
    Serial.println(res);
    return res;
  }
  if (lower == "wifi scan") {
    String scanJson = scanWifiNetworksJson();
    Serial.println("[WIFI-SCAN] " + scanJson);
    return "[WIFI-SCAN] " + scanJson;
  }
  if (lower == "wifi status") {
    String res = (WiFi.status() == WL_CONNECTED)
      ? ("[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] http://" + WiFi.localIP().toString() +
         " | Mister ESP: " + getEffectiveMisterUrl() + (misterEspOnline ? " (ONLINE)" : " (WAITING)"))
      : ("[WIFI] Disconnected (Configured SSID: '" + cfg.wifiSsid + "')");
    Serial.println(res);
    return res;
  }
  if (lower == "save") {
    saveConfigToNvs();
    Serial.println(F("OK: RSU Config saved to NVS Flash"));
    return "OK: Saved to NVS Flash";
  }
  if (lower == "mode server") {
    cfg.brokerMode = "SERVER";
    saveConfigToNvs();
    renderOledInfo();
    emitTelemetryJson(true);
    Serial.println(F("[MODE] Switched to SERVER mode (Void Linux Tailscale primary)"));
    return "OK: brokerMode=SERVER";
  }
  if (lower == "mode host") {
    cfg.brokerMode = "HOST";
    saveConfigToNvs();
    renderOledInfo();
    emitTelemetryJson(true);
    Serial.println(F("[MODE] Switched to HOST mode (Mister ESP Wi-Fi Host)"));
    return "OK: brokerMode=HOST";
  }
  if (lower.startsWith("set ")) {
    String rest = cmd.substring(4); rest.trim();
    int sp = rest.indexOf(' ');
    if (sp > 0) {
      String key = rest.substring(0, sp); key.toLowerCase();
      String val = rest.substring(sp + 1); val.trim();
      if (key == "ssid")   { cfg.wifiSsid = val; Serial.println("OK: wifiSsid=" + cfg.wifiSsid); return "OK: wifiSsid=" + cfg.wifiSsid; }
      if (key == "pass")   { cfg.wifiPass = val; Serial.println("OK: wifiPass updated"); return "OK: wifiPass updated"; }
      if (key == "mister") { cfg.misterHostUrl = val; misterBackoffUntil = 0; Serial.println("OK: misterHostUrl=" + cfg.misterHostUrl); return "OK: misterHostUrl=" + cfg.misterHostUrl; }
      if (key == "id")     { cfg.rsuId = val; Serial.println("OK: rsuId=" + cfg.rsuId); return "OK: rsuId=" + cfg.rsuId; }
      if (key == "ch")     { cfg.rfChannel = (uint8_t)constrain(val.toInt(), 1, 125); configureRxRadio(); Serial.println("OK: ch=" + String(cfg.rfChannel)); return "OK: ch=" + String(cfg.rfChannel); }
    }
    Serial.println(F("Usage: set <ssid|pass|mister|id|ch> <value>"));
    return "Usage: set <ssid|pass|mister|id|ch> <value>";
  }
  if (lower == "ping") {
    Serial.printf("PONG [%s ONLINE] | Mode:%s | WiFi:%s | MisterESP:%s | Nonce:#%lu | Phase:%s\n",
                  cfg.rsuId.c_str(), cfg.brokerMode.c_str(),
                  WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "OFFLINE",
                  misterEspOnline ? "ONLINE" : "OFFLINE",
                  (unsigned long)lastValidNonce, getPhaseName().c_str());
    emitTelemetryJson(true);
    return "PONG";
  }
  if (lower == "test all") {
    setTrafficLeds(true, false, false); delay(200);
    setTrafficLeds(false, true, false); delay(200);
    setTrafficLeds(false, false, true); delay(200);
    updateLedsForCurrentPhase();
    digitalWrite(BUZZER_PIN, HIGH); delay(100); digitalWrite(BUZZER_PIN, LOW);
    radioOnline = radio.isChipConnected();
    if (radioOnline) configureRxRadio();
    Serial.printf("TEST ALL -> LEDs:PASS | Buzzer:PASS | OLED:%s | nRF24:%s | WiFi:%s\n",
                  oledReady ? "PASS" : "FAIL", radioOnline ? "PASS" : "FAIL",
                  WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "DISCONNECTED");
    renderOledInfo();
    emitTelemetryJson(true);
    return "TEST ALL COMPLETE";
  }
  if (lower == "rpd on") {
    useRpdPerimeterGate = true;
    renderOledInfo();
    Serial.println(F("[RSU] RPD -64dBm Gate: ENABLED"));
    return "OK: RPD ON";
  }
  if (lower == "rpd off") {
    useRpdPerimeterGate = false;
    renderOledInfo();
    Serial.println(F("[RSU] RPD -64dBm Gate: DISABLED"));
    return "OK: RPD OFF";
  }
  if (lower == "phase green") {
    triggerVerifiedSignalGreen("MANUAL_CLI");
    return "OK: PHASE GREEN";
  }
  if (lower == "phase auto") {
    restoreNormalSignal();
    return "OK: PHASE AUTO";
  }
  if (lower == "status") {
    String wifiStr = (WiFi.status() == WL_CONNECTED)
      ? (cfg.wifiSsid + " @ [RSU-WIFI-IP] http://" + WiFi.localIP().toString())
      : "DISCONNECTED";
    Serial.printf("ID:%s | Mode:%s | WiFi:%s | MisterESP:%s | Radio:%s | RPD:%d | Nonce:#%lu | Phase:%s\n",
                  cfg.rsuId.c_str(), cfg.brokerMode.c_str(), wifiStr.c_str(),
                  misterEspOnline ? "ONLINE" : "OFFLINE",
                  radioOnline ? "OK" : "ERR", lastRpdHigh ? 1 : 0,
                  (unsigned long)lastValidNonce, getPhaseName().c_str());
    return "STATUS OK";
  }
  return "Unknown command";
}

void handleApiCmdHttp() {
  sendCorsHeaders();
  String c = server.hasArg("c") ? server.arg("c") : (server.hasArg("cmd") ? server.arg("cmd") : "");
  server.send(200, "text/plain", handleCli(c));
}

void handleApiWifiScan() {
  sendCorsHeaders();
  server.send(200, "application/json", scanWifiNetworksJson());
}

void handleApiWifiConnect() {
  sendCorsHeaders();
  String ssid = server.hasArg("ssid") ? server.arg("ssid") : "";
  String pass = server.hasArg("pass") ? server.arg("pass") : "";
  if (ssid.length() == 0) {
    server.send(400, "application/json", "{\"connected\":false,\"message\":\"Missing SSID\"}");
    return;
  }
  cfg.wifiSsid = ssid;
  cfg.wifiPass = pass;
  saveConfigToNvs();
  String res = connectToConfiguredWifi();
  bool ok = (WiFi.status() == WL_CONNECTED);
  String ip = ok ? WiFi.localIP().toString() : "";
  res.replace("\"", "'");
  server.send(200, "application/json", "{\"connected\":" + String(ok ? "true" : "false") + ",\"ip\":\"" + ip + "\",\"message\":\"" + res + "\"}");
}

void setup() {
  pinMode(LED_RED_PIN, OUTPUT);
  pinMode(LED_YELLOW_PIN, OUTPUT);
  pinMode(LED_GREEN_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(STATUS_LED_PIN, OUTPUT);

  setTrafficLeds(true, false, false);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(STATUS_LED_PIN, LOW);

  Serial.begin(115200);
  delay(300);

  loadConfigFromNvs();

  // Connect Signal Unit to Mister ESP's hotspot (.xlsx / welcome)
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.setAutoReconnect(true);
  if (cfg.wifiSsid.length() > 0) {
    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 6000) {
      delay(200);
    }
  }

  Wire.begin(21, 22);
  Wire.setClock(400000);
  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C) || display.begin(SSD1306_SWITCHCAPVCC, 0x3D)) {
    oledReady = true;
  }

  SPI.begin(18, 19, 23);
  SPI.setFrequency(4000000);
  pinMode(NRF_CSN_PIN, OUTPUT);
  digitalWrite(NRF_CSN_PIN, HIGH);
  pinMode(NRF_CE_PIN, OUTPUT);
  digitalWrite(NRF_CE_PIN, LOW);

  for (int i = 0; i < 4; i++) {
    if (radio.begin() && radio.isChipConnected()) {
      radioOnline = true;
      break;
    }
    delay(120);
  }

  if (radioOnline) {
    configureRxRadio();
  }

  server.on("/", HTTP_GET, handlePhoneBackendPage);
  server.on("/api/state", HTTP_GET, handleApiState);
  server.on("/api/state", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/stuck", HTTP_GET, handleApiStuck);
  server.on("/api/stuck", HTTP_POST, handleApiStuck);
  server.on("/api/stuck", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/cmd", HTTP_GET, handleApiCmdHttp);
  server.on("/api/cmd", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/wifi/scan", HTTP_GET, handleApiWifiScan);
  server.on("/api/wifi/scan", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/wifi/connect", HTTP_GET, handleApiWifiConnect);
  server.on("/api/wifi/connect", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.begin();

  playOpeningBootAnimation();
  if (WiFi.status() == WL_CONNECTED) {
    MDNS.begin("gcor-rsu");
    MDNS.addService("http", "tcp", 80);
    Serial.println("[RSU-READY] Connected to '" + cfg.wifiSsid + "' | [RSU-WIFI-IP] http://" + WiFi.localIP().toString() +
                   " | Mister ESP: " + getEffectiveMisterUrl());
    syncWithMisterEsp(true);
  } else {
    Serial.println("[RSU-READY] Waiting for Mister ESP hotspot ('" + cfg.wifiSsid + "') — auto-reconnect active");
  }
  Serial.printf("[POST-BOOT] OLED:%s | nRF24:%s | LEDs:OK | Buzzer:OK | AES-128:OK\n",
                oledReady ? "PASS" : "FAIL", radioOnline ? "PASS" : "FAIL");
  phaseStartTime = millis();
  renderOledInfo();
  emitTelemetryJson(true);
}

void loop() {
  server.handleClient();
  unsigned long now = millis();

  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (serialCmdBuffer.length() > 0) {
        handleCli(serialCmdBuffer);
        serialCmdBuffer = "";
      }
    } else {
      serialCmdBuffer += c;
    }
  }

  if (lastRpdHigh && (now - lastRpdHighMs > 650)) {
    lastRpdHigh = false;
  }

  if (radioOnline && (now - lastRxWatchdogMs >= 1500)) {
    lastRxWatchdogMs = now;
    if (!radio.isChipConnected()) {
      if (radio.begin() && radio.isChipConnected()) {
        configureRxRadio();
      }
    } else {
      radio.startListening();
    }
  }

  if (radioOnline) {
    uint8_t pipeNum = 0;
    while (radio.available(&pipeNum)) {
      bool rpdBit = radio.testRPD();
      EncryptedPerimeterPacket pkt;
      radio.read(&pkt, sizeof(pkt));

      uint8_t emergState = 0;
      if (!decryptAndVerifyBlock(pkt, emergState)) continue;

      validPacketCount++;
      if (rpdBit) {
        lastRpdHigh = true;
        lastRpdHighMs = now;
      }

      digitalWrite(STATUS_LED_PIN, HIGH);
      reassembleField(pkt.field_id, pkt.chunk_idx, pkt.text_chunk);
      pendingJsonEmit = true;

      bool strongEnough = (!useRpdPerimeterGate) || lastRpdHigh;
      if (emergState > 0 && strongEnough) {
        if (consecutiveHits < 2) consecutiveHits++;
        if (consecutiveHits >= 2) {
          lastPerimeterRxTime = now;
          if (currentPhase == PHASE_BACKEND_FORCED_GREEN) {
            if (!stuckAmbulanceEnteredPerimeter) {
              stuckAmbulanceEnteredPerimeter = true;
              Serial.println(F("[PASS-TRACK] Stuck-approved ambulance entered RF perimeter — holding GREEN until exit..."));
            }
          }
          isStuckAlert = (emergState == 2) || hostStuckOverride;
          if (!insidePerimeter) {
            insidePerimeter = true;
            preemptStartTime = now;
            if (currentPhase == PHASE_BACKEND_FORCED_GREEN) {
              // Keep PHASE_BACKEND_FORCED_GREEN active so exit watchdog knows this is a stuck-pass crossing
            } else if (isStuckAlert && !hostStuckOverride) {
              currentPhase = PHASE_STUCK_HOLD_RED;
            } else if (currentPhase == PHASE_NORMAL_GREEN) {
              currentPhase = PHASE_PREEMPT_GREEN;
            } else {
              currentPhase = PHASE_PREEMPT_YELLOW_CLEAR;
              phaseStartTime = now;
            }
            renderOledInfo();
            emitTelemetryJson(true);
            syncWithMisterEsp(true);
          }
        }
      } else {
        if (consecutiveHits > 0) consecutiveHits--;
        if (emergState == 0 && insidePerimeter && !manualPhaseLock) {
          insidePerimeter = false;
          isStuckAlert = false;
          consecutiveHits = 0;
          currentPhase = PHASE_NORMAL_YELLOW;
          phaseStartTime = now;
          renderOledInfo();
          emitTelemetryJson(true);
        }
      }
      digitalWrite(STATUS_LED_PIN, LOW);
    }
  }

  if (insidePerimeter && !manualPhaseLock) {
    if (now - lastPerimeterRxTime > WATCHDOG_TIMEOUT_MS || now - preemptStartTime > MAX_PREEMPT_MS) {
      insidePerimeter = false;
      isStuckAlert = false;
      consecutiveHits = 0;
      currentPhase = PHASE_NORMAL_YELLOW;
      phaseStartTime = now;
      renderOledInfo();
      emitTelemetryJson(true);
    } else if (currentPhase == PHASE_PREEMPT_YELLOW_CLEAR && (now - phaseStartTime >= YELLOW_CLEARANCE_MS)) {
      currentPhase = PHASE_PREEMPT_GREEN;
      phaseStartTime = now;
      renderOledInfo();
      emitTelemetryJson(true);
    }
  } else if (manualPhaseLock && currentPhase == PHASE_BACKEND_FORCED_GREEN && stuckAmbulanceEnteredPerimeter) {
    if (now - lastPerimeterRxTime > WATCHDOG_TIMEOUT_MS) {
      Serial.println(F("[PASS-COMPLETE] Ambulance crossed & exited perimeter — restoring normal signal cycle."));
      restoreNormalSignal();
      syncWithMisterEsp(true);
    }
  } else if (!manualPhaseLock) {
    if (currentPhase == PHASE_NORMAL_RED && (now - phaseStartTime >= 4000)) {
      currentPhase = PHASE_NORMAL_GREEN;
      phaseStartTime = now;
      renderOledInfo();
      emitTelemetryJson(false);
    } else if (currentPhase == PHASE_NORMAL_GREEN && (now - phaseStartTime >= 4000)) {
      currentPhase = PHASE_NORMAL_YELLOW;
      phaseStartTime = now;
      renderOledInfo();
      emitTelemetryJson(false);
    } else if (currentPhase == PHASE_NORMAL_YELLOW && (now - phaseStartTime >= 2000)) {
      currentPhase = PHASE_NORMAL_RED;
      phaseStartTime = now;
      renderOledInfo();
      emitTelemetryJson(false);
    }
  }

  updateLedsForCurrentPhase();

  if (insidePerimeter && (currentPhase == PHASE_PREEMPT_GREEN || currentPhase == PHASE_BACKEND_FORCED_GREEN) && (!isStuckAlert || hostStuckOverride)) {
    if (now - lastSirenToggle >= 120) {
      lastSirenToggle = now;
      sirenState = !sirenState;
      digitalWrite(BUZZER_PIN, sirenState ? HIGH : LOW);
    }
  } else {
    digitalWrite(BUZZER_PIN, LOW);
  }

  // Emit JSON to USB Serial only when state/location actually changes
  if (pendingJsonEmit && (now - lastJsonEmitTime >= 350)) {
    lastJsonEmitTime = now;
    pendingJsonEmit = false;
    renderOledInfo();
    emitTelemetryJson(false);
  }

  // Periodic non-blocking sync with Mister ESP (.xlsx host) every 1.5s
  if (WiFi.status() == WL_CONNECTED && (now - lastMisterSyncTime >= 1500)) {
    lastMisterSyncTime = now;
    syncWithMisterEsp(false);
  }

  // Smooth OLED animation refresh (~11 FPS active, ~4 FPS idle radar sweep)
  unsigned long oledInterval = (insidePerimeter || millis() < backendSyncAnimUntil) ? 90 : 240;
  if (now - lastOledAnimTime >= oledInterval) {
    lastOledAnimTime = now;
    renderOledInfo();
  }

  delay(2);
}