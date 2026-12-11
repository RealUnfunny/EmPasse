#pragma once

#include "obu_event_log.h"
#include "obu_telemetry.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace obu
{

    struct AesTestResult
    {
        bool passed = false;
        uint32_t nonce = 0;
        std::array<uint8_t, 16> cipher{};
    };

    // Hardware / network side effects needed by the shell. Keeping them behind
    // callbacks lets the command parser be unit-tested on the host.
    struct CliDeps
    {
        std::function<int()> stationCount;
        std::function<void()> broadcast;
        std::function<void()> sendPing;
        std::function<void(PaLevel)> applyPaLevel;
        std::function<void()> applyRadioConfig;
        std::function<void()> saveConfig;
        std::function<void()> muteBuzzer;
        std::function<void()> turnOffLeds;
        std::function<std::string()> wifiConnect;
        std::function<std::string()> wifiMister;
        std::function<std::string()> wifiScan;
        std::function<bool()> isWifiConnected;
        std::function<std::string()> wifiIp;
        std::function<std::string()> hardwareTest;
        std::function<AesTestResult(uint32_t nonce)> aesTest;
        std::function<void(bool)> syncRsuHost;
        std::function<void(bool)> syncRsuWifi;
        std::function<std::string()> resolveRsuUrl;
        std::function<void()> clearRsuIpCache;
    };

    // Linux-style OBU shell shared by the HTTP /api/cmd endpoint and USB serial.
    class ObuCli
    {
    public:
        ObuCli(TelemetryState &state, EventLog &log, CliDeps deps);

        std::string execute(const std::string &rawCmd);

    private:
        TelemetryState &state_;
        EventLog &log_;
        CliDeps deps_;
    };

} // namespace obu
