/*
 * ============================================================================
 * Project: THE GREEN CORRIDOR — Normal Signal RSU Relay Node (NRSU1 & NRSU2)
 * Hardware: ESP32 DevKit + Standard nRF24L01 (PCB Antenna) + R/Y/G LEDs
 * Features:
 *   - Unified, NVS-configurable firmware for both NRSU1 and NRSU2
 *   - Hardware AES-128 (esp_aes cached key schedule, mbedTLS fallback)
 *   - Multi-Wi-Fi Auto-Connect (NVS custom -> 42.zip -> Prasanth's Pixel) +
 *     Fallback SoftAP ("GCOR-<nodeId>", 192.168.4.1) & Web Config Portal
 *   - Dual-Mode V2I Detection (-64 dBm RPD gate + AES-128) & Multi-Hop
 *     Signal-to-Signal Relay (TTL=2, Nonce+Sender Deduplication)
 *   - Pushes live telemetry to Primary RSU Host / Shared IP (/api/nrsu)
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

#include <cstring>

#include "wifi_json_util.h"

#if __has_include("aes/esp_aes.h")
#include "aes/esp_aes.h"
#define NRSU_HAS_ESP_AES 1
#else
#include "mbedtls/aes.h"
#define NRSU_HAS_ESP_AES 0
#endif

namespace
{

    constexpr uint8_t kNrfCePin = 4;
    constexpr uint8_t kNrfCsnPin = 5;
    constexpr uint8_t kLedRedPin = 25;
    constexpr uint8_t kLedYellowPin = 26;
    constexpr uint8_t kLedGreenPin = 27;
    constexpr uint8_t kStatusLedPin = 2;

    const char *kWifiSsid1 = "42.zip";
    const char *kWifiPass1 = "sivandroid";
    const char *kWifiSsid2 = "Prasanth's Pixel";
    const char *kWifiPass2 = "PasSWorD";

    const char *kApFallbackPass = "gcor1234";
    const IPAddress kApStaticIp(192, 168, 4, 1);
    const IPAddress kApGateway(192, 168, 4, 1);
    const IPAddress kApSubnet(255, 255, 255, 0);

    constexpr uint8_t kRfPipe[5] = {'G', 'C', 'O', 'R', '1'};

    constexpr uint8_t kAesKey[16] = {
        0x47, 0x43, 0x4F, 0x52, 0x5F, 0x53, 0x49, 0x48,
        0x5F, 0x32, 0x30, 0x32, 0x36, 0x5F, 0x4B, 0x45};
    constexpr uint8_t kAuthSalt[4] = {0xCA, 0xFE, 0xBA, 0xBE};

    struct __attribute__((packed)) EncryptedPerimeterPacket
    {
        uint32_t rolling_nonce;
        uint8_t cipher_block[16];
        uint8_t field_id;
        uint8_t chunk_idx;
        char text_chunk[10];
    };
    static_assert(sizeof(EncryptedPerimeterPacket) == 32,
                  "EncryptedPerimeterPacket must be 32 bytes");

    struct NrsuConfig
    {
        String nodeId;
        String nodeName;
        String coords;
        String customSsid;
        String customPass;
        String sharedHostUrl;
        uint8_t rfChannel = 88;
        uint8_t txPaLevel = 2; // 0=MIN, 1=LOW, 2=HIGH, 3=MAX
        bool useRpdGate = true;
        uint16_t exitHoldMs = 2200;
        uint16_t relayHoldMs = 45000;
    };

    enum class SignalPhase : uint8_t
    {
        NormalRed,
        NormalYellow,
        NormalGreen,
        PreemptGreen,
        RelayGreen
    };

    class NrsuAesCodec
    {
    public:
        explicit NrsuAesCodec(const uint8_t key[16])
        {
#if NRSU_HAS_ESP_AES
            esp_aes_init(&encCtx_);
            esp_aes_setkey(&encCtx_, key, 128);
            esp_aes_init(&decCtx_);
            esp_aes_setkey(&decCtx_, key, 128);
#else
            mbedtls_aes_init(&encCtx_);
            mbedtls_aes_setkey_enc(&encCtx_, key, 128);
            mbedtls_aes_init(&decCtx_);
            mbedtls_aes_setkey_dec(&decCtx_, key, 128);
#endif
        }

        ~NrsuAesCodec()
        {
#if NRSU_HAS_ESP_AES
            esp_aes_free(&encCtx_);
            esp_aes_free(&decCtx_);
#else
            mbedtls_aes_free(&encCtx_);
            mbedtls_aes_free(&decCtx_);
#endif
        }

        void encryptBlock(uint8_t outCipher[16], uint32_t nonce,
                          uint8_t emergState, uint8_t nodeTagByte)
        {
            uint8_t plain[16] = {};
            std::memcpy(&plain[0], kAuthSalt, 4);
            plain[4] = static_cast<uint8_t>((nonce >> 24) & 0xFF);
            plain[5] = static_cast<uint8_t>((nonce >> 16) & 0xFF);
            plain[6] = static_cast<uint8_t>((nonce >> 8) & 0xFF);
            plain[7] = static_cast<uint8_t>(nonce & 0xFF);
            plain[8] = emergState;
            plain[9] = 4;
            plain[10] = nodeTagByte;
            std::memcpy(&plain[11], "GCOR1", 5);
#if NRSU_HAS_ESP_AES
            esp_aes_crypt_ecb(&encCtx_, 1, plain, outCipher);
#else
            mbedtls_aes_crypt_ecb(&encCtx_, MBEDTLS_AES_ENCRYPT, plain, outCipher);
#endif
        }

        bool decryptAndVerify(const EncryptedPerimeterPacket &pkt,
                              uint8_t &outEmerg,
                              uint8_t &outSenderType)
        {
            uint8_t plain[16];
#if NRSU_HAS_ESP_AES
            esp_aes_crypt_ecb(&decCtx_, 0, pkt.cipher_block, plain);
#else
            mbedtls_aes_crypt_ecb(&decCtx_, MBEDTLS_AES_DECRYPT, pkt.cipher_block, plain);
#endif
            if (std::memcmp(plain, kAuthSalt, 4) != 0)
                return false;
            if (std::memcmp(&plain[11], "GCOR1", 5) != 0)
                return false;

            const uint32_t embeddedNonce = (static_cast<uint32_t>(plain[4]) << 24) |
                                           (static_cast<uint32_t>(plain[5]) << 16) |
                                           (static_cast<uint32_t>(plain[6]) << 8) |
                                           static_cast<uint32_t>(plain[7]);
            if (embeddedNonce != pkt.rolling_nonce)
                return false;

            outEmerg = plain[8];
            outSenderType = plain[10];
            return true;
        }

    private:
#if NRSU_HAS_ESP_AES
        esp_aes_context encCtx_{};
        esp_aes_context decCtx_{};
#else
        mbedtls_aes_context encCtx_{};
        mbedtls_aes_context decCtx_{};
#endif
    };

    Preferences prefs;
    WebServer server(80);
    RF24 radio(kNrfCePin, kNrfCsnPin);
    NrsuAesCodec aesCodec(kAesKey);
    NrsuConfig cfg;

    SignalPhase currentPhase = SignalPhase::NormalRed;
    bool radioOnline = false;
    bool apFallbackActive = false;
    bool lastRpdHigh = false;
    unsigned long lastRpdHighMs = 0;

    bool insideDirectPerimeter = false;
    bool relayAmbulanceEntered = false;
    uint8_t consecutiveHits = 0;

    uint32_t lastValidObuNonce = 0;
    uint32_t localRelayNonce = 50000;
    uint32_t validPacketCount = 0;
    unsigned long lastAnyObuRxMs = 0;
    unsigned long lastDirectRxMs = 0;
    unsigned long relayTriggeredMs = 0;
    unsigned long lastRelayTxMs = 0;
    unsigned long phaseStartTime = 0;
    unsigned long lastRxWatchdogMs = 0;
    unsigned long lastHostSyncMs = 0;

    String activeAmbId = "KA-01-ALS-01";
    String lastRelayFrom = "NONE";
    String serialCmdBuf = "";

    constexpr int kSeenRelayMax = 16;
    uint32_t seenRelayNonces[kSeenRelayMax] = {};
    int seenRelayIdx = 0;

    bool isRelayNonceSeen(uint32_t n)
    {
        for (int i = 0; i < kSeenRelayMax; i++)
        {
            if (seenRelayNonces[i] == n)
                return true;
        }
        return false;
    }

    void rememberRelayNonce(uint32_t n)
    {
        seenRelayNonces[seenRelayIdx] = n;
        seenRelayIdx = (seenRelayIdx + 1) % kSeenRelayMax;
    }

    String getDefaultNodeId()
    {
        uint8_t mac[6];
        WiFi.macAddress(mac);
        char suffix[8];
        std::snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
        return "NRSU-" + String(suffix);
    }

    void loadConfigFromNvs()
    {
        prefs.begin("gcor_nrsu", false);
        const String defId = getDefaultNodeId();
        cfg.nodeId = prefs.isKey("nodeId") ? prefs.getString("nodeId", defId) : defId;
        cfg.nodeName = prefs.isKey("nName") ? prefs.getString("nName", "Relay Intersection") : "Relay Intersection";
        cfg.coords = prefs.isKey("coords") ? prefs.getString("coords", "12.9610, 77.6890") : "12.9610, 77.6890";
        cfg.customSsid = prefs.isKey("ssid") ? prefs.getString("ssid", "") : "";
        cfg.customPass = prefs.isKey("pass") ? prefs.getString("pass", "") : "";
        cfg.sharedHostUrl = prefs.isKey("hostUrl") ? prefs.getString("hostUrl", "http://gcor-rsu.local") : "http://gcor-rsu.local";
        cfg.rfChannel = prefs.isKey("ch") ? prefs.getUChar("ch", 88) : 88;
        cfg.txPaLevel = prefs.isKey("pa") ? prefs.getUChar("pa", 2) : 2;
        cfg.useRpdGate = prefs.isKey("rpd") ? prefs.getBool("rpd", true) : true;
        cfg.exitHoldMs = prefs.isKey("exitMs") ? prefs.getUShort("exitMs", 2200) : 2200;
        cfg.relayHoldMs = prefs.isKey("relMs") ? prefs.getUShort("relMs", 45000) : 45000;
        prefs.end();
    }

    void saveConfigToNvs()
    {
        prefs.begin("gcor_nrsu", false);
        prefs.putString("nodeId", cfg.nodeId);
        prefs.putString("nName", cfg.nodeName);
        prefs.putString("coords", cfg.coords);
        prefs.putString("ssid", cfg.customSsid);
        prefs.putString("pass", cfg.customPass);
        prefs.putString("hostUrl", cfg.sharedHostUrl);
        prefs.putUChar("ch", cfg.rfChannel);
        prefs.putUChar("pa", cfg.txPaLevel);
        prefs.putBool("rpd", cfg.useRpdGate);
        prefs.putUShort("exitMs", cfg.exitHoldMs);
        prefs.putUShort("relMs", cfg.relayHoldMs);
        prefs.end();
    }

    rf24_pa_dbm_e mapPaEnum(uint8_t lvl)
    {
        if (lvl == 0)
            return RF24_PA_MIN;
        if (lvl == 1)
            return RF24_PA_LOW;
        if (lvl == 2)
            return RF24_PA_HIGH;
        return RF24_PA_MAX;
    }

    void configureRxRadio()
    {
        if (!radioOnline)
            return;
        radio.setChannel(cfg.rfChannel);
        radio.setDataRate(RF24_1MBPS);
        radio.setCRCLength(RF24_CRC_16);
        radio.setPayloadSize(sizeof(EncryptedPerimeterPacket));
        radio.setAutoAck(false);
        radio.enableDynamicAck();
        radio.setPALevel(mapPaEnum(cfg.txPaLevel));
        radio.openReadingPipe(1, kRfPipe);
        radio.flush_rx();
        radio.startListening();
    }

    void setTrafficLeds(bool r, bool y, bool g)
    {
        digitalWrite(kLedRedPin, r ? HIGH : LOW);
        digitalWrite(kLedYellowPin, y ? HIGH : LOW);
        digitalWrite(kLedGreenPin, g ? HIGH : LOW);
    }

    void updateLedsForCurrentPhase()
    {
        switch (currentPhase)
        {
        case SignalPhase::NormalRed:
            setTrafficLeds(true, false, false);
            break;
        case SignalPhase::NormalYellow:
            setTrafficLeds(false, true, false);
            break;
        case SignalPhase::NormalGreen:
        case SignalPhase::PreemptGreen:
        case SignalPhase::RelayGreen:
            setTrafficLeds(false, false, true);
            break;
        }
    }

    const char *getPhaseName()
    {
        switch (currentPhase)
        {
        case SignalPhase::NormalRed:
            return "NORMAL_RED";
        case SignalPhase::NormalYellow:
            return "NORMAL_YELLOW";
        case SignalPhase::NormalGreen:
            return "NORMAL_GREEN";
        case SignalPhase::PreemptGreen:
            return "PREEMPT_GREEN";
        case SignalPhase::RelayGreen:
            return "RELAY_GREEN";
        default:
            return "NORMAL_RED";
        }
    }

    void broadcastRelayGreenPacket(uint8_t ttlRemaining, const String &originTag)
    {
        if (!radioOnline || ttlRemaining == 0)
            return;

        localRelayNonce++;
        const uint32_t relayNonce =
            (static_cast<uint32_t>(ESP.getEfuseMac()) & 0xFFFF0000UL) |
            (localRelayNonce & 0x0000FFFFUL);
        rememberRelayNonce(relayNonce);

        EncryptedPerimeterPacket pkt{};
        pkt.rolling_nonce = relayNonce;
        aesCodec.encryptBlock(pkt.cipher_block, relayNonce, 1, 0x02);
        pkt.field_id = 10;
        pkt.chunk_idx = ttlRemaining;
        originTag.substring(0, 9).toCharArray(pkt.text_chunk, 10);

        radio.stopListening();
        radio.openWritingPipe(kRfPipe);
        for (int i = 0; i < 3; i++)
        {
            radio.flush_tx();
            radio.write(&pkt, sizeof(pkt), true);
            delayMicroseconds(500);
        }
        configureRxRadio();
        lastRelayTxMs = millis();
        Serial.printf("[RELAY-TX] Broadcasted Green-Wave Relay (TTL=%u | From=%s | Nonce=#%lu)\n",
                      ttlRemaining, originTag.c_str(), static_cast<unsigned long>(relayNonce));
    }

    bool tryConnectSingleSsid(const String &ssid, const String &pass, unsigned long timeoutMs = 6500)
    {
        if (ssid.length() == 0)
            return false;
        Serial.println("[WIFI] Trying SSID: '" + ssid + "'...");
        WiFi.disconnect(true, false);
        delay(120);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(ssid.c_str(), pass.c_str());

        const unsigned long t0 = millis();
        while (WiFi.status() != WL_CONNECTED && (millis() - t0) < timeoutMs)
        {
            digitalWrite(kStatusLedPin, !digitalRead(kStatusLedPin));
            delay(220);
        }
        digitalWrite(kStatusLedPin, LOW);
        return (WiFi.status() == WL_CONNECTED);
    }

    void startFallbackHotspot()
    {
        apFallbackActive = true;
        WiFi.disconnect(true, true);
        delay(150);
        WiFi.mode(WIFI_AP);
        WiFi.softAPConfig(kApStaticIp, kApGateway, kApSubnet);
        const String apName = "GCOR-" + cfg.nodeId;
        WiFi.softAP(apName.c_str(), kApFallbackPass);

        // Indicate Wi-Fi connection failure with solid RED for 5 seconds
        setTrafficLeds(true, false, false);
        delay(5000);

        Serial.println("============================================================");
        Serial.println("[WIFI-AP] All STA Wi-Fi networks failed! Hosting Fallback AP:");
        Serial.println("  Hotspot SSID : " + apName);
        Serial.println("  Hotspot Pass : " + String(kApFallbackPass));
        Serial.println("  Config IP    : http://" + WiFi.softAPIP().toString() + "/");
        Serial.println("============================================================");
    }

    void playWifiConnectedSignalPattern()
    {
        // Quick R -> Y -> G -> R -> Y -> G blink sequence, then solid GREEN for 5s
        for (int cycle = 0; cycle < 2; cycle++)
        {
            setTrafficLeds(true, false, false);
            delay(160);
            setTrafficLeds(false, true, false);
            delay(160);
            setTrafficLeds(false, false, true);
            delay(160);
        }
        setTrafficLeds(false, false, true);
        delay(5000);
        updateLedsForCurrentPhase();
    }

    void initWifiWithFallback()
    {
        apFallbackActive = false;

        bool connected = (cfg.customSsid.length() > 0 && tryConnectSingleSsid(cfg.customSsid, cfg.customPass, 6500)) ||
                         tryConnectSingleSsid(kWifiSsid1, kWifiPass1, 6500) ||
                         tryConnectSingleSsid(kWifiSsid2, kWifiPass2, 6500);
        if (!connected)
        {
            startFallbackHotspot();
            return;
        }

        String mdnsHost = cfg.nodeId;
        mdnsHost.toLowerCase();
        MDNS.end();
        MDNS.begin(mdnsHost.c_str());
        MDNS.addService("http", "tcp", 80);
        Serial.println("[WIFI-OK] Connected to '" + WiFi.SSID() + "' | IP: http://" + WiFi.localIP().toString() +
                       " | mDNS: http://" + mdnsHost + ".local");
        playWifiConnectedSignalPattern();
    }

    String buildStateJson()
    {
        const String ipStr = apFallbackActive
                                 ? WiFi.softAPIP().toString()
                                 : ((WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0");
        char buf[540];
        std::snprintf(
            buf, sizeof(buf),
            "{\"type\":\"RSU_TELEMETRY\",\"rsu_id\":\"%s\",\"name\":\"%s\",\"coords\":\"%s\","
            "\"phase\":\"%s\",\"inside_perimeter\":%s,\"rpd_high\":%s,\"relay_active\":%s,"
            "\"relay_from\":\"%s\",\"ambulance_id\":\"%s\",\"rsu_ip\":\"%s\",\"seq\":%lu}",
            gcor::sanitizeJsonString(cfg.nodeId.c_str()).c_str(),
            gcor::sanitizeJsonString(cfg.nodeName.c_str()).c_str(),
            gcor::sanitizeJsonString(cfg.coords.c_str()).c_str(),
            getPhaseName(),
            insideDirectPerimeter ? "true" : "false",
            lastRpdHigh ? "true" : "false",
            (currentPhase == SignalPhase::RelayGreen) ? "true" : "false",
            gcor::sanitizeJsonString(lastRelayFrom.c_str()).c_str(),
            gcor::sanitizeJsonString(activeAmbId.c_str()).c_str(),
            ipStr.c_str(),
            static_cast<unsigned long>(validPacketCount));
        return String(buf);
    }

    IPAddress cachedRsuIp(0, 0, 0, 0);
    unsigned long lastMdnsResolveMs = 0;

    String resolveSharedHostBaseUrl()
    {
        String base = cfg.sharedHostUrl;
        base.trim();
        if (base.length() == 0)
            base = "http://gcor-rsu.local";
        if (base.indexOf("gcor-rsu.local") >= 0)
        {
            const unsigned long now = millis();
            const unsigned long ttlMs = (cachedRsuIp != IPAddress(0, 0, 0, 0)) ? 60000UL : 15000UL;
            if (lastMdnsResolveMs == 0 || (now - lastMdnsResolveMs) >= ttlMs)
            {
                lastMdnsResolveMs = now;
                const IPAddress rsuIp = MDNS.queryHost("gcor-rsu", 500);
                if (rsuIp != IPAddress(0, 0, 0, 0))
                {
                    cachedRsuIp = rsuIp;
                }
            }
            if (cachedRsuIp != IPAddress(0, 0, 0, 0))
            {
                return "http://" + cachedRsuIp.toString();
            }
        }
        return base;
    }

    void pushStateToSharedHost()
    {
        if (apFallbackActive || WiFi.status() != WL_CONNECTED)
            return;
        const String targetBase = resolveSharedHostBaseUrl();
        if (targetBase.length() == 0)
            return;

        HTTPClient http;
        String nameEnc = cfg.nodeName;
        nameEnc.replace(" ", "%20");
        String coordEnc = cfg.coords;
        coordEnc.replace(" ", "");
        const String url = targetBase + "/api/nrsu?id=" + cfg.nodeId +
                           "&name=" + nameEnc +
                           "&coords=" + coordEnc +
                           "&phase=" + getPhaseName() +
                           "&inside=" + String(insideDirectPerimeter ? "1" : "0") +
                           "&relay=" + String(currentPhase == SignalPhase::RelayGreen ? "1" : "0") +
                           "&ip=" + WiFi.localIP().toString();
        http.setTimeout(1200);
        if (http.begin(url))
        {
            const int code = http.GET();
            if (code <= 0)
            {
                // Invalidate mDNS IP cache on connection failure so next cycle re-queries
                cachedRsuIp = IPAddress(0, 0, 0, 0);
            }
            http.end();
        }
    }

    void sendCorsHeaders()
    {
        server.sendHeader("Access-Control-Allow-Origin", "*");
        server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
    }

    String escapeAttr(const String &s)
    {
        String out;
        out.reserve(s.length());
        for (size_t i = 0; i < s.length(); i++)
        {
            const char c = s[i];
            if (c == '&')
                out += "&amp;";
            else if (c == '\'')
                out += "&#39;";
            else if (c == '"')
                out += "&quot;";
            else if (c == '<')
                out += "&lt;";
            else if (c == '>')
                out += "&gt;";
            else
                out += c;
        }
        return out;
    }

    void handleRootPortal()
    {
        const String ipNow = apFallbackActive ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
        String html = F(
            "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<title>Green Corridor — NRSU Config</title><style>"
            "*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif}"
            "body{margin:0;padding:16px;background:#111317;color:#f4f4f5}"
            ".wrap{max-width:460px;margin:auto;display:flex;flex-direction:column;gap:12px}"
            ".card{background:#181b20;border:1px solid #2b303a;border-radius:16px;padding:14px}"
            "label{display:block;font-size:10px;color:#9ca3af;margin-top:9px;text-transform:uppercase;font-family:monospace}"
            "input,select{width:100%;padding:9px;margin-top:4px;border-radius:10px;border:1px solid #374151;background:#121418;color:#fff;font-size:13px}"
            "button{width:100%;padding:11px;margin-top:12px;border:none;border-radius:11px;font-weight:700;font-size:13px;cursor:pointer}"
            ".btn-pri{background:#ffffff;color:#09090b}.btn-grn{background:#059669;color:#fff}.btn-gry{background:#272c35;color:#e5e7eb;border:1px solid #3f4654}"
            "</style></head><body><div class='wrap'>"
            "<div class='card'><div style='font-weight:800;font-size:15px'>GREEN CORRIDOR — NRSU RELAY NODE</div>"
            "<div style='font-size:11px;color:#9ca3af;margin-top:2px'>Active IP: ");
        html += ipNow + " | Phase: <b>" + getPhaseName() + "</b></div></div>";

        html += F("<div class='card'><form action='/save' method='POST'>");
        html += "<label>Signal Node ID (e.g. NRSU-01 or NRSU-02)</label><input name='nodeId' value='" + escapeAttr(cfg.nodeId) + "'>";
        html += "<label>Intersection Label</label><input name='nodeName' value='" + escapeAttr(cfg.nodeName) + "'>";
        html += "<label>Map Coordinates (lat, lng)</label><input name='coords' value='" + escapeAttr(cfg.coords) + "'>";
        html += "<label>Shared RSU Host URL (for Admin Console sync)</label><input name='hostUrl' value='" + escapeAttr(cfg.sharedHostUrl) + "'>";
        html += "<label>Custom Wi-Fi SSID (Optional override)</label><input name='ssid' value='" + escapeAttr(cfg.customSsid) + "'>";
        html += "<label>Custom Wi-Fi Password</label><input type='password' name='pass' value='" + escapeAttr(cfg.customPass) + "'>";
        html += "<label>RF Channel (1-125, Default 88)</label><input type='number' min='1' max='125' name='ch' value='" + String(cfg.rfChannel) + "'>";
        html += "<label>Relay TX Power (0=MIN, 1=LOW, 2=HIGH, 3=MAX)</label><input type='number' min='0' max='3' name='pa' value='" + String(cfg.txPaLevel) + "'>";
        html += "<label>Exit Watchdog Hold (ms)</label><input type='number' min='800' max='10000' name='exitMs' value='" + String(cfg.exitHoldMs) + "'>";
        html += "<label>Relay Pre-Green Hold Timeout (ms)</label><input type='number' min='5000' max='120000' name='relMs' value='" + String(cfg.relayHoldMs) + "'>";
        html += F("<button class='btn-pri' type='submit'>Save Configuration to Flash &amp; Apply</button></form>");
        html += F("<button class='btn-grn' onclick=\"fetch('/api/cmd?c=relay+test').then(()=>location.reload())\">Test Relay Green Wave</button>");
        html += F("<button class='btn-gry' onclick=\"fetch('/api/cmd?c=phase+auto').then(()=>location.reload())\">Reset Signal Cycle</button>");
        html += F("<button class='btn-gry' onclick=\"fetch('/api/cmd?c=wifi+reconnect')\">Reconnect Wi-Fi Now</button>");
        html += F("</div></div></body></html>");
        server.send(200, "text/html", html);
    }

    void handleSavePortal()
    {
        if (server.hasArg("nodeId")) { cfg.nodeId = server.arg("nodeId"); cfg.nodeId.trim(); }
        if (server.hasArg("nodeName")) { cfg.nodeName = server.arg("nodeName"); cfg.nodeName.trim(); }
        if (server.hasArg("coords")) { cfg.coords = server.arg("coords"); cfg.coords.trim(); }
        if (server.hasArg("hostUrl")) { cfg.sharedHostUrl = server.arg("hostUrl"); cfg.sharedHostUrl.trim(); }
        if (server.hasArg("ssid")) { cfg.customSsid = server.arg("ssid"); cfg.customSsid.trim(); }
        if (server.hasArg("pass")) { cfg.customPass = server.arg("pass"); }
        if (server.hasArg("ch")) { cfg.rfChannel = static_cast<uint8_t>(constrain(server.arg("ch").toInt(), 1, 125)); }
        if (server.hasArg("pa")) { cfg.txPaLevel = static_cast<uint8_t>(constrain(server.arg("pa").toInt(), 0, 3)); }
        if (server.hasArg("exitMs")) { cfg.exitHoldMs = static_cast<uint16_t>(constrain(server.arg("exitMs").toInt(), 800, 10000)); }
        if (server.hasArg("relMs")) { cfg.relayHoldMs = static_cast<uint16_t>(constrain(server.arg("relMs").toInt(), 5000, 120000)); }

        saveConfigToNvs();
        configureRxRadio();
        server.send(200, "text/html",
                    "<html><body style='background:#111317;color:#34d399;font-family:sans-serif;padding:24px'>"
                    "<h3>Saved to NVS Flash!</h3><p>Rebooting or re-applying settings...</p>"
                    "<a href='/' style='color:#fff'>Back to Config</a></body></html>");
        delay(400);
        if (cfg.customSsid.length() > 0)
        {
            initWifiWithFallback();
        }
        pushStateToSharedHost();
    }

    String executeCli(String cmd)
    {
        cmd.trim();
        if (!cmd.length())
            return "";
        String lower = cmd;
        lower.toLowerCase();

        if (lower == "help")
        {
            return "NRSU Relay Node CLI:\n"
                   "  set id <NRSU-01|NRSU-02> | set name <Label> | set coords <lat,lng>\n"
                   "  set host <http://rsu-ip> | set ssid <WIFI> | set pass <PASS> | save\n"
                   "  wifi reconnect | relay test | phase green | phase auto | status";
        }
        if (lower.startsWith("set "))
        {
            String rest = cmd.substring(4);
            rest.trim();
            const int sp = rest.indexOf(' ');
            if (sp > 0)
            {
                String k = rest.substring(0, sp);
                k.toLowerCase();
                String v = rest.substring(sp + 1);
                v.trim();
                if (k == "id") { cfg.nodeId = v; return "OK: nodeId=" + cfg.nodeId; }
                if (k == "name") { cfg.nodeName = v; return "OK: nodeName=" + cfg.nodeName; }
                if (k == "coords") { cfg.coords = v; return "OK: coords=" + cfg.coords; }
                if (k == "host") { cfg.sharedHostUrl = v; return "OK: sharedHostUrl=" + cfg.sharedHostUrl; }
                if (k == "ssid") { cfg.customSsid = v; return "OK: customSsid=" + cfg.customSsid; }
                if (k == "pass") { cfg.customPass = v; return "OK: customPass updated"; }
                if (k == "ch") { cfg.rfChannel = static_cast<uint8_t>(constrain(v.toInt(), 1, 125)); configureRxRadio(); return "OK: ch=" + String(cfg.rfChannel); }
                if (k == "pa") { cfg.txPaLevel = static_cast<uint8_t>(constrain(v.toInt(), 0, 3)); configureRxRadio(); return "OK: pa=" + String(cfg.txPaLevel); }
            }
            return "Usage: set <id|name|coords|host|ssid|pass|ch|pa> <value>";
        }
        if (lower == "save")
        {
            saveConfigToNvs();
            pushStateToSharedHost();
            return "OK: Saved to NVS Flash";
        }
        if (lower == "wifi reconnect")
        {
            initWifiWithFallback();
            return "OK: Wi-Fi re-evaluated";
        }
        if (lower == "relay test" || lower == "phase green")
        {
            currentPhase = SignalPhase::RelayGreen;
            relayTriggeredMs = millis();
            relayAmbulanceEntered = false;
            lastRelayFrom = cfg.nodeId;
            updateLedsForCurrentPhase();
            broadcastRelayGreenPacket(2, cfg.nodeId);
            pushStateToSharedHost();
            return "OK: Relay Green activated & broadcasted";
        }
        if (lower == "phase auto" || lower == "reset")
        {
            insideDirectPerimeter = false;
            relayAmbulanceEntered = false;
            consecutiveHits = 0;
            currentPhase = SignalPhase::NormalRed;
            phaseStartTime = millis();
            updateLedsForCurrentPhase();
            pushStateToSharedHost();
            return "OK: Normal cycle restored";
        }
        if (lower == "status")
        {
            return buildStateJson();
        }
        return "Unknown command";
    }

} // namespace

void setup()
{
    pinMode(kLedRedPin, OUTPUT);
    pinMode(kLedYellowPin, OUTPUT);
    pinMode(kLedGreenPin, OUTPUT);
    pinMode(kStatusLedPin, OUTPUT);
    setTrafficLeds(true, false, false);
    digitalWrite(kStatusLedPin, LOW);

    Serial.begin(115200);
    delay(250);

    loadConfigFromNvs();
    initWifiWithFallback();

    SPI.begin(18, 19, 23);
    SPI.setFrequency(4000000);
    pinMode(kNrfCsnPin, OUTPUT);
    digitalWrite(kNrfCsnPin, HIGH);
    pinMode(kNrfCePin, OUTPUT);
    digitalWrite(kNrfCePin, LOW);

    for (int i = 0; i < 4; i++)
    {
        if (radio.begin() && radio.isChipConnected())
        {
            radioOnline = true;
            break;
        }
        delay(120);
    }
    if (radioOnline)
    {
        configureRxRadio();
    }

    server.on("/", HTTP_GET, handleRootPortal);
    server.on("/save", HTTP_POST, handleSavePortal);
    server.on("/api/state", HTTP_GET, []()
              {
                  sendCorsHeaders();
                  server.send(200, "application/json", buildStateJson());
              });
    server.on("/api/cmd", HTTP_GET, []()
              {
                  sendCorsHeaders();
                  const String c = server.hasArg("c") ? server.arg("c") : "";
                  server.send(200, "text/plain", executeCli(c));
              });
    server.begin();

    phaseStartTime = millis();
    currentPhase = SignalPhase::NormalRed;
    updateLedsForCurrentPhase();

    Serial.printf("[NRSU-READY] ID=%s | nRF24=%s | Host=%s\n",
                  cfg.nodeId.c_str(), radioOnline ? "PASS" : "FAIL", cfg.sharedHostUrl.c_str());
    pushStateToSharedHost();
}

void loop()
{
    server.handleClient();
    const unsigned long now = millis();

    while (Serial.available() > 0)
    {
        const char c = static_cast<char>(Serial.read());
        if (c == '\n' || c == '\r')
        {
            if (serialCmdBuf.length() > 0)
            {
                const String out = executeCli(serialCmdBuf);
                if (out.length() > 0)
                    Serial.println(out);
                serialCmdBuf = "";
            }
        }
        else if (serialCmdBuf.length() < 256)
        {
            serialCmdBuf += c;
        }
    }

    if (lastRpdHigh && (now - lastRpdHighMs > 650))
    {
        lastRpdHigh = false;
    }

    if (radioOnline && (now - lastRxWatchdogMs >= 1500))
    {
        lastRxWatchdogMs = now;
        if (!radio.isChipConnected())
        {
            if (radio.begin() && radio.isChipConnected())
            {
                configureRxRadio();
            }
        }
        else
        {
            radio.startListening();
        }
    }

    if (radioOnline)
    {
        uint8_t pipeNum = 0;
        while (radio.available(&pipeNum))
        {
            const bool rpdBit = radio.testRPD();
            EncryptedPerimeterPacket pkt{};
            radio.read(&pkt, sizeof(pkt));

            uint8_t emergState = 0;
            uint8_t senderType = 0;
            if (!aesCodec.decryptAndVerify(pkt, emergState, senderType))
                continue;

            validPacketCount++;
            if (rpdBit)
            {
                lastRpdHigh = true;
                lastRpdHighMs = now;
            }

            if (pkt.field_id == 10 || senderType == 0x02)
            {
                if (!isRelayNonceSeen(pkt.rolling_nonce))
                {
                    rememberRelayNonce(pkt.rolling_nonce);
                    char fromBuf[11];
                    std::memcpy(fromBuf, pkt.text_chunk, 10);
                    fromBuf[10] = '\0';
                    String senderName = String(fromBuf);
                    senderName.trim();

                    if (senderName != cfg.nodeId && emergState > 0)
                    {
                        lastRelayFrom = senderName.length() > 0 ? senderName : "UPSTREAM_RSU";
                        relayTriggeredMs = now;
                        if (!insideDirectPerimeter)
                        {
                            currentPhase = SignalPhase::RelayGreen;
                            relayAmbulanceEntered = false;
                            updateLedsForCurrentPhase();
                            Serial.println("[RELAY-RX] Green-Wave triggered by " + lastRelayFrom +
                                           " — holding GREEN until ambulance passes");
                            pushStateToSharedHost();
                        }
                        if (pkt.chunk_idx > 1)
                        {
                            broadcastRelayGreenPacket(pkt.chunk_idx - 1, cfg.nodeId);
                        }
                    }
                }
                continue;
            }

            const bool streamTimedOut = (lastAnyObuRxMs == 0) || ((now - lastAnyObuRxMs) > 1200);
            if (!streamTimedOut && pkt.rolling_nonce <= lastValidObuNonce)
            {
                continue;
            }
            lastValidObuNonce = pkt.rolling_nonce;
            lastAnyObuRxMs = now;

            const bool strongEnough = (!cfg.useRpdGate) || lastRpdHigh;
            if (emergState > 0 && strongEnough)
            {
                if (consecutiveHits < 2)
                    consecutiveHits++;
                if (consecutiveHits >= 2)
                {
                    lastDirectRxMs = now;
                    if (currentPhase == SignalPhase::RelayGreen)
                    {
                        relayAmbulanceEntered = true;
                    }
                    if (!insideDirectPerimeter)
                    {
                        insideDirectPerimeter = true;
                        currentPhase = SignalPhase::PreemptGreen;
                        updateLedsForCurrentPhase();
                        Serial.println("[DIRECT-LOCK] Ambulance entered " + cfg.nodeId +
                                       " perimeter — turning GREEN & relaying downstream!");
                        broadcastRelayGreenPacket(2, cfg.nodeId);
                        pushStateToSharedHost();
                    }
                    else if (now - lastRelayTxMs >= 1500)
                    {
                        broadcastRelayGreenPacket(2, cfg.nodeId);
                    }
                }
            }
            else
            {
                if (consecutiveHits > 0)
                    consecutiveHits--;
            }
        }
    }

    if (insideDirectPerimeter)
    {
        if (now - lastDirectRxMs > cfg.exitHoldMs)
        {
            insideDirectPerimeter = false;
            relayAmbulanceEntered = false;
            consecutiveHits = 0;
            currentPhase = SignalPhase::NormalYellow;
            phaseStartTime = now;
            Serial.println("[EXIT-CLEAR] Ambulance left " + cfg.nodeId + " perimeter — restoring normal signal.");
            pushStateToSharedHost();
        }
    }
    else if (currentPhase == SignalPhase::RelayGreen)
    {
        if (relayAmbulanceEntered && (now - lastDirectRxMs > cfg.exitHoldMs))
        {
            relayAmbulanceEntered = false;
            currentPhase = SignalPhase::NormalYellow;
            phaseStartTime = now;
            Serial.println("[RELAY-COMPLETE] Relayed ambulance passed through " + cfg.nodeId + " — restoring normal signal.");
            pushStateToSharedHost();
        }
        else if (now - relayTriggeredMs > cfg.relayHoldMs)
        {
            relayAmbulanceEntered = false;
            currentPhase = SignalPhase::NormalRed;
            phaseStartTime = now;
            Serial.println("[RELAY-TIMEOUT] Relay window expired — restoring normal signal.");
            pushStateToSharedHost();
        }
    }
    else
    {
        if (currentPhase == SignalPhase::NormalRed && (now - phaseStartTime >= 4000))
        {
            currentPhase = SignalPhase::NormalGreen;
            phaseStartTime = now;
        }
        else if (currentPhase == SignalPhase::NormalGreen && (now - phaseStartTime >= 4000))
        {
            currentPhase = SignalPhase::NormalYellow;
            phaseStartTime = now;
        }
        else if (currentPhase == SignalPhase::NormalYellow && (now - phaseStartTime >= 2000))
        {
            currentPhase = SignalPhase::NormalRed;
            phaseStartTime = now;
        }
    }

    updateLedsForCurrentPhase();

    if (now - lastHostSyncMs >= 2500)
    {
        lastHostSyncMs = now;
        pushStateToSharedHost();
    }

    delay(2);
}
