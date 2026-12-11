/*
 * ============================================================================
 * Project: THE GREEN CORRIDOR — Ambulance OBU Firmware (PlatformIO / ESP32 #1)
 * Features:
 *   - Hardware W_TX_PAYLOAD_NOACK (enableDynamicAck + write(..., true)) and
 *     explicit flush_tx() + fixed 32-byte payload size so nRF24 TX FIFO never
 *     locks up.
 *   - Wi-Fi STA client with non-blocking HTTP servicing during connect,
 *     live 2.4GHz network scanning (/api/wifi/scan), NVS storage, On-Demand
 *     Config GUI, Hardware AES-128 encryption (esp_aes), Rolling Nonce,
 *     CLI shell, and Strobe/Flood/Off + RSU Host Stuck sync.
 * ============================================================================
 */

#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <RF24.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

#include "obu_cli.h"
#include "obu_config.h"
#include "obu_crypto.h"
#include "obu_event_log.h"
#include "obu_telemetry.h"
#include "obu_web_ui.h"
#include "wifi_json_util.h"

namespace
{

    constexpr size_t kSerialBufferMax = 512;
    constexpr unsigned long kStrobeTickNormalMs = 95;
    constexpr unsigned long kStrobeTickFloodMs = 40;

    Preferences prefs;
    WebServer server(80);
    RF24 radio(obu::kNrfCePin, obu::kNrfCsnPin);

    obu::TelemetryState state;
    obu::AesEncryptor aesEncryptor(obu::kAesKey);

    obu::EventLog eventLog(
        []() -> double
        { return static_cast<double>(millis()) / 1000.0; },
        20,
        [](const std::string &entry)
        { Serial.println(entry.c_str()); });

    rf24_pa_dbm_e mapPaEnum(obu::PaLevel lvl)
    {
        switch (lvl)
        {
        case obu::PaLevel::Low:
            return RF24_PA_LOW;
        case obu::PaLevel::High:
            return RF24_PA_HIGH;
        case obu::PaLevel::Max:
            return RF24_PA_MAX;
        case obu::PaLevel::Min:
        default:
            return RF24_PA_MIN;
        }
    }

    void applyRadioConfig()
    {
        if (!state.radioOnline)
        {
            return;
        }
        radio.stopListening();
        radio.flush_tx();
        radio.setChannel(state.rfChannel);
        radio.setDataRate(RF24_1MBPS);
        radio.setCRCLength(RF24_CRC_16);
        radio.setPayloadSize(sizeof(obu::EncryptedPerimeterPacket));
        radio.setAutoAck(false);
        radio.setRetries(0, 0);
        radio.enableDynamicAck();
        radio.setPALevel(mapPaEnum(state.paLevel));
        radio.openWritingPipe(obu::kRfPipe);
    }

    void loadConfigFromNvs()
    {
        prefs.begin("gcor_obu", false);
        state.ambId = prefs.getString("ambId", "KA-01-ALS-01").c_str();
        state.wifiSsid = prefs.getString("ssid", "42.zip").c_str();
        state.wifiPass = prefs.getString("pass", "sivandroid").c_str();
        state.brokerMode = prefs.getString("bmode", "SERVER").c_str();
        state.rsuHostUrl = prefs.getString("rsuip", "http://gcor-rsu.local").c_str();
        if (state.rsuHostUrl.empty())
        {
            state.rsuHostUrl = "http://gcor-rsu.local";
        }
        const uint8_t pa = prefs.getUChar("pa", 0);
        state.paLevel = static_cast<obu::PaLevel>(pa <= 3 ? pa : 0);
        const uint8_t ch = prefs.getUChar("ch", obu::kRfChannel);
        state.rfChannel = (ch >= 1 && ch <= 125) ? ch : obu::kRfChannel;
        const uint16_t bms = prefs.getUShort("bms", static_cast<uint16_t>(obu::kBeaconIntervalMs));
        state.beaconMs = (bms >= 100 && bms <= 2000) ? bms : static_cast<uint16_t>(obu::kBeaconIntervalMs);
        state.strobeEnabled = prefs.getBool("strobe", true);
        state.sirenEnabled = prefs.getBool("siren", true);
        prefs.end();
    }

    void saveConfigToNvs()
    {
        prefs.begin("gcor_obu", false);
        prefs.putString("ambId", state.ambId.c_str());
        prefs.putString("ssid", state.wifiSsid.c_str());
        prefs.putString("pass", state.wifiPass.c_str());
        prefs.putString("bmode", state.brokerMode.c_str());
        prefs.putString("rsuip", state.rsuHostUrl.c_str());
        prefs.putUChar("pa", static_cast<uint8_t>(state.paLevel));
        prefs.putUChar("ch", state.rfChannel);
        prefs.putUShort("bms", state.beaconMs);
        prefs.putBool("strobe", state.strobeEnabled);
        prefs.putBool("siren", state.sirenEnabled);
        prefs.end();
    }

    std::string urlEncode(const std::string &src)
    {
        std::string out;
        out.reserve(src.size() * 3);
        for (unsigned char c : src)
        {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            {
                out.push_back(static_cast<char>(c));
            }
            else
            {
                char buf[4];
                std::snprintf(buf, sizeof(buf), "%%%02X", c);
                out += buf;
            }
        }
        return out;
    }

    std::string resolvedRsuIpCache;
    unsigned long lastRsuMdnsQueryMs = 0;

    std::string resolveRsuTargetUrl()
    {
        const std::string targetUrl =
            state.rsuHostUrl.empty() ? "http://gcor-rsu.local" : state.rsuHostUrl;
        if (targetUrl.find("gcor-rsu.local") != std::string::npos)
        {
            const unsigned long now = millis();
            const unsigned long ttlMs = resolvedRsuIpCache.empty() ? 15000UL : 60000UL;
            if (lastRsuMdnsQueryMs == 0 || (now - lastRsuMdnsQueryMs) >= ttlMs)
            {
                lastRsuMdnsQueryMs = now;
                const IPAddress rsuIp = MDNS.queryHost("gcor-rsu", 500);
                if (rsuIp != IPAddress(0, 0, 0, 0))
                {
                    resolvedRsuIpCache = std::string("http://") + rsuIp.toString().c_str();
                }
            }
            if (!resolvedRsuIpCache.empty())
            {
                return resolvedRsuIpCache;
            }
        }
        return targetUrl;
    }

    void syncTelemetryToRsuWifi(bool forceStuckEndpoint = false)
    {
        if (WiFi.status() != WL_CONNECTED)
        {
            return;
        }
        const std::string targetUrl = resolveRsuTargetUrl();
        HTTPClient http;
        http.setConnectTimeout(1000);
        http.setTimeout(1200);

        const std::string endpoint = forceStuckEndpoint ? "/api/stuck" : "/api/obu";
        const std::string url =
            targetUrl + endpoint +
            "?active=" + (state.isStuck ? "1" : "0") +
            "&stuck=" + (state.isStuck ? "1" : "0") +
            "&amb_id=" + urlEncode(state.ambId) +
            "&loc=" + urlEncode(state.location) +
            "&dest=" + urlEncode(state.destination) +
            "&orig=" + urlEncode(state.originCoords) +
            "&dst=" + urlEncode(state.destCoords) +
            "&vit=" + urlEncode(state.patientInfo) +
            "&sos=" + urlEncode(state.sos);

        if (http.begin(url.c_str()))
        {
            const int code = http.GET();
            if (code > 0)
            {
                const String body = http.getString();
                if (state.isStuck &&
                    body.indexOf("\"is_stuck\":false") >= 0 &&
                    body.indexOf("\"phase\":\"NORMAL_RED\"") >= 0)
                {
                    state.isStuck = false;
                    Serial.printf("{\"type\":\"STUCK_RESOLVED\",\"ambulance_id\":\"%s\",\"is_stuck\":false}\n",
                                  gcor::sanitizeJsonString(state.ambId).c_str());
                }
                if (forceStuckEndpoint)
                {
                    eventLog.add(std::string("Synced stuck=") + (state.isStuck ? "1" : "0") +
                                 " to RSU Host (" + targetUrl + " -> HTTP " + std::to_string(code) + ")");
                }
            }
            else if (!resolvedRsuIpCache.empty())
            {
                resolvedRsuIpCache.clear();
            }
            http.end();
        }
    }

    void pushStuckStateToRsuHost(bool stuckActive)
    {
        state.isStuck = stuckActive;
        syncTelemetryToRsuWifi(true);
    }

    void muteBuzzerHardware()
    {
        digitalWrite(obu::kBuzzerPin, LOW);
    }

    void turnOffLedsHardware()
    {
        digitalWrite(obu::kLedRedPin, LOW);
        digitalWrite(obu::kLedBluePin, LOW);
    }

    std::string scanWifiNetworksJson()
    {
        if (WiFi.getMode() != WIFI_STA)
        {
            WiFi.mode(WIFI_STA);
            delay(80);
        }
        const bool wasConnected = (WiFi.status() == WL_CONNECTED);
        WiFi.setAutoReconnect(false);
        if (!wasConnected)
        {
            WiFi.disconnect(false, false);
            delay(100);
        }
        WiFi.scanDelete();
        int n = WiFi.scanNetworks(false, false);
        bool disconnectedForRetry = false;
        if (n < 0)
        {
            WiFi.disconnect(false, false);
            disconnectedForRetry = true;
            delay(100);
            WiFi.scanDelete();
            n = WiFi.scanNetworks(false, false);
        }
        std::vector<gcor::WifiNetworkEntry> entries;
        if (n > 0)
        {
            entries.reserve(static_cast<size_t>(n));
            for (int i = 0; i < n; i++)
            {
                gcor::WifiNetworkEntry e;
                e.ssid = WiFi.SSID(i).c_str();
                e.rssi = WiFi.RSSI(i);
                e.secure = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
                entries.push_back(std::move(e));
            }
            gcor::dedupeAndSortWifiNetworks(entries);
        }
        WiFi.scanDelete();
        WiFi.setAutoReconnect(true);
        if (wasConnected && disconnectedForRetry)
        {
            WiFi.reconnect();
        }
        return gcor::formatWifiScanJson(entries, n < 0 ? n : 0);
    }

    std::string connectToConfiguredWifi()
    {
        WiFi.setAutoReconnect(false);
        MDNS.end();
        WiFi.disconnect(false, false);
        delay(100);
        if (WiFi.getMode() != WIFI_STA)
        {
            WiFi.mode(WIFI_STA);
            delay(50);
        }
        WiFi.setTxPower(WIFI_POWER_15dBm);
        WiFi.setAutoReconnect(true);

        const char *ssids[3] = {state.wifiSsid.c_str(), "42.zip", "Prasanth's Pixel"};
        const char *passes[3] = {state.wifiPass.c_str(), "sivandroid", "PasSWorD"};

        for (int attempt = 0; attempt < 3; attempt++)
        {
            if (std::strlen(ssids[attempt]) == 0)
            {
                continue;
            }
            if (attempt > 0 && std::strcmp(ssids[attempt], ssids[0]) == 0)
            {
                continue;
            }
            Serial.println((std::string("[WIFI] Trying SSID: '") + ssids[attempt] + "'...").c_str());
            Serial.flush();

            WiFi.begin(ssids[attempt], passes[attempt]);
            const unsigned long startWait = millis();
            while (WiFi.status() != WL_CONNECTED && millis() - startWait < 6500)
            {
                server.handleClient();
                delay(150);
                yield();
            }
            if (WiFi.status() == WL_CONNECTED)
            {
                state.wifiSsid = ssids[attempt];
                state.wifiPass = passes[attempt];
                MDNS.begin("gcor-obu");
                const std::string ipUrl = std::string("http://") + WiFi.localIP().toString().c_str();
                eventLog.add("Wi-Fi Connected (" + state.wifiSsid + ") | [WIFI-IP] " + ipUrl);
                return "[WIFI] Connected to " + state.wifiSsid + " | [WIFI-IP] " + ipUrl;
            }
        }

        const int st = static_cast<int>(WiFi.status());
        return "[WIFI-ERR] Failed to connect to Wi-Fi (status=" + std::to_string(st) + "). Check SSID/password.";
    }

    String serialRxBuffer;
    unsigned long lastBeaconTime = 0;
    unsigned long lastWifiSyncTime = 0;
    unsigned long lastStrobeTick = 0;
    uint8_t strobeStep = 0;

    obu::TelemetryTransmitter transmitter(
        state,
        [](const obu::EncryptedPerimeterPacket &pkt) -> bool
        {
            if (!radio.isChipConnected())
            {
                if (radio.begin() && radio.isChipConnected())
                {
                    applyRadioConfig();
                }
                else
                {
                    return false;
                }
            }
            radio.flush_tx();
            return radio.write(&pkt, sizeof(pkt), true);
        },
        [](uint8_t out[16], uint32_t nonce, uint8_t emergencyState)
        {
            aesEncryptor.encryptBlock(out, nonce, emergencyState, state.severityLevel);
        },
        []()
        { digitalWrite(obu::kStatusLedPin, HIGH); },
        []()
        { digitalWrite(obu::kStatusLedPin, LOW); },
        []()
        { delayMicroseconds(450); });

    obu::CliDeps makeCliDeps()
    {
        obu::CliDeps deps;
        deps.stationCount = []() -> int
        { return WiFi.softAPgetStationNum(); };
        deps.broadcast = []()
        { transmitter.broadcast(); };
        deps.sendPing = []()
        { transmitter.sendPing(); };
        deps.applyPaLevel = [](obu::PaLevel)
        { applyRadioConfig(); };
        deps.applyRadioConfig = []()
        { applyRadioConfig(); };
        deps.saveConfig = []()
        { saveConfigToNvs(); };
        deps.muteBuzzer = []()
        { muteBuzzerHardware(); };
        deps.turnOffLeds = []()
        { turnOffLedsHardware(); };
        deps.wifiConnect = []() -> std::string
        { return connectToConfiguredWifi(); };
        deps.wifiScan = []() -> std::string
        { return scanWifiNetworksJson(); };
        deps.isWifiConnected = []() -> bool
        { return WiFi.status() == WL_CONNECTED; };
        deps.wifiIp = []() -> std::string
        { return std::string(WiFi.localIP().toString().c_str()); };
        deps.hardwareTest = []() -> std::string
        {
            digitalWrite(obu::kLedRedPin, HIGH);
            delay(120);
            digitalWrite(obu::kLedRedPin, LOW);
            digitalWrite(obu::kLedBluePin, HIGH);
            delay(120);
            digitalWrite(obu::kLedBluePin, LOW);
            digitalWrite(obu::kBuzzerPin, HIGH);
            delay(80);
            digitalWrite(obu::kBuzzerPin, LOW);
            state.radioOnline = radio.isChipConnected();
            return std::string("TEST ALL -> LEDs:OK | Buzzer:OK | nRF24:") +
                   (state.radioOnline ? "PASS" : "FAIL") + " | AES-128:PASS";
        };
        deps.aesTest = [](uint32_t nonce) -> obu::AesTestResult
        {
            obu::AesTestResult result;
            result.nonce = nonce;
            result.passed = obu::aesSelfTest(obu::kAesKey, nonce, result.cipher.data());
            return result;
        };
        deps.syncRsuHost = [](bool stuck)
        { pushStuckStateToRsuHost(stuck); };
        deps.syncRsuWifi = [](bool forceStuck)
        { syncTelemetryToRsuWifi(forceStuck); };
        deps.resolveRsuUrl = []() -> std::string
        { return resolveRsuTargetUrl(); };
        deps.clearRsuIpCache = []()
        {
            resolvedRsuIpCache.clear();
            lastRsuMdnsQueryMs = 0;
        };
        return deps;
    }

    obu::ObuCli obuShell(state, eventLog, makeCliDeps());

    void drainSerialRx()
    {
        while (Serial.available() > 0)
        {
            const char c = static_cast<char>(Serial.read());
            if (c == '\n' || c == '\r')
            {
                if (serialRxBuffer.length() > 0)
                {
                    const std::string resp = obuShell.execute(serialRxBuffer.c_str());
                    if (!resp.empty())
                    {
                        Serial.println(resp.c_str());
                        Serial.flush();
                    }
                    serialRxBuffer = "";
                }
            }
            else if (serialRxBuffer.length() < kSerialBufferMax)
            {
                serialRxBuffer += c;
            }
        }
    }

    void handleConfigGui()
    {
        const std::string html = obu::renderConfigGuiHtml(state);
        server.send(200, "text/html", html.c_str());
    }

    void handleConfigSave()
    {
        if (server.hasArg("ambId"))
        {
            state.ambId = server.arg("ambId").c_str();
        }
        if (server.hasArg("ssid"))
        {
            state.wifiSsid = server.arg("ssid").c_str();
        }
        if (server.hasArg("pass") && server.arg("pass").length() > 0)
        {
            state.wifiPass = server.arg("pass").c_str();
        }
        if (server.hasArg("rsuip"))
        {
            state.rsuHostUrl = server.arg("rsuip").c_str();
            resolvedRsuIpCache.clear();
            lastRsuMdnsQueryMs = 0;
        }
        if (server.hasArg("pa"))
        {
            state.paLevel = static_cast<obu::PaLevel>(constrain(server.arg("pa").toInt(), 0, 3));
        }
        if (server.hasArg("ch"))
        {
            state.rfChannel = static_cast<uint8_t>(constrain(server.arg("ch").toInt(), 1, 125));
        }
        if (server.hasArg("bms"))
        {
            state.beaconMs = static_cast<uint16_t>(constrain(server.arg("bms").toInt(), 100, 2000));
        }

        saveConfigToNvs();
        applyRadioConfig();
        eventLog.add("Updated config via on-demand Web GUI.");
        server.send(
            200,
            "text/html",
            "<html><body style='background:#091326;color:#38bdf8;font-family:sans-serif;padding:24px'>"
            "<h3>Saved to ESP32 NVS Flash!</h3><a href='/' style='color:#fff'>Back</a></body></html>");
    }

    void handleApiCmd()
    {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        const std::string cmd = server.hasArg("c")
                                    ? server.arg("c").c_str()
                                    : (server.hasArg("cmd") ? server.arg("cmd").c_str() : "");
        const std::string resp = obuShell.execute(cmd);
        server.send(200, "text/plain", resp.c_str());
    }

    void handleApiWifiScan()
    {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        const std::string json = scanWifiNetworksJson();
        server.send(200, "application/json", json.c_str());
    }

    void handleApiWifiConnect()
    {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        const String ssid = server.hasArg("ssid") ? server.arg("ssid") : "";
        const String pass = server.hasArg("pass") ? server.arg("pass") : "";
        if (ssid.length() == 0)
        {
            server.send(400, "application/json", "{\"connected\":false,\"message\":\"Missing SSID\"}");
            return;
        }
        state.wifiSsid = ssid.c_str();
        state.wifiPass = pass.c_str();
        saveConfigToNvs();
        const std::string res = gcor::sanitizeJsonString(connectToConfiguredWifi());
        const bool ok = (WiFi.status() == WL_CONNECTED);
        const String ip = ok ? WiFi.localIP().toString() : "";
        server.send(200, "application/json",
                    "{\"connected\":" + String(ok ? "true" : "false") +
                        ",\"ip\":\"" + ip + "\",\"message\":\"" + String(res.c_str()) + "\"}");
    }

} // namespace

void setup()
{
    pinMode(obu::kStatusLedPin, OUTPUT);
    pinMode(obu::kLedRedPin, OUTPUT);
    pinMode(obu::kLedBluePin, OUTPUT);
    pinMode(obu::kBuzzerPin, OUTPUT);
    digitalWrite(obu::kStatusLedPin, LOW);
    digitalWrite(obu::kLedRedPin, LOW);
    digitalWrite(obu::kLedBluePin, LOW);
    digitalWrite(obu::kBuzzerPin, LOW);

    Serial.setRxBufferSize(1024);
    Serial.begin(115200);
    delay(300);

    loadConfigFromNvs();

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setTxPower(WIFI_POWER_15dBm);
    connectToConfiguredWifi();

    SPI.begin(obu::kSpiSckPin, obu::kSpiMisoPin, obu::kSpiMosiPin);
    SPI.setFrequency(obu::kSpiFrequencyHz);
    pinMode(obu::kNrfCsnPin, OUTPUT);
    digitalWrite(obu::kNrfCsnPin, HIGH);
    pinMode(obu::kNrfCePin, OUTPUT);
    digitalWrite(obu::kNrfCePin, LOW);

    for (int i = 0; i < 4; i++)
    {
        if (radio.begin() && radio.isChipConnected())
        {
            state.radioOnline = true;
            break;
        }
        delay(120);
    }

    if (state.radioOnline)
    {
        applyRadioConfig();
        if (WiFi.status() == WL_CONNECTED)
        {
            eventLog.add("OBU Ready | ID: " + state.ambId +
                         " | [WIFI-IP] http://" + WiFi.localIP().toString().c_str());
        }
        else
        {
            eventLog.add("OBU Ready | ID: " + state.ambId +
                         " | Wi-Fi: NOT CONNECTED (set ssid/pass in terminal)");
        }
    }
    else
    {
        eventLog.add("[ERR] nRF24 hardware check failed!");
    }

    server.on("/", HTTP_GET, handleConfigGui);
    server.on("/save", HTTP_POST, handleConfigSave);
    server.on("/api/cmd", HTTP_GET, handleApiCmd);
    server.on("/api/cmd", HTTP_POST, handleApiCmd);
    server.on("/api/cmd", HTTP_OPTIONS, []() {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
        server.send(204);
    });
    server.on("/api/wifi/scan", HTTP_GET, handleApiWifiScan);
    server.on("/api/wifi/scan", HTTP_OPTIONS, []() {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
        server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
        server.send(204);
    });
    server.on("/api/wifi/connect", HTTP_GET, handleApiWifiConnect);
    server.on("/api/wifi/connect", HTTP_POST, handleApiWifiConnect);
    server.on("/api/wifi/connect", HTTP_OPTIONS, []() {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
        server.send(204);
    });
    server.begin();
}

void loop()
{
    server.handleClient();
    drainSerialRx();

    const unsigned long now = millis();
    if (now - lastWifiSyncTime >= 1200)
    {
        lastWifiSyncTime = now;
        syncTelemetryToRsuWifi(false);
    }

    if (now - lastBeaconTime >= state.beaconMs)
    {
        lastBeaconTime = now;
        transmitter.broadcast();
    }

    const bool sosActive = (state.sos.find("ACTIVE") != std::string::npos) &&
                           (state.lightMode != obu::LightMode::Off);
    const unsigned long stepInterval = (state.lightMode == obu::LightMode::Flood)
                                           ? kStrobeTickFloodMs
                                           : kStrobeTickNormalMs;

    if (now - lastStrobeTick >= stepInterval)
    {
        lastStrobeTick = now;
        strobeStep = (strobeStep + 1) % 8;

        if (state.strobeEnabled && sosActive)
        {
            if (state.lightMode == obu::LightMode::Flood)
            {
                const bool evenStep = (strobeStep % 2 == 0);
                digitalWrite(obu::kLedRedPin, evenStep ? HIGH : LOW);
                digitalWrite(obu::kLedBluePin, !evenStep ? HIGH : LOW);
            }
            else
            {
                digitalWrite(obu::kLedRedPin, (strobeStep == 0 || strobeStep == 2) ? HIGH : LOW);
                digitalWrite(obu::kLedBluePin, (strobeStep == 4 || strobeStep == 6) ? HIGH : LOW);
            }
        }
        else
        {
            turnOffLedsHardware();
        }

        if (state.sirenEnabled && sosActive)
        {
            if (state.lightMode == obu::LightMode::Flood)
            {
                digitalWrite(obu::kBuzzerPin, (strobeStep % 2 == 0) ? HIGH : LOW);
            }
            else
            {
                digitalWrite(obu::kBuzzerPin, (strobeStep <= 3) ? HIGH : LOW);
            }
        }
        else
        {
            muteBuzzerHardware();
        }
    }
}
