#include "obu_telemetry.h"

#include "obu_chunking.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace obu
{

    TelemetryTransmitter::TelemetryTransmitter(
        TelemetryState &state, WriteFn write, ControlBlockFn controlBlock,
        Hook onBurstStart, Hook onBurstEnd, Hook interChunkDelay)
        : state_(state),
          write_(std::move(write)),
          controlBlock_(std::move(controlBlock)),
          onBurstStart_(std::move(onBurstStart)),
          onBurstEnd_(std::move(onBurstEnd)),
          interChunkDelay_(std::move(interChunkDelay))
    {
    }

    uint8_t TelemetryTransmitter::emergencyCode() const
    {
        if (state_.isStuck)
        {
            return 2;
        }
        return state_.sos.find("ACTIVE") != std::string::npos ? 1 : 0;
    }

    void TelemetryTransmitter::broadcast()
    {
        state_.txBurstCount++;

        if (onBurstStart_)
        {
            onBurstStart_();
        }

        const std::string field4Text = !state_.clinicalReqs.empty()
                                           ? state_.clinicalReqs
                                           : (state_.criticality.empty()
                                                  ? state_.patientInfo
                                                  : (state_.patientInfo + " | " + state_.criticality));
        const std::string statusField = state_.isStuck ? "STUCK_OUTSIDE_RF" : state_.status;

        sendField(1, state_.location);
        sendField(2, state_.destination);
        sendField(3, state_.scale);
        sendField(4, field4Text);
        sendField(5, statusField);
        sendField(6, state_.sos);
        sendField(7, state_.originCoords);
        sendField(8, state_.destCoords);

        if (onBurstEnd_)
        {
            onBurstEnd_();
        }
    }

    void TelemetryTransmitter::sendPing()
    {
        sendField(9, "PING_RSU");
        broadcast();
    }

    bool TelemetryTransmitter::sendField(uint8_t fieldId, const std::string &text)
    {
        if (!state_.radioOnline)
        {
            return false;
        }

        const uint8_t emergCode = emergencyCode();
        const size_t numChunks = chunkCount(text.size());

        for (size_t c = 0; c < numChunks; ++c)
        {
            state_.rollingNonce++;

            EncryptedPerimeterPacket pkt{};
            pkt.rolling_nonce = state_.rollingNonce;

            if (controlBlock_)
            {
                controlBlock_(pkt.cipher_block, state_.rollingNonce, emergCode);
            }

            pkt.field_id = fieldId;
            pkt.chunk_idx = static_cast<uint8_t>(c);

            const std::string chunk = chunkText(text, c);
            const size_t copyLen = std::min(chunk.size(), kTextChunkSize);
            std::memcpy(pkt.text_chunk, chunk.data(), copyLen);

            if (write_)
            {
                write_(pkt);
            }

            if (interChunkDelay_)
            {
                interChunkDelay_();
            }
        }

        return true;
    }

} // namespace obu
