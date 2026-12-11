#pragma once

#include <cstddef>
#include <cstdint>

namespace rsu
{

    // -----------------------------------------------------------------------------
    // Hardware pin map (ESP32 #2 — Signal RSU)
    // -----------------------------------------------------------------------------
    constexpr uint8_t kNrfCePin = 4;
    constexpr uint8_t kNrfCsnPin = 5;
    constexpr uint8_t kLedRedPin = 25;
    constexpr uint8_t kLedYellowPin = 26;
    constexpr uint8_t kLedGreenPin = 27;
    constexpr uint8_t kBuzzerPin = 33;
    constexpr uint8_t kStatusLedPin = 2;

    constexpr uint8_t kOledSdaPin = 21;
    constexpr uint8_t kOledSclPin = 22;
    constexpr int8_t kOledReset = -1;
    constexpr uint8_t kScreenWidth = 128;
    constexpr uint8_t kScreenHeight = 64;

    constexpr uint8_t kSpiSckPin = 18;
    constexpr uint8_t kSpiMisoPin = 19;
    constexpr uint8_t kSpiMosiPin = 23;
    constexpr uint32_t kSpiFrequencyHz = 4000000;

    // -----------------------------------------------------------------------------
    // Shared 128-bit municipal key & RF parameters (must match OBU #1)
    // -----------------------------------------------------------------------------
    constexpr uint8_t kAesKey[16] = {
        0x47, 0x43, 0x4F, 0x52, 0x5F, 0x53, 0x49, 0x48,
        0x5F, 0x32, 0x30, 0x32, 0x36, 0x5F, 0x4B, 0x45};
    constexpr uint8_t kAuthSalt[4] = {0xCA, 0xFE, 0xBA, 0xBE};

    constexpr uint8_t kRfPipe[5] = {'G', 'C', 'O', 'R', '1'};
    constexpr uint8_t kRfChannel = 88;

    // -----------------------------------------------------------------------------
    // Timing & perimeter state machine constants
    // -----------------------------------------------------------------------------
    constexpr uint32_t kWatchdogTimeoutMs = 2200;
    constexpr uint32_t kPerimeterExitMs = 3500;
    constexpr uint32_t kStuckResolvedCooldownMs = 8000;
    constexpr uint32_t kYellowClearanceMs = 2500;
    constexpr uint32_t kMaxPreemptMs = 35000;
    constexpr uint32_t kRelayHoldMs = 18000;
    constexpr uint32_t kBackendGreenDurationMs = 25000;
    constexpr uint32_t kNormalRedMs = 4000;
    constexpr uint32_t kNormalGreenMs = 4000;
    constexpr uint32_t kNormalYellowMs = 2000;
    constexpr uint32_t kRpdHoldMs = 380;
    constexpr uint32_t kRxWatchdogMs = 1500;
    constexpr uint8_t kRequiredHits = 2;

    // -----------------------------------------------------------------------------
    // RF framing structure (32 bytes, one nRF24L01+ packet)
    // -----------------------------------------------------------------------------
    constexpr size_t kCryptoBlockSize = 16;
    constexpr size_t kTextChunkSize = 10;
    constexpr size_t kMaxChunks = 5;

    struct __attribute__((packed)) EncryptedPerimeterPacket
    {
        uint32_t rolling_nonce;
        uint8_t cipher_block[kCryptoBlockSize];
        uint8_t field_id;
        uint8_t chunk_idx;
        char text_chunk[kTextChunkSize];
    };

    static_assert(sizeof(EncryptedPerimeterPacket) == 32,
                  "EncryptedPerimeterPacket must be 32 bytes for one RF frame");

    enum class TrafficPhase : uint8_t
    {
        NormalRed = 0,
        NormalYellow,
        NormalGreen,
        PreemptYellowClear,
        PreemptGreen,
        BackendForcedGreen,
        StuckHoldRed
    };

    inline const char *phaseName(TrafficPhase phase)
    {
        switch (phase)
        {
        case TrafficPhase::NormalRed:
            return "NORMAL_RED";
        case TrafficPhase::NormalYellow:
            return "NORMAL_YELLOW";
        case TrafficPhase::NormalGreen:
            return "NORMAL_GREEN";
        case TrafficPhase::PreemptYellowClear:
            return "PREEMPT_YELLOW";
        case TrafficPhase::PreemptGreen:
            return "PREEMPT_GREEN";
        case TrafficPhase::BackendForcedGreen:
            return "BACKEND_GREEN";
        case TrafficPhase::StuckHoldRed:
            return "STUCK_HOLD_RED";
        default:
            return "NORMAL_RED";
        }
    }

} // namespace rsu
