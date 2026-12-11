#include "rsu_wifi.h"
#include "wifi_json_util.h"

#include <ESPmDNS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <cstring>
#include <vector>

namespace rsu
{

    namespace
    {
        constexpr char kNvsNamespace[] = "gcor_rsu";
        constexpr uint32_t kWifiConnectTimeoutMs = 6000;
    } // namespace

    void loadConfigFromNvs(RsuRuntimeConfig &cfg, RsuTelemetryStore &telemetry)
    {
        Preferences prefs;
        prefs.begin(kNvsNamespace, false);
        const String id = prefs.getString("rsuId", "RSU-HAL-01");
        std::strncpy(telemetry.rsuNodeId, id.c_str(), sizeof(telemetry.rsuNodeId) - 1);
        telemetry.rsuNodeId[sizeof(telemetry.rsuNodeId) - 1] = '\0';

        cfg.wifiSsid = prefs.getString("ssid", ".xlsx");
        cfg.wifiPass = prefs.getString("pass", "welcomee");

        const String bmode = prefs.getString("bmode", "HOST");
        std::strncpy(telemetry.brokerMode, bmode.c_str(), sizeof(telemetry.brokerMode) - 1);
        telemetry.brokerMode[sizeof(telemetry.brokerMode) - 1] = '\0';

        cfg.misterHostUrl = prefs.getString("mhost", "http://192.168.4.1");
        cfg.rfChannel = prefs.getUChar("ch", kRfChannel);
        prefs.end();
    }

    void saveConfigToNvs(const RsuRuntimeConfig &cfg, const RsuTelemetryStore &telemetry)
    {
        Preferences prefs;
        prefs.begin(kNvsNamespace, false);
        prefs.putString("rsuId", telemetry.rsuNodeId);
        prefs.putString("ssid", cfg.wifiSsid);
        prefs.putString("pass", cfg.wifiPass);
        prefs.putString("bmode", telemetry.brokerMode);
        prefs.putString("mhost", cfg.misterHostUrl);
        prefs.putUChar("ch", cfg.rfChannel);
        prefs.end();
    }

    String getEffectiveMisterUrl(const RsuRuntimeConfig &cfg)
    {
        if (cfg.misterHostUrl.length() > 0 && cfg.misterHostUrl != "auto")
        {
            return cfg.misterHostUrl;
        }
        if (WiFi.status() == WL_CONNECTED && WiFi.gatewayIP() != IPAddress(0, 0, 0, 0))
        {
            return "http://" + WiFi.gatewayIP().toString();
        }
        return "http://192.168.4.1";
    }

    void syncWifiIpToTelemetry(RsuTelemetryStore &telemetry)
    {
        if (WiFi.status() == WL_CONNECTED)
        {
            const String ip = WiFi.localIP().toString();
            std::strncpy(telemetry.rsuIp, ip.c_str(), sizeof(telemetry.rsuIp) - 1);
            telemetry.rsuIp[sizeof(telemetry.rsuIp) - 1] = '\0';
        }
        else
        {
            std::strncpy(telemetry.rsuIp, "0.0.0.0", sizeof(telemetry.rsuIp) - 1);
            telemetry.rsuIp[sizeof(telemetry.rsuIp) - 1] = '\0';
        }
    }

    void startRsuMdns()
    {
        MDNS.end();
        if (MDNS.begin("gcor-rsu"))
        {
            MDNS.addService("http", "tcp", 80);
        }
    }

    String scanWifiNetworksJson()
    {
        if (WiFi.getMode() != WIFI_STA)
        {
            WiFi.mode(WIFI_STA);
            delay(80);
        }

        const bool wasConnected = (WiFi.status() == WL_CONNECTED);
        // Pause auto-reconnect and abort any stalled background connection attempt
        // so esp_wifi_scan_start() does not fail with WIFI_SCAN_FAILED (-2).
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
            // Force-abort any active/stalled STA association so scanNetworks() recovers from -2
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

        return String(gcor::formatWifiScanJson(entries, n < 0 ? n : 0).c_str());
    }

    String connectToConfiguredWifi(RsuRuntimeConfig &cfg,
                                   RsuTelemetryStore &telemetry,
                                   const std::function<void()> &onHttpService,
                                   const std::function<void()> &onConnected)
    {
        if (cfg.wifiSsid.length() == 0)
        {
            return "[WIFI] No SSID configured. Run: set ssid <name>, set pass <pwd>, save, wifi connect";
        }

        WiFi.setAutoReconnect(false);
        MDNS.end();
        WiFi.persistent(false);
        WiFi.disconnect(true, true);
        delay(100);

        WiFi.mode(WIFI_STA);
        WiFi.setSleep(false);
        WiFi.setTxPower(WIFI_POWER_17dBm);
        WiFi.setAutoReconnect(true);

        const char *ssids[3] = {cfg.wifiSsid.c_str(), ".xlsx", "42.zip"};
        const char *passes[3] = {cfg.wifiPass.c_str(), "welcomee", "sivandroid"};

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

            Serial.println(String("[WIFI] Trying SSID: '") + ssids[attempt] + "'...");
            Serial.flush();

            WiFi.begin(ssids[attempt], passes[attempt]);
            const unsigned long startWait = millis();
            while (WiFi.status() != WL_CONNECTED && (millis() - startWait) < kWifiConnectTimeoutMs)
            {
                if (onHttpService)
                {
                    onHttpService();
                }
                delay(150);
                yield();
            }

            if (WiFi.status() == WL_CONNECTED)
            {
                cfg.wifiSsid = String(ssids[attempt]);
                cfg.wifiPass = String(passes[attempt]);
                syncWifiIpToTelemetry(telemetry);
                startRsuMdns();
                if (onConnected)
                {
                    onConnected();
                }
                const String ipUrl = "http://" + WiFi.localIP().toString();
                const String gwIp = WiFi.gatewayIP().toString();
                Serial.println("[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] " + ipUrl +
                               " | [MISTER-ESP-GW] http://" + gwIp + " | [MDNS] http://gcor-rsu.local");
                return "[WIFI] Connected to " + cfg.wifiSsid + " | [RSU-WIFI-IP] " + ipUrl +
                       " | Mister ESP GW: http://" + gwIp;
            }
        }

        syncWifiIpToTelemetry(telemetry);
        const int st = static_cast<int>(WiFi.status());
        WiFi.disconnect(false, false);
        return "[WIFI-ERR] Failed to connect to '" + cfg.wifiSsid + "' (status=" + String(st) + "). Check SSID/password.";
    }

} // namespace rsu
