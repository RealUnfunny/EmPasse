#include "rsu_phase_fsm.h"

namespace rsu
{

    PhaseUpdateResult PhaseController::onPacketVerified(uint8_t emergState, bool rpdBit, uint32_t nowMs)
    {
        PhaseUpdateResult res;
        if (rpdBit)
        {
            lastRpdHigh = true;
            lastRpdHighMs = nowMs;
        }
        else if (lastRpdHigh && (nowMs - lastRpdHighMs > kRpdHoldMs))
        {
            lastRpdHigh = false;
        }

        const bool strongEnough = (!useRpdPerimeterGate) || lastRpdHigh;
        if (emergState > 0 && strongEnough)
        {
            lastPerimeterRxTime = nowMs;
            if (consecutiveHits < kRequiredHits)
            {
                consecutiveHits++;
            }

            if (consecutiveHits >= kRequiredHits)
            {
                if (relayTriggeredMs > 0)
                {
                    relayAmbulanceEntered = true;
                }
                if (currentPhase == TrafficPhase::BackendForcedGreen)
                {
                    insidePerimeter = true;
                    if (!stuckAmbulanceEnteredPerimeter)
                    {
                        stuckAmbulanceEnteredPerimeter = true;
                        res.emitJsonNow = true;
                    }
                }
                else if (isCooldownExpired(nowMs))
                {
                    isStuckAlert = (emergState == 2) || hostStuckOverride;

                    if (!insidePerimeter)
                    {
                        insidePerimeter = true;
                        preemptStartTime = nowMs;
                        const TrafficPhase prev = currentPhase;

                        if (isStuckAlert && !hostStuckOverride)
                        {
                            currentPhase = TrafficPhase::StuckHoldRed;
                        }
                        else if (currentPhase == TrafficPhase::NormalGreen)
                        {
                            currentPhase = TrafficPhase::PreemptGreen;
                        }
                        else
                        {
                            currentPhase = TrafficPhase::PreemptYellowClear;
                            phaseStartTime = nowMs;
                        }

                        res.phaseChanged = (currentPhase != prev);
                        res.emitJsonNow = true;
                    }
                    else if (isStuckAlert && !hostStuckOverride && currentPhase != TrafficPhase::StuckHoldRed)
                    {
                        currentPhase = TrafficPhase::StuckHoldRed;
                        res.phaseChanged = true;
                        res.emitJsonNow = true;
                    }
                    else if (!isStuckAlert && currentPhase == TrafficPhase::StuckHoldRed)
                    {
                        currentPhase = TrafficPhase::PreemptGreen;
                        res.phaseChanged = true;
                        res.emitJsonNow = true;
                    }
                }
            }
        }
        else if (!strongEnough)
        {
            // Out-of-range background RF packet (RPD=0): decay hit counter safely
            if (consecutiveHits > 0)
            {
                consecutiveHits--;
            }
        }
        else
        {
            consecutiveHits = 0;
            // Immediately release preemption if OBU switched Lights Off (emergState == 0)
            if (emergState == 0 && insidePerimeter && !manualPhaseLock)
            {
                insidePerimeter = false;
                isStuckAlert = false;
                relayTriggeredMs = 0;
                relayAmbulanceEntered = false;
                currentPhase = TrafficPhase::NormalYellow;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
        }

        return res;
    }

    bool PhaseController::onRelayReceived(uint32_t nowMs)
    {
        if (insidePerimeter || manualPhaseLock)
        {
            return false;
        }
        relayTriggeredMs = (nowMs == 0) ? 1 : nowMs;
        relayAmbulanceEntered = false;
        currentPhase = TrafficPhase::PreemptGreen;
        phaseStartTime = nowMs;
        return true;
    }

    PhaseUpdateResult PhaseController::tick(uint32_t nowMs)
    {
        PhaseUpdateResult res;

        // Expire latched RPD state if no strong carrier seen in last 650ms
        if (lastRpdHigh && (nowMs - lastRpdHighMs > kRpdHoldMs))
        {
            lastRpdHigh = false;
        }

        if (manualPhaseLock && currentPhase == TrafficPhase::BackendForcedGreen)
        {
            if (stuckAmbulanceEnteredPerimeter)
            {
                // Ambulance entered RF range, crossed intersection, and has now exited perimeter
                if (nowMs - lastPerimeterRxTime > kPerimeterExitMs)
                {
                    restoreAuto(nowMs);
                    res.phaseChanged = true;
                    res.emitJsonNow = true;
                }
            }
            else if (nowMs - preemptStartTime > kMaxPreemptMs)
            {
                // Safety fallback if stuck ambulance never arrives within kMaxPreemptMs
                restoreAuto(nowMs);
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
            return res;
        }

        if (currentPhase == TrafficPhase::BackendForcedGreen && !manualPhaseLock)
        {
            if (nowMs - backendGreenStartTime >= kBackendGreenDurationMs)
            {
                currentPhase = TrafficPhase::NormalYellow;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
            return res;
        }

        if (insidePerimeter && !manualPhaseLock)
        {
            if ((nowMs - lastPerimeterRxTime > kWatchdogTimeoutMs) ||
                (nowMs - preemptStartTime > kMaxPreemptMs))
            {
                insidePerimeter = false;
                isStuckAlert = false;
                consecutiveHits = 0;
                relayTriggeredMs = 0;
                relayAmbulanceEntered = false;
                currentPhase = TrafficPhase::NormalYellow;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
            else if (currentPhase == TrafficPhase::PreemptYellowClear &&
                     (nowMs - phaseStartTime >= kYellowClearanceMs))
            {
                currentPhase = TrafficPhase::PreemptGreen;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
            return res;
        }

        if (relayTriggeredMs > 0 && !insidePerimeter && !manualPhaseLock)
        {
            if ((relayAmbulanceEntered && (nowMs - lastPerimeterRxTime > kWatchdogTimeoutMs)) ||
                (nowMs - relayTriggeredMs > kRelayHoldMs))
            {
                relayTriggeredMs = 0;
                relayAmbulanceEntered = false;
                currentPhase = TrafficPhase::NormalYellow;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
                res.emitJsonNow = true;
            }
            return res;
        }

        if (!manualPhaseLock)
        {
            if (currentPhase == TrafficPhase::NormalRed && (nowMs - phaseStartTime >= kNormalRedMs))
            {
                currentPhase = TrafficPhase::NormalGreen;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
            }
            else if (currentPhase == TrafficPhase::NormalGreen && (nowMs - phaseStartTime >= kNormalGreenMs))
            {
                currentPhase = TrafficPhase::NormalYellow;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
            }
            else if (currentPhase == TrafficPhase::NormalYellow && (nowMs - phaseStartTime >= kNormalYellowMs))
            {
                currentPhase = TrafficPhase::NormalRed;
                phaseStartTime = nowMs;
                res.phaseChanged = true;
            }
        }

        return res;
    }

    void PhaseController::triggerBackendGreen(uint32_t nowMs, bool isHostStuck)
    {
        // Always require the stuck ambulance to approach/enter RF range AFTER stuck is issued
        // and then exit RF range before restoring the normal red/green cycle.
        manualPhaseLock = true;
        insidePerimeter = false;
        stuckAmbulanceEnteredPerimeter = false;
        stuckResolvedCooldownUntil = 0;
        hostStuckOverride = isHostStuck;
        isStuckAlert = isHostStuck;
        consecutiveHits = 0;
        preemptStartTime = nowMs;
        currentPhase = TrafficPhase::BackendForcedGreen;
        backendGreenStartTime = nowMs;
    }

    void PhaseController::setManualPhase(TrafficPhase phase)
    {
        manualPhaseLock = true;
        currentPhase = phase;
    }

    void PhaseController::restoreAuto(uint32_t nowMs, bool viaYellowClearance)
    {
        const bool wasGreen = (currentPhase == TrafficPhase::BackendForcedGreen ||
                               currentPhase == TrafficPhase::PreemptGreen ||
                               currentPhase == TrafficPhase::NormalGreen);
        manualPhaseLock = false;
        insidePerimeter = false;
        isStuckAlert = false;
        hostStuckOverride = false;
        stuckAmbulanceEnteredPerimeter = false;
        stuckResolvedCooldownUntil = nowMs + kStuckResolvedCooldownMs;
        relayTriggeredMs = 0;
        relayAmbulanceEntered = false;
        consecutiveHits = 0;
        currentPhase = (viaYellowClearance && wasGreen) ? TrafficPhase::NormalYellow
                                                        : TrafficPhase::NormalRed;
        phaseStartTime = nowMs;
    }

    bool PhaseController::shouldSoundSiren() const
    {
        return insidePerimeter &&
               (currentPhase == TrafficPhase::PreemptGreen ||
                currentPhase == TrafficPhase::BackendForcedGreen) &&
               (!isStuckAlert || hostStuckOverride);
    }

    bool PhaseController::effectiveStuckAlert() const
    {
        return isStuckAlert || hostStuckOverride;
    }

    bool PhaseController::isCooldownExpired(uint32_t nowMs) const
    {
        return stuckResolvedCooldownUntil == 0 ||
               static_cast<int32_t>(nowMs - stuckResolvedCooldownUntil) >= 0;
    }

} // namespace rsu
