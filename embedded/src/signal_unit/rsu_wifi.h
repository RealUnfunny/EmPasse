#pragma once

#include "rsu_config.h"
#include "rsu_telemetry.h"

#include <Arduino.h>
#include <cstdint>
#include <functional>

namespace rsu
{

    struct RsuRuntimeConfig
    {
        String wifiSsid = ".xlsx";
        String wifiPass = "welcomee";
        String misterHostUrl = "http://192.168.4.1";
        uint8_t rfChannel = kRfChannel;
    };

    void loadConfigFromNvs(RsuRuntimeConfig &cfg, RsuTelemetryStore &telemetry);
    void saveConfigToNvs(const RsuRuntimeConfig &cfg, const RsuTelemetryStore &telemetry);

    void syncWifiIpToTelemetry(RsuTelemetryStore &telemetry);
    void startRsuMdns();
    String getEffectiveMisterUrl(const RsuRuntimeConfig &cfg);

    /// Scans nearby 2.4 GHz networks safely (pauses auto-reconnect, retries once
    /// if the driver is busy, deduplicates by SSID, and sorts by RSSI).
    String scanWifiNetworksJson();

    /// Connects to `cfg.wifiSsid` (with fallback SSIDs), updates `cfg` & telemetry IP,
    /// and starts mDNS on success.
    String connectToConfiguredWifi(RsuRuntimeConfig &cfg,
                                   RsuTelemetryStore &telemetry,
                                   const std::function<void()> &onHttpService = nullptr,
                                   const std::function<void()> &onConnected = nullptr);

} // namespace rsu
