#pragma once

#include "rsu_phase_fsm.h"
#include "rsu_telemetry.h"

#include <cstdint>
#include <functional>
#include <string>

namespace rsu
{

    struct RsuCliDeps
    {
        std::function<uint32_t()> nowMs;
        std::function<bool()> isRadioOnline;
        std::function<bool()> isOledReady;
        std::function<bool()> isMisterOnline;
        std::function<uint32_t()> lastValidNonce;
        std::function<uint32_t()> validPacketCount;
        std::function<void()> updateLeds;
        std::function<void()> renderOled;
        std::function<void()> emitJson;
        std::function<void()> emitStuckResolved;
        std::function<void()> onStuckAckBeep;
        std::function<void(uint8_t)> broadcastRelay;
        std::function<std::string()> runHardwareTest;
        std::function<void()> runLedSweep;
        std::function<void()> runBuzzerTest;
        std::function<std::string()> saveConfig;
        std::function<std::string()> wifiConnect;
        std::function<std::string()> wifiMister;
        std::function<std::string()> wifiScan;
        std::function<std::string()> wifiStatus;
        std::function<std::string(const std::string &)> setWifiSsid;
        std::function<std::string(const std::string &)> setWifiPass;
        std::function<std::string(const std::string &)> setMisterUrl;
        std::function<std::string(uint8_t)> setRfChannel;
    };

    class RsuCli
    {
    public:
        RsuCli(RsuTelemetryStore &store, PhaseController &fsm, RsuCliDeps deps);

        std::string execute(const std::string &rawCmd);

    private:
        RsuTelemetryStore &store_;
        PhaseController &fsm_;
        RsuCliDeps deps_;
    };

} // namespace rsu
