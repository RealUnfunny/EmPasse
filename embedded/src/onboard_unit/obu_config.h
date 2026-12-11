#pragma once

#include <cstddef>
#include <cstdint>

namespace obu
{

    // -----------------------------------------------------------------------------
    // Hardware pin map (matches hardware_wiring_guide.md)
    // -----------------------------------------------------------------------------
    constexpr uint8_t kNrfCePin = 4;
    constexpr uint8_t kNrfCsnPin = 5;
    constexpr uint8_t kStatusLedPin = 2;
    constexpr uint8_t kLedRedPin = 25;
    constexpr uint8_t kLedBluePin = 26;
    constexpr uint8_t kBuzzerPin = 27;

    constexpr uint8_t kSpiSckPin = 18;
    constexpr uint8_t kSpiMisoPin = 19;
    constexpr uint8_t kSpiMosiPin = 23;
    constexpr uint32_t kSpiFrequencyHz = 4000000;

    // -----------------------------------------------------------------------------
    // Wi-Fi access point exposed to the iPad / laptop OBU console
    // -----------------------------------------------------------------------------
    constexpr char kApSsid[] = "GreenCorridor_OBU";
    constexpr char kApPass[] = "corridor123";

    // -----------------------------------------------------------------------------
    // Shared 128-bit municipal key (must match signal RSU #2)
    // -----------------------------------------------------------------------------
    constexpr uint8_t kAesKey[16] = {
        0x47, 0x43, 0x4F, 0x52, 0x5F, 0x53, 0x49, 0x48,
        0x5F, 0x32, 0x30, 0x32, 0x36, 0x5F, 0x4B, 0x45};

    constexpr uint8_t kAuthSalt[4] = {0xCA, 0xFE, 0xBA, 0xBE};

    // 5-byte nRF24 address: "GCOR1"
    constexpr uint8_t kRfPipe[5] = {'G', 'C', 'O', 'R', '1'};
    constexpr uint8_t kRfChannel = 88;

    constexpr uint32_t kBeaconIntervalMs = 250; // 4 Hz perimeter beacon
    constexpr uint32_t kInitialNonce = 1000;

    // -----------------------------------------------------------------------------
    // RF framing constants
    // -----------------------------------------------------------------------------
    constexpr size_t kCryptoBlockSize = 16;
    constexpr size_t kTextChunkSize = 10;
    constexpr size_t kMaxChunks = 5;

    struct __attribute__((packed)) EncryptedPerimeterPacket
    {
        uint32_t rolling_nonce;                      // 4 bytes
        uint8_t cipher_block[kCryptoBlockSize];      // 16 bytes (AES-128 block)
        uint8_t field_id;                            // 1 byte
        uint8_t chunk_idx;                           // 1 byte (0..4)
        char text_chunk[kTextChunkSize];             // 10 bytes
    };

    static_assert(sizeof(EncryptedPerimeterPacket) == 32,
                  "EncryptedPerimeterPacket must fit one 32-byte RF frame");

    enum class PaLevel : uint8_t
    {
        Min = 0,
        Low = 1,
        High = 2,
        Max = 3,
    };

    inline const char *paLevelName(PaLevel level)
    {
        switch (level)
        {
        case PaLevel::Min:
            return "PA_MIN (0 dBm / Foil Tabletop)";
        case PaLevel::Low:
            return "PA_LOW (+6 dBm / 120m)";
        case PaLevel::High:
            return "PA_HIGH (+12 dBm / 180m)";
        case PaLevel::Max:
            return "PA_MAX (+20 dBm / 303m Urban)";
        default:
            return "PA_MIN";
        }
    }

    inline const char *paLevelShortName(PaLevel level)
    {
        switch (level)
        {
        case PaLevel::Min:
            return "PA_MIN";
        case PaLevel::Low:
            return "PA_LOW";
        case PaLevel::High:
            return "PA_HIGH";
        case PaLevel::Max:
            return "PA_MAX";
        default:
            return "PA_MIN";
        }
    }

    enum class LightMode : uint8_t
    {
        Off = 0,
        Strobe = 1,
        Flood = 2,
    };

    inline const char *lightModeName(LightMode mode)
    {
        switch (mode)
        {
        case LightMode::Off:
            return "OFF";
        case LightMode::Flood:
            return "FLOOD";
        case LightMode::Strobe:
        default:
            return "STROBE";
        }
    }

} // namespace obu
