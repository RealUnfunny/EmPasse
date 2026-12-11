#pragma once

#include "obu_config.h"

#include <cstdint>
#include <functional>
#include <string>

namespace obu
{

    // Telemetry & patient state cache shared by the web UI, NVS config, and CLI.
    struct TelemetryState
    {
        std::string ambId = "KA-01-ALS-01";
        std::string wifiSsid;
        std::string wifiPass;
        std::string brokerMode = "HOST";
        std::string rsuHostUrl = "http://192.168.4.1";

        std::string patientInfo = "HR 114 | SpO2 94% | Critical";
        std::string clinicalReqs = "High priority trauma, Oxygen required (High-Flow)";
        std::string location = "HAL Old Airport Rd, Marathahalli";
        std::string destination = "Manipal Hospital, Old Airport Road";
        std::string originCoords = "12.9562, 77.7011";
        std::string destCoords = "12.9582, 77.6485";
        std::string scale = "Level 4";
        std::string criticality;
        std::string status = "IN_TRANSIT";
        std::string sos = "EMERGENCY SOS ACTIVE";

        uint8_t severityLevel = 4;
        uint8_t activePatient = 1;
        uint8_t rfChannel = kRfChannel;
        uint16_t beaconMs = static_cast<uint16_t>(kBeaconIntervalMs);

        bool isStuck = false;
        bool radioOnline = false;
        bool strobeEnabled = true;
        bool sirenEnabled = true;

        LightMode lightMode = LightMode::Strobe;
        PaLevel paLevel = PaLevel::Min;

        uint32_t rollingNonce = kInitialNonce;
        uint32_t txBurstCount = 0;
    };

    // Builds and transmits the 8 encrypted telemetry fields.
    class TelemetryTransmitter
    {
    public:
        using WriteFn = std::function<bool(const EncryptedPerimeterPacket &)>;
        using ControlBlockFn =
            std::function<void(uint8_t out[16], uint32_t nonce, uint8_t emergencyState)>;
        using Hook = std::function<void()>;

        TelemetryTransmitter(TelemetryState &state, WriteFn write,
                             ControlBlockFn controlBlock,
                             Hook onBurstStart = Hook(),
                             Hook onBurstEnd = Hook(),
                             Hook interChunkDelay = Hook());

        // Sends every field in one burst. Also runs while the radio is offline,
        // preserving the original burst counter / status-LED behavior.
        void broadcast();

        // Sends an RF PING frame (field 9) followed by a full telemetry burst.
        void sendPing();

        // Sends one logical field split across up to kMaxChunks frames.
        bool sendField(uint8_t fieldId, const std::string &text);

        uint8_t emergencyCode() const;

    private:
        TelemetryState &state_;
        WriteFn write_;
        ControlBlockFn controlBlock_;
        Hook onBurstStart_;
        Hook onBurstEnd_;
        Hook interChunkDelay_;
    };

} // namespace obu
