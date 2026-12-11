#pragma once

#include "rsu_cli.h"
#include "rsu_phase_fsm.h"
#include "rsu_telemetry.h"
#include "rsu_wifi.h"

#include <WebServer.h>
#include <cstdint>
#include <functional>

namespace rsu
{

    struct RsuHttpDeps
    {
        WebServer &server;
        RsuTelemetryStore &telemetry;
        PhaseController &fsm;
        RsuCli &cli;
        RsuRuntimeConfig &cfg;
        uint32_t &lastValidNonce;
        uint32_t &validPacketCount;
        unsigned long &backendSyncAnimUntil;
        std::function<void()> updateLeds;
        std::function<void()> renderOled;
        std::function<void(bool force)> emitTelemetry;
        std::function<void(uint8_t ttl)> broadcastRelay;
        std::function<void()> onStuckAckBeep;
        std::function<void(bool forceImmediate)> syncMisterEsp;
    };

    void registerRsuHttpRoutes(RsuHttpDeps &deps);

} // namespace rsu
