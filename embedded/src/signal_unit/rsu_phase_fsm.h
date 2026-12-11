#pragma once

#include "rsu_config.h"

#include <cstdint>

namespace rsu
{

    struct PhaseUpdateResult
    {
        bool phaseChanged = false;
        bool emitJsonNow = false;
    };

    class PhaseController
    {
    public:
        TrafficPhase currentPhase = TrafficPhase::NormalRed;
        bool useRpdPerimeterGate = true;
        bool lastRpdHigh = false;
        uint32_t lastRpdHighMs = 0;
        bool insidePerimeter = false;
        bool isStuckAlert = false;
        bool hostStuckOverride = false;
        bool stuckAmbulanceEnteredPerimeter = false;
        uint32_t stuckResolvedCooldownUntil = 0;
        bool manualPhaseLock = false;
        uint8_t consecutiveHits = 0;

        uint32_t lastPerimeterRxTime = 0;
        uint32_t preemptStartTime = 0;
        uint32_t phaseStartTime = 0;
        uint32_t backendGreenStartTime = 0;
        uint32_t relayTriggeredMs = 0;
        bool relayAmbulanceEntered = false;

        PhaseUpdateResult onPacketVerified(uint8_t emergState, bool rpdBit, uint32_t nowMs);
        bool onRelayReceived(uint32_t nowMs);
        PhaseUpdateResult tick(uint32_t nowMs);

        void triggerBackendGreen(uint32_t nowMs, bool isHostStuck = false);
        void setManualPhase(TrafficPhase phase);
        void restoreAuto(uint32_t nowMs, bool viaYellowClearance = true);

        bool shouldSoundSiren() const;
        bool effectiveStuckAlert() const;
        bool isCooldownExpired(uint32_t nowMs) const;
    };

} // namespace rsu
