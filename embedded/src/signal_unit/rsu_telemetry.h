#pragma once

#include "rsu_config.h"

#include <cstddef>
#include <cstdint>

namespace rsu
{

    void trimInPlace(char *s);
    void sanitizeJsonStr(char *s, size_t maxLen);

    struct RsuTelemetryStore
    {
        char rsuNodeId[24] = "RSU-HAL-01";
        char ambUnitId[32] = "KA-01-ALS-01";
        char location[64] = "HAL Old Airport Rd";
        char destination[64] = "Manipal Hospital";
        char scale[32] = "Level 4";
        char criticality[64] = "Critical";
        char status[64] = "Monitoring";
        char sos[32] = "STANDBY";
        char originCoords[32] = "12.9562, 77.7011";
        char destCoords[32] = "12.9582, 77.6485";
        char brokerMode[12] = "SERVER";
        char rsuIp[20] = "0.0.0.0";
        char hostStuckReason[64] = "None";

        char chunks[10][kMaxChunks][kTextChunkSize + 1]{};
        mutable char lastFingerprint[192]{};

        // Reassembles one RF chunk into the corresponding telemetry field.
        // Returns fieldId if a ping (field 9) was received, else 0.
        uint8_t reassembleField(uint8_t fieldId, uint8_t chunkIdx, const char *rawChunk);

        // Returns true if telemetry should be emitted (either forced or state changed).
        bool shouldEmitTelemetry(bool force,
                                 bool isStuckAlert,
                                 bool lastRpdHigh,
                                 bool insidePerimeter,
                                 TrafficPhase phase) const;

        // Formats the current telemetry state as a single-line JSON string.
        // Returns number of characters written (excluding NUL), or < 0 on error.
        int formatTelemetryJson(char *outBuf, size_t outSize,
                                bool isStuckAlert, bool lastRpdHigh,
                                bool insidePerimeter, TrafficPhase phase,
                                uint32_t lastValidNonce, uint32_t validPacketCount,
                                bool misterEspOnline = false,
                                bool stuckEntered = false) const;
    };

} // namespace rsu
