/*
 * ============================================================================
 * Project: THE GREEN CORRIDOR — Signal RSU Firmware (PlatformIO / ESP32 #2)
 * Architecture:
 *   - Hardware AES-128 Decryption (esp_aes / mbedTLS port, cached key schedule)
 *   - Rolling Nonce Anti-Replay + Latched RPD (-64 dBm) Physical Perimeter Gate
 *   - Wi-Fi STA + mDNS (gcor-rsu.local) + NVS Persistence + Phone Failover UI
 *   - Stuck-Pass Crossing Tracker: holds BACKEND_GREEN until ambulance enters
 *     and exits the RF perimeter, then auto-restores normal signal cycle
 * ============================================================================
 */

#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Arduino.h>
#include <HTTPClient.h>
#include <RF24.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>

#include <cstring>

#include "rsu_cli.h"
#include "rsu_config.h"
#include "rsu_crypto.h"
#include "rsu_http.h"
#include "rsu_oled.h"
#include "rsu_phase_fsm.h"
#include "rsu_telemetry.h"
#include "rsu_wifi.h"

namespace {

constexpr size_t kSerialBufferMax = 256;

WebServer server(80);
Adafruit_SSD1306 display(rsu::kScreenWidth, rsu::kScreenHeight, &Wire,
                         rsu::kOledReset);
RF24 radio(rsu::kNrfCePin, rsu::kNrfCsnPin);

rsu::AesDecryptor aesDecryptor(rsu::kAesKey);
rsu::AesEncryptor aesEncryptor(rsu::kAesKey);
rsu::RsuTelemetryStore telemetry;
rsu::PhaseController fsm;
rsu::RsuRuntimeConfig cfg;

bool radioOnline = false;
bool oledReady = false;
bool oledDirty = true;
wl_status_t lastWifiStatus = WL_IDLE_STATUS;

uint32_t lastValidNonce = 0;
uint32_t lastAnyValidRxMs = 0;
uint32_t validPacketCount = 0;
uint32_t droppedReplayCount = 0;
uint32_t localRelayNonce = 80000;
unsigned long lastRelayTxMs = 0;
String lastRelayFrom = "NONE";

unsigned long lastSirenToggle = 0;
unsigned long lastStuckWaitChirpMs = 0;
bool sirenState = false;
bool buzzerActive = false;
unsigned long lastJsonEmitTime = 0;
unsigned long lastOledAnimTime = 0;
unsigned long lastRxWatchdogMs = 0;
unsigned long backendSyncAnimUntil = 0;
unsigned long lastMisterSyncTime = 0;
unsigned long misterBackoffUntil = 0;
bool misterEspOnline = false;
bool mdnsStarted = false;
bool pendingJsonEmit = false;

String serialCmdBuffer;
rsu::TrafficPhase lastLedPhase = static_cast<rsu::TrafficPhase>(0xFF);

void configureRxRadio() {
  radio.setChannel(cfg.rfChannel);
  radio.setDataRate(RF24_1MBPS);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(rsu::EncryptedPerimeterPacket));
  radio.setAutoAck(false);
  radio.setRetries(0, 0);
  radio.setPALevel(RF24_PA_MIN);
  radio.openReadingPipe(1, rsu::kRfPipe);
  radio.flush_rx();
  radio.startListening();
}

void broadcastSignalRelay(uint8_t ttlRemaining) {
  if (!radioOnline || ttlRemaining == 0) {
    return;
  }
  localRelayNonce++;
  const uint32_t relayNonce = 0xA1000000UL | (localRelayNonce & 0x00FFFFFFUL);

  rsu::EncryptedPerimeterPacket pkt{};
  pkt.rolling_nonce = relayNonce;
  aesEncryptor.encryptRelayBlock(pkt.cipher_block, relayNonce, 1);
  pkt.field_id = 10;
  pkt.chunk_idx = ttlRemaining;
  std::strncpy(pkt.text_chunk, telemetry.rsuNodeId, sizeof(pkt.text_chunk) - 1);

  radio.stopListening();
  radio.openWritingPipe(rsu::kRfPipe);
  for (int i = 0; i < 3; i++) {
    radio.flush_tx();
    radio.write(&pkt, sizeof(pkt), true);
    delayMicroseconds(500);
  }
  configureRxRadio();
  lastRelayTxMs = millis();
}

void setTrafficLeds(bool r, bool y, bool g) {
  digitalWrite(rsu::kLedRedPin, r ? HIGH : LOW);
  digitalWrite(rsu::kLedYellowPin, y ? HIGH : LOW);
  digitalWrite(rsu::kLedGreenPin, g ? HIGH : LOW);
}

void updateLedsForCurrentPhase(bool force = false) {
  if (!force && fsm.currentPhase == lastLedPhase) {
    return;
  }
  lastLedPhase = fsm.currentPhase;

  switch (fsm.currentPhase) {
  case rsu::TrafficPhase::NormalRed:
  case rsu::TrafficPhase::StuckHoldRed:
    setTrafficLeds(true, false, false);
    break;
  case rsu::TrafficPhase::NormalYellow:
  case rsu::TrafficPhase::PreemptYellowClear:
    setTrafficLeds(false, true, false);
    break;
  case rsu::TrafficPhase::NormalGreen:
  case rsu::TrafficPhase::PreemptGreen:
  case rsu::TrafficPhase::BackendForcedGreen:
    setTrafficLeds(false, false, true);
    break;
  }
}

void renderOledInfo() {
  oledDirty = false;
  const unsigned long now = millis();
  rsu::OledRenderState st;
  st.oledReady = oledReady;
  st.radioOnline = radioOnline;
  st.wifiConnected = (WiFi.status() == WL_CONNECTED);
  st.insidePerimeter = fsm.insidePerimeter;
  st.lastRpdHigh = fsm.lastRpdHigh;
  st.useRpdPerimeterGate = fsm.useRpdPerimeterGate;
  st.backendTalking = (now < backendSyncAnimUntil);
  st.stuckEntered = fsm.stuckAmbulanceEnteredPerimeter;
  st.currentPhase = fsm.currentPhase;
  st.lastValidNonce = lastValidNonce;
  st.nowMs = static_cast<uint32_t>(now);
  st.brokerMode = telemetry.brokerMode;
  st.wifiSsid = cfg.wifiSsid.c_str();
  st.ambUnitId = telemetry.ambUnitId;
  rsu::renderOledScreen(display, st);
}

String buildStateJsonStr() {
  rsu::syncWifiIpToTelemetry(telemetry);
  char jsonBuf[768];
  const int n = telemetry.formatTelemetryJson(
      jsonBuf, sizeof(jsonBuf), fsm.effectiveStuckAlert(), fsm.lastRpdHigh,
      fsm.insidePerimeter, fsm.currentPhase, lastValidNonce, validPacketCount,
      misterEspOnline, fsm.stuckAmbulanceEnteredPerimeter);
  return (n > 0) ? String(jsonBuf) : String("{}");
}

void emitTelemetryJson(bool force = false) {
  rsu::syncWifiIpToTelemetry(telemetry);
  if (!telemetry.shouldEmitTelemetry(force, fsm.effectiveStuckAlert(),
                                     fsm.lastRpdHigh, fsm.insidePerimeter,
                                     fsm.currentPhase)) {
    return;
  }
  Serial.println(buildStateJsonStr());
}

void playStuckAckBeep();

void syncWithMisterEsp(bool forceImmediate = false) {
  if (WiFi.status() != WL_CONNECTED) {
    misterEspOnline = false;
    return;
  }
  if (!mdnsStarted) {
    mdnsStarted = true;
    rsu::startRsuMdns();
    Serial.println("[RSU-WIFI] Connected to '" + cfg.wifiSsid +
                   "' | [RSU-WIFI-IP] http://" + WiFi.localIP().toString());
  }
  const unsigned long now = millis();
  if (!forceImmediate && now < misterBackoffUntil) {
    return;
  }

  const String baseUrl = rsu::getEffectiveMisterUrl(cfg);
  HTTPClient http;
  http.setTimeout(500);
  const String url = baseUrl + "/api/rsu/sync";

  if (http.begin(url)) {
    http.addHeader("Content-Type", "application/json");
    const int code = http.POST(buildStateJsonStr());
    if (code > 0) {
      misterEspOnline = true;
      misterBackoffUntil = 0;
      backendSyncAnimUntil = now + 900;
      const String resp = http.getString();

      if ((resp.indexOf("\"force_green\":true") >= 0 ||
           resp.indexOf("BACKEND_GREEN") >= 0) &&
          fsm.currentPhase != rsu::TrafficPhase::BackendForcedGreen &&
          fsm.isCooldownExpired(static_cast<uint32_t>(now))) {
        fsm.triggerBackendGreen(now, true);
        updateLedsForCurrentPhase(true);
        renderOledInfo();
        playStuckAckBeep();
        emitTelemetryJson(true);
        broadcastSignalRelay(2);
        Serial.println(
            F("[SIGNAL-GREEN] Verified override active (MISTER_ESP_HOST)"));
      } else if ((resp.indexOf("\"restore_auto\":true") >= 0 ||
                  resp.indexOf("PHASE_AUTO") >= 0) &&
                 fsm.manualPhaseLock &&
                 fsm.currentPhase != rsu::TrafficPhase::BackendForcedGreen) {
        // RSU owns the distant-Stuck enter+exit lifecycle; never let Mister ESP cancel BACKEND_GREEN mid-pass
        fsm.restoreAuto(now, true);
        updateLedsForCurrentPhase(true);
        renderOledInfo();
        emitTelemetryJson(true);
        Serial.println(
            F("[RSU] Restored Autonomous RF & Cyclic Mode (MISTER_ESP)"));
      }
    } else {
      misterEspOnline = false;
      misterBackoffUntil = now + 4000;
    }
    http.end();
  }
}

void playStuckAckBeep() {
  lastStuckWaitChirpMs = millis();
  // 3 distinct confirmation beeps so operator hears RSU received the stuck
  // request
  for (int i = 0; i < 3; i++) {
    digitalWrite(rsu::kBuzzerPin, HIGH);
    delay(95);
    digitalWrite(rsu::kBuzzerPin, LOW);
    if (i < 2) {
      delay(70);
    }
  }
  buzzerActive = false;
}

void emitStuckResolvedJson() {
  char rsuCopy[24];
  char ambCopy[32];
  std::strncpy(rsuCopy, telemetry.rsuNodeId, sizeof(rsuCopy) - 1);
  rsuCopy[sizeof(rsuCopy) - 1] = '\0';
  std::strncpy(ambCopy, telemetry.ambUnitId, sizeof(ambCopy) - 1);
  ambCopy[sizeof(ambCopy) - 1] = '\0';
  rsu::sanitizeJsonStr(rsuCopy, sizeof(rsuCopy));
  rsu::sanitizeJsonStr(ambCopy, sizeof(ambCopy));
  Serial.printf("{\"type\":\"STUCK_RESOLVED\",\"rsu_id\":\"%s\",\"ambulance_"
                "id\":\"%s\",\"is_stuck\":false,\"phase\":\"NORMAL_RED\"}\n",
                rsuCopy, ambCopy);
}

rsu::RsuCliDeps makeCliDeps() {
  rsu::RsuCliDeps deps;
  deps.nowMs = []() -> uint32_t { return millis(); };
  deps.isRadioOnline = []() -> bool { return radioOnline; };
  deps.isOledReady = []() -> bool { return oledReady; };
  deps.isMisterOnline = []() -> bool { return misterEspOnline; };
  deps.lastValidNonce = []() -> uint32_t { return lastValidNonce; };
  deps.validPacketCount = []() -> uint32_t { return validPacketCount; };
  deps.updateLeds = []() { updateLedsForCurrentPhase(true); };
  deps.renderOled = []() { renderOledInfo(); };
  deps.emitJson = []() { emitTelemetryJson(true); };
  deps.emitStuckResolved = []() { emitStuckResolvedJson(); };
  deps.onStuckAckBeep = []() { playStuckAckBeep(); };
  deps.broadcastRelay = [](uint8_t ttl) { broadcastSignalRelay(ttl); };
  deps.runHardwareTest = []() -> std::string {
    setTrafficLeds(true, false, false);
    delay(200);
    setTrafficLeds(false, true, false);
    delay(200);
    setTrafficLeds(false, false, true);
    delay(200);
    updateLedsForCurrentPhase(true);
    digitalWrite(rsu::kBuzzerPin, HIGH);
    delay(100);
    digitalWrite(rsu::kBuzzerPin, LOW);
    radioOnline = radio.isChipConnected();
    if (radioOnline) {
      configureRxRadio();
    }
    oledDirty = true;
    renderOledInfo();
    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  "[TEST ALL] LEDs:PASS | OLED:%s | Buzzer:PASS | nRF24:%s",
                  oledReady ? "PASS" : "FAIL", radioOnline ? "PASS" : "FAIL");
    return std::string(buf);
  };
  deps.runLedSweep = []() {
    setTrafficLeds(true, false, false);
    delay(250);
    setTrafficLeds(false, true, false);
    delay(250);
    setTrafficLeds(false, false, true);
    delay(250);
    updateLedsForCurrentPhase(true);
  };
  deps.runBuzzerTest = []() {
    digitalWrite(rsu::kBuzzerPin, HIGH);
    delay(150);
    digitalWrite(rsu::kBuzzerPin, LOW);
  };
  deps.saveConfig = []() -> std::string {
    rsu::saveConfigToNvs(cfg, telemetry);
    return "OK: RSU Config saved to NVS Flash";
  };
  deps.wifiConnect = []() -> std::string {
    return rsu::connectToConfiguredWifi(
               cfg, telemetry, []() { server.handleClient(); },
               []() { syncWithMisterEsp(true); })
        .c_str();
  };
  deps.wifiMister = []() -> std::string {
    cfg.wifiSsid = ".xlsx";
    cfg.wifiPass = "welcomee";
    cfg.misterHostUrl = "http://192.168.4.1";
    rsu::saveConfigToNvs(cfg, telemetry);
    return rsu::connectToConfiguredWifi(
               cfg, telemetry, []() { server.handleClient(); },
               []() { syncWithMisterEsp(true); })
        .c_str();
  };
  deps.wifiScan = []() -> std::string {
    return rsu::scanWifiNetworksJson().c_str();
  };
  deps.wifiStatus = []() -> std::string {
    rsu::syncWifiIpToTelemetry(telemetry);
    if (WiFi.status() == WL_CONNECTED) {
      const String ipUrl = "http://" + WiFi.localIP().toString();
      return ("[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] " +
              ipUrl + " | Mister ESP: " + rsu::getEffectiveMisterUrl(cfg) +
              (misterEspOnline ? " (ONLINE)" : " (WAITING)"))
          .c_str();
    }
    return ("[WIFI] Disconnected (Configured SSID: '" + cfg.wifiSsid + "')")
        .c_str();
  };
  deps.setWifiSsid = [](const std::string &ssid) -> std::string {
    cfg.wifiSsid = ssid.c_str();
    return ("OK: wifiSsid=" + cfg.wifiSsid).c_str();
  };
  deps.setWifiPass = [](const std::string &pass) -> std::string {
    cfg.wifiPass = pass.c_str();
    return "OK: wifiPass updated";
  };
  deps.setMisterUrl = [](const std::string &url) -> std::string {
    cfg.misterHostUrl = url.c_str();
    misterBackoffUntil = 0;
    return ("OK: misterHostUrl=" + cfg.misterHostUrl).c_str();
  };
  deps.setRfChannel = [](uint8_t ch) -> std::string {
    cfg.rfChannel = ch;
    if (radioOnline) {
      configureRxRadio();
    }
    return ("OK: ch=" + String(cfg.rfChannel)).c_str();
  };
  return deps;
}

rsu::RsuCli rsuShell(telemetry, fsm, makeCliDeps());

rsu::RsuHttpDeps httpDeps{
    server,
    telemetry,
    fsm,
    rsuShell,
    cfg,
    lastValidNonce,
    validPacketCount,
    backendSyncAnimUntil,
    []() { updateLedsForCurrentPhase(true); },
    []() { renderOledInfo(); },
    [](bool force) { emitTelemetryJson(force); },
    [](uint8_t ttl) { broadcastSignalRelay(ttl); },
    []() { playStuckAckBeep(); },
    [](bool forceImmediate) { syncWithMisterEsp(forceImmediate); }};

} // namespace

void setup() {
  pinMode(rsu::kLedRedPin, OUTPUT);
  pinMode(rsu::kLedYellowPin, OUTPUT);
  pinMode(rsu::kLedGreenPin, OUTPUT);
  pinMode(rsu::kBuzzerPin, OUTPUT);
  pinMode(rsu::kStatusLedPin, OUTPUT);

  updateLedsForCurrentPhase(true);
  digitalWrite(rsu::kBuzzerPin, LOW);
  digitalWrite(rsu::kStatusLedPin, LOW);

  Serial.begin(115200);
  delay(80);

  rsu::loadConfigFromNvs(cfg, telemetry);

  // Start Wi-Fi STA connection asynchronously (0ms blocking wait!)
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_17dBm);
  WiFi.setAutoReconnect(true);
  if (cfg.wifiSsid.length() > 0) {
    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());
  }
  lastWifiStatus = WiFi.status();
  rsu::syncWifiIpToTelemetry(telemetry);

  Wire.begin(rsu::kOledSdaPin, rsu::kOledSclPin);
  Wire.setClock(400000);
  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C) ||
      display.begin(SSD1306_SWITCHCAPVCC, 0x3D)) {
    oledReady = true;
  }

  SPI.begin(rsu::kSpiSckPin, rsu::kSpiMisoPin, rsu::kSpiMosiPin);
  SPI.setFrequency(rsu::kSpiFrequencyHz);
  pinMode(rsu::kNrfCsnPin, OUTPUT);
  digitalWrite(rsu::kNrfCsnPin, HIGH);
  pinMode(rsu::kNrfCePin, OUTPUT);
  digitalWrite(rsu::kNrfCePin, LOW);

  for (int i = 0; i < 3; i++) {
    if (radio.begin() && radio.isChipConnected()) {
      radioOnline = true;
      break;
    }
    delay(40);
  }

  if (radioOnline) {
    configureRxRadio();
  }

  rsu::registerRsuHttpRoutes(httpDeps);
  server.begin();

  rsu::playOpeningBootAnimation(display, oledReady, radioOnline,
                                WiFi.status() == WL_CONNECTED,
                                telemetry.rsuNodeId, cfg.wifiSsid.c_str(),
                                rsu::kBuzzerPin, setTrafficLeds);
  updateLedsForCurrentPhase(true);
  Serial.printf(
      "[RSU-READY] OLED:%s | nRF24:%s | WiFi-Target:'%s' (connecting in bg)\n",
      oledReady ? "PASS" : "FAIL", radioOnline ? "PASS" : "FAIL",
      cfg.wifiSsid.c_str());
  fsm.phaseStartTime = millis();
  renderOledInfo();
  emitTelemetryJson(true);
}

void loop() {
  server.handleClient();
  const unsigned long now = millis();

  const wl_status_t curWifiStatus = WiFi.status();
  if (curWifiStatus != lastWifiStatus) {
    lastWifiStatus = curWifiStatus;
    rsu::syncWifiIpToTelemetry(telemetry);
    if (curWifiStatus == WL_CONNECTED) {
      rsu::startRsuMdns();
    }
    pendingJsonEmit = true;
  }

  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\n' || c == '\r') {
      if (serialCmdBuffer.length() > 0) {
        const std::string reply = rsuShell.execute(serialCmdBuffer.c_str());
        if (!reply.empty()) {
          Serial.println(reply.c_str());
          Serial.flush();
        }
        serialCmdBuffer = "";
      }
    } else if (serialCmdBuffer.length() < kSerialBufferMax) {
      serialCmdBuffer += c;
    }
  }

  // Periodic RF RX health watchdog: ensures nRF24 stays connected
  if (now - lastRxWatchdogMs >= rsu::kRxWatchdogMs) {
    lastRxWatchdogMs = now;
    if (!radio.isChipConnected()) {
      if (radio.begin() && radio.isChipConnected()) {
        radioOnline = true;
        configureRxRadio();
      } else {
        radioOnline = false;
      }
    } else if (!radioOnline) {
      radioOnline = true;
      configureRxRadio();
    }
  }

  if (radioOnline) {
    uint8_t pipeNum = 0;
    while (radio.available(&pipeNum)) {
      const bool rpdBit = radio.testRPD();
      rsu::EncryptedPerimeterPacket pkt{};
      radio.read(&pkt, sizeof(pkt));

      // Handle incoming relay green-wave from NRSU1 / NRSU2
      if (pkt.field_id == 10) {
        uint8_t relayEmerg = 0;
        uint8_t senderType = 0;
        if (!aesDecryptor.decryptAndVerifyRelay(pkt, relayEmerg, senderType) ||
            relayEmerg == 0) {
          continue;
        }
        char fromBuf[11];
        std::memcpy(fromBuf, pkt.text_chunk, 10);
        fromBuf[10] = '\0';
        rsu::trimInPlace(fromBuf);
        if (fromBuf[0] != '\0' &&
            std::strcmp(fromBuf, telemetry.rsuNodeId) != 0) {
          if (fsm.onRelayReceived(now)) {
            lastRelayFrom = fromBuf;
            updateLedsForCurrentPhase();
            renderOledInfo();
            emitTelemetryJson(true);
            Serial.println(String("[RELAY-RX] Upstream signal ") + fromBuf +
                           " relayed green wave to " + telemetry.rsuNodeId);
          }
        }
        continue;
      }

      uint8_t emergState = 0;
      if (!aesDecryptor.decryptAndVerify(pkt, lastValidNonce, lastAnyValidRxMs,
                                         now, droppedReplayCount, emergState)) {
        continue;
      }

      validPacketCount++;
      digitalWrite(rsu::kStatusLedPin, HIGH);

      if (telemetry.reassembleField(pkt.field_id, pkt.chunk_idx,
                                    pkt.text_chunk) == 9) {
        Serial.printf("[PONG] RF PING RECEIVED from Ambulance OBU! (Nonce #%lu "
                      "| RPD=%d)\n",
                      static_cast<unsigned long>(lastValidNonce),
                      rpdBit ? 1 : 0);
      }

      pendingJsonEmit = true;
      oledDirty = true;

      const bool prevInside = fsm.insidePerimeter;
      const bool prevEntered = fsm.stuckAmbulanceEnteredPerimeter;
      const rsu::PhaseUpdateResult res =
          fsm.onPacketVerified(emergState, rpdBit, now);
      if (!prevInside && fsm.insidePerimeter) {
        broadcastSignalRelay(2);
        syncWithMisterEsp(true);
      } else if (fsm.insidePerimeter && (now - lastRelayTxMs >= 1500)) {
        broadcastSignalRelay(2);
      }
      if (!prevEntered && fsm.stuckAmbulanceEnteredPerimeter) {
        fsm.insidePerimeter = true;
        Serial.println(F("[PASS-TRACK] Stuck-approved ambulance entered RF "
                         "perimeter — holding GREEN until exit..."));
        renderOledInfo();
        emitTelemetryJson(true);
        syncWithMisterEsp(true);
      }
      if (res.phaseChanged || res.emitJsonNow) {
        updateLedsForCurrentPhase();
        renderOledInfo();
        emitTelemetryJson(true);
        lastJsonEmitTime = now;
        pendingJsonEmit = false;
      }

      digitalWrite(rsu::kStatusLedPin, LOW);
    }
  }

  const rsu::TrafficPhase prevPhaseBeforeTick = fsm.currentPhase;
  const bool prevEnteredBeforeTick = fsm.stuckAmbulanceEnteredPerimeter;
  const rsu::PhaseUpdateResult tickRes = fsm.tick(now);
  if (prevPhaseBeforeTick == rsu::TrafficPhase::BackendForcedGreen &&
      fsm.currentPhase != rsu::TrafficPhase::BackendForcedGreen) {
    if (prevEnteredBeforeTick && !fsm.stuckAmbulanceEnteredPerimeter) {
      Serial.println(F("[PASS-COMPLETE] Ambulance crossed & exited perimeter — "
                       "restoring normal signal cycle."));
      syncWithMisterEsp(true);
    } else {
      Serial.println(F("[PASS-TIMEOUT] Stuck override timeout reached — "
                       "restoring normal signal cycle."));
    }
    emitStuckResolvedJson();
  }
  if (tickRes.phaseChanged) {
    oledDirty = true;
    updateLedsForCurrentPhase();
    renderOledInfo();
    emitTelemetryJson(tickRes.emitJsonNow);
    lastJsonEmitTime = now;
    pendingJsonEmit = false;
  } else if (tickRes.emitJsonNow) {
    updateLedsForCurrentPhase();
    renderOledInfo();
    emitTelemetryJson(true);
    lastJsonEmitTime = now;
    pendingJsonEmit = false;
  }

  updateLedsForCurrentPhase();

  if (fsm.shouldSoundSiren()) {
    if (now - lastSirenToggle >= 120) {
      lastSirenToggle = now;
      sirenState = !sirenState;
      buzzerActive = sirenState;
      digitalWrite(rsu::kBuzzerPin, sirenState ? HIGH : LOW);
    }
  } else if (fsm.currentPhase == rsu::TrafficPhase::BackendForcedGreen &&
             !fsm.insidePerimeter) {
    const unsigned long elapsedSinceChirp = now - lastStuckWaitChirpMs;
    if (elapsedSinceChirp >= 2500) {
      lastStuckWaitChirpMs = now;
      buzzerActive = true;
      digitalWrite(rsu::kBuzzerPin, HIGH);
    } else if (buzzerActive && elapsedSinceChirp >= 90) {
      buzzerActive = false;
      digitalWrite(rsu::kBuzzerPin, LOW);
    }
  } else if (buzzerActive || sirenState) {
    sirenState = false;
    buzzerActive = false;
    digitalWrite(rsu::kBuzzerPin, LOW);
  }

  // Emit JSON only when state/location actually changes (no periodic spamming)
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

  // Smooth OLED animation refresh (~11 FPS during active detection/sync, ~4 FPS
  // idle radar sweep)
  const unsigned long oledInterval =
      (fsm.insidePerimeter || now < backendSyncAnimUntil) ? 90 : 240;
  if (oledDirty || (now - lastOledAnimTime >= oledInterval)) {
    lastOledAnimTime = now;
    renderOledInfo();
  }

  delay(2);
}
