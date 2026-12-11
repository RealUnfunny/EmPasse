#include "rsu_telemetry.h"

#include <cstdio>
#include <cstring>

namespace rsu
{

    namespace
    {
        void copyBounded(char *dst, size_t dstSize, const char *src)
        {
            if (dstSize == 0)
            {
                return;
            }
            std::strncpy(dst, src, dstSize - 1);
            dst[dstSize - 1] = '\0';
        }
    } // namespace

    void trimInPlace(char *s)
    {
        if (!s || s[0] == '\0')
        {
            return;
        }
        size_t len = std::strlen(s);
        while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                           s[len - 1] == '\r' || s[len - 1] == '\n'))
        {
            s[--len] = '\0';
        }
        size_t start = 0;
        while (s[start] == ' ' || s[start] == '\t' ||
               s[start] == '\r' || s[start] == '\n')
        {
            ++start;
        }
        if (start > 0)
        {
            std::memmove(s, s + start, len - start + 1);
        }
    }

    void sanitizeJsonStr(char *s, size_t maxLen)
    {
        if (!s)
        {
            return;
        }
        for (size_t i = 0; i < maxLen && s[i] != '\0'; ++i)
        {
            if (s[i] == '"' || s[i] == '\\')
            {
                s[i] = '\'';
            }
            else if (s[i] == '\n' || s[i] == '\r' || static_cast<unsigned char>(s[i]) < 0x20)
            {
                s[i] = ' ';
            }
        }
    }

    uint8_t RsuTelemetryStore::reassembleField(uint8_t fieldId, uint8_t chunkIdx, const char *rawChunk)
    {
        if (fieldId < 1 || fieldId > 9 || chunkIdx >= kMaxChunks || !rawChunk)
        {
            return 0;
        }

        if (fieldId == 9)
        {
            return 9;
        }

        char buf[kTextChunkSize + 1];
        std::memcpy(buf, rawChunk, kTextChunkSize);
        buf[kTextChunkSize] = '\0';

        std::strncpy(chunks[fieldId][chunkIdx], buf, kTextChunkSize);
        chunks[fieldId][chunkIdx][kTextChunkSize] = '\0';

        // Always clear trailing chunks whenever chunk 0 starts a fresh field
        // transmission so leftover tail chunks from a longer string never leak.
        if (chunkIdx == 0)
        {
            for (size_t i = 1; i < kMaxChunks; ++i)
            {
                chunks[fieldId][i][0] = '\0';
            }
        }

        // Only commit the field once the final chunk of that field arrives
        // (len < 10 or max chunk 4) so partial strings never cause cycling.
        const bool isFinalChunk = (std::strlen(buf) < kTextChunkSize) || (chunkIdx == kMaxChunks - 1);
        if (!isFinalChunk)
        {
            return 0;
        }

        char full[kMaxChunks * kTextChunkSize + 1];
        full[0] = '\0';
        for (size_t i = 0; i < kMaxChunks; ++i)
        {
            std::strncat(full, chunks[fieldId][i], kTextChunkSize);
        }
        trimInPlace(full);
        if (full[0] == '\0')
        {
            return 0;
        }

        switch (fieldId)
        {
        case 1:
            copyBounded(location, sizeof(location), full);
            break;
        case 2:
            copyBounded(destination, sizeof(destination), full);
            break;
        case 3:
            copyBounded(scale, sizeof(scale), full);
            break;
        case 4:
            copyBounded(criticality, sizeof(criticality), full);
            break;
        case 5:
            copyBounded(status, sizeof(status), full);
            break;
        case 6:
            copyBounded(sos, sizeof(sos), full);
            break;
        case 7:
            copyBounded(originCoords, sizeof(originCoords), full);
            break;
        case 8:
            copyBounded(destCoords, sizeof(destCoords), full);
            break;
        default:
            break;
        }

        return 0;
    }

    bool RsuTelemetryStore::shouldEmitTelemetry(bool force,
                                                bool isStuckAlert,
                                                bool lastRpdHigh,
                                                bool insidePerimeter,
                                                TrafficPhase phase) const
    {
        char fp[192];
        std::snprintf(fp, sizeof(fp), "%s|%d|%d|%d|%s|%s|%s",
                      phaseName(phase),
                      insidePerimeter ? 1 : 0,
                      lastRpdHigh ? 1 : 0,
                      isStuckAlert ? 1 : 0,
                      location,
                      destination,
                      brokerMode);
        if (!force && std::strcmp(fp, lastFingerprint) == 0)
        {
            return false;
        }
        copyBounded(lastFingerprint, sizeof(lastFingerprint), fp);
        return true;
    }

    int RsuTelemetryStore::formatTelemetryJson(char *outBuf, size_t outSize,
                                               bool isStuckAlert, bool lastRpdHigh,
                                               bool insidePerimeter, TrafficPhase phase,
                                               uint32_t lastValidNonce, uint32_t validPacketCount,
                                               bool misterEspOnline,
                                               bool stuckEntered) const
    {
        char idCopy[24];
        char ambIdCopy[32];
        char locCopy[64];
        char destCopy[64];
        char ocCopy[32];
        char dcCopy[32];
        char scCopy[32];
        char critCopy[64];
        char stCopy[64];
        char sosCopy[32];
        char modeCopy[12];
        char ipCopy[20];

        copyBounded(idCopy, sizeof(idCopy), rsuNodeId);
        copyBounded(ambIdCopy, sizeof(ambIdCopy), ambUnitId);
        copyBounded(locCopy, sizeof(locCopy), location);
        copyBounded(destCopy, sizeof(destCopy), destination);
        copyBounded(ocCopy, sizeof(ocCopy), originCoords);
        copyBounded(dcCopy, sizeof(dcCopy), destCoords);
        copyBounded(scCopy, sizeof(scCopy), scale);
        copyBounded(critCopy, sizeof(critCopy), criticality);
        copyBounded(stCopy, sizeof(stCopy), status);
        copyBounded(sosCopy, sizeof(sosCopy), sos);
        copyBounded(modeCopy, sizeof(modeCopy), brokerMode);
        copyBounded(ipCopy, sizeof(ipCopy), rsuIp);

        sanitizeJsonStr(idCopy, sizeof(idCopy));
        sanitizeJsonStr(ambIdCopy, sizeof(ambIdCopy));
        sanitizeJsonStr(locCopy, sizeof(locCopy));
        sanitizeJsonStr(destCopy, sizeof(destCopy));
        sanitizeJsonStr(ocCopy, sizeof(ocCopy));
        sanitizeJsonStr(dcCopy, sizeof(dcCopy));
        sanitizeJsonStr(scCopy, sizeof(scCopy));
        sanitizeJsonStr(critCopy, sizeof(critCopy));
        sanitizeJsonStr(stCopy, sizeof(stCopy));
        sanitizeJsonStr(sosCopy, sizeof(sosCopy));
        sanitizeJsonStr(modeCopy, sizeof(modeCopy));
        sanitizeJsonStr(ipCopy, sizeof(ipCopy));

        return std::snprintf(
            outBuf,
            outSize,
            "{\"type\":\"RSU_TELEMETRY\",\"rsu_id\":\"%s\",\"ambulance_id\":\"%s\",\"location\":\"%s\",\"destination\":\"%s\","
            "\"origin_coords\":\"%s\",\"dest_coords\":\"%s\",\"scale\":\"%s\","
            "\"criticality\":\"%s\",\"status\":\"%s\",\"sos\":\"%s\","
            "\"is_stuck\":%s,\"rpd_high\":%s,\"inside_perimeter\":%s,\"stuck_entered\":%s,"
            "\"phase\":\"%s\",\"broker_mode\":\"%s\",\"rsu_ip\":\"%s\",\"mister_esp\":%s,\"nonce\":%lu,\"seq\":%lu}",
            idCopy, ambIdCopy, locCopy, destCopy, ocCopy, dcCopy, scCopy, critCopy, stCopy, sosCopy,
            isStuckAlert ? "true" : "false",
            lastRpdHigh ? "true" : "false",
            insidePerimeter ? "true" : "false",
            stuckEntered ? "true" : "false",
            phaseName(phase),
            modeCopy,
            ipCopy,
            misterEspOnline ? "true" : "false",
            static_cast<unsigned long>(lastValidNonce),
            static_cast<unsigned long>(validPacketCount));
    }

} // namespace rsu
