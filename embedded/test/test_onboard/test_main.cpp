#include <unity.h>

#include "obu_chunking.h"
#include "obu_cli.h"
#include "obu_config.h"
#include "obu_control_block.h"
#include "obu_event_log.h"
#include "obu_telemetry.h"
#include "obu_web_ui.h"

#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

void setUp(void)
{
}

void tearDown(void)
{
}

// -----------------------------------------------------------------------------
// RF frame / control-block layout
// -----------------------------------------------------------------------------

static void test_packet_is_exactly_one_rf_frame(void)
{
    TEST_ASSERT_EQUAL_UINT(32, sizeof(obu::EncryptedPerimeterPacket));
    TEST_ASSERT_EQUAL_UINT(0, offsetof(obu::EncryptedPerimeterPacket, rolling_nonce));
    TEST_ASSERT_EQUAL_UINT(4, offsetof(obu::EncryptedPerimeterPacket, cipher_block));
    TEST_ASSERT_EQUAL_UINT(20, offsetof(obu::EncryptedPerimeterPacket, field_id));
    TEST_ASSERT_EQUAL_UINT(21, offsetof(obu::EncryptedPerimeterPacket, chunk_idx));
    TEST_ASSERT_EQUAL_UINT(22, offsetof(obu::EncryptedPerimeterPacket, text_chunk));
}

static void test_control_block_layout(void)
{
    uint8_t plain[16];
    obu::buildControlPlaintext(obu::kAuthSalt, 0x11223344, 2, plain);

    TEST_ASSERT_EQUAL_HEX8(0xCA, plain[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFE, plain[1]);
    TEST_ASSERT_EQUAL_HEX8(0xBA, plain[2]);
    TEST_ASSERT_EQUAL_HEX8(0xBE, plain[3]);
    TEST_ASSERT_EQUAL_HEX8(0x11, plain[4]);
    TEST_ASSERT_EQUAL_HEX8(0x22, plain[5]);
    TEST_ASSERT_EQUAL_HEX8(0x33, plain[6]);
    TEST_ASSERT_EQUAL_HEX8(0x44, plain[7]);
    TEST_ASSERT_EQUAL_HEX8(2, plain[8]);
    TEST_ASSERT_EQUAL_HEX8(0x01, plain[9]);
    TEST_ASSERT_EQUAL_HEX8(0x01, plain[10]);
    TEST_ASSERT_EQUAL_MEMORY("GCOR1", &plain[11], 5);
    TEST_ASSERT_EQUAL_HEX8('1', plain[15]);
}

// -----------------------------------------------------------------------------
// Chunking
// -----------------------------------------------------------------------------

static void test_chunk_count_preserves_firmware_behavior(void)
{
    TEST_ASSERT_EQUAL_UINT(1, obu::chunkCount(0));
    TEST_ASSERT_EQUAL_UINT(1, obu::chunkCount(1));
    TEST_ASSERT_EQUAL_UINT(1, obu::chunkCount(9));
    TEST_ASSERT_EQUAL_UINT(2, obu::chunkCount(10));
    TEST_ASSERT_EQUAL_UINT(2, obu::chunkCount(11));
    TEST_ASSERT_EQUAL_UINT(5, obu::chunkCount(49));
    TEST_ASSERT_EQUAL_UINT(5, obu::chunkCount(50));
    TEST_ASSERT_EQUAL_UINT(5, obu::chunkCount(500));
}

static void test_chunk_text(void)
{
    const std::string text = "0123456789abc";

    TEST_ASSERT_EQUAL_STRING("0123456789", obu::chunkText(text, 0).c_str());
    TEST_ASSERT_EQUAL_STRING("abc", obu::chunkText(text, 1).c_str());
    TEST_ASSERT_EQUAL_STRING("", obu::chunkText(text, 2).c_str());
    TEST_ASSERT_EQUAL_STRING("", obu::chunkText("", 0).c_str());
}

// -----------------------------------------------------------------------------
// Event log
// -----------------------------------------------------------------------------

static void test_event_log_formats_and_rings(void)
{
    double now = 1.234;
    std::vector<std::string> seen;
    obu::EventLog log(
        [&now]() { return now; },
        3,
        [&seen](const std::string &entry) { seen.push_back(entry); });

    log.add("one");
    now = 2.5;
    log.add("two");
    log.add("three");
    log.add("four");

    TEST_ASSERT_EQUAL_UINT(4, seen.size());
    TEST_ASSERT_EQUAL_STRING("[1.23s] one", seen[0].c_str());

    TEST_ASSERT_EQUAL_UINT(3, log.entries().size());
    TEST_ASSERT_EQUAL_STRING("[2.50s] two", log.entries()[0].c_str());
    TEST_ASSERT_EQUAL_STRING("[2.50s] four", log.entries()[2].c_str());

    TEST_ASSERT_EQUAL_STRING(
        "[2.50s] two\n[2.50s] three\n[2.50s] four\n",
        log.dump().c_str());

    log.clear();
    TEST_ASSERT_EQUAL_UINT(0, log.entries().size());
}

// -----------------------------------------------------------------------------
// Telemetry transmitter
// -----------------------------------------------------------------------------

static void test_broadcast_encrypts_and_chunks_every_field(void)
{
    obu::TelemetryState state;
    state.radioOnline = true;
    state.patientInfo = "P";
    state.criticality = "C";
    state.clinicalReqs.clear();
    state.location = "Loc";
    state.destination = "A-DESTINATION-NAME-LONGER-THAN-FIFTY-CHARACTERS-TO-FORCE-FIVE-CHUNKS";
    state.scale = "Scale";
    state.status = "Status";
    state.sos = "EMERGENCY SOS ACTIVE";
    state.originCoords = "1,2";
    state.destCoords = "3,4";

    std::vector<obu::EncryptedPerimeterPacket> sent;
    std::vector<uint32_t> controlNonces;
    std::vector<uint8_t> emergencyStates;
    int burstStarts = 0;
    int burstEnds = 0;
    int delays = 0;

    obu::TelemetryTransmitter tx(
        state,
        [&sent](const obu::EncryptedPerimeterPacket &pkt)
        {
            sent.push_back(pkt);
            return true;
        },
        [&](uint8_t out[16], uint32_t nonce, uint8_t emergencyState)
        {
            std::memset(out, 0, 16);
            controlNonces.push_back(nonce);
            emergencyStates.push_back(emergencyState);
        },
        [&burstStarts]() { burstStarts++; },
        [&burstEnds]() { burstEnds++; },
        [&delays]() { delays++; });

    tx.broadcast();

    // 1 (location) + 5 (long destination) + 3 (20-byte SOS) + 5 single-chunk
    // fields = 14 frames.
    TEST_ASSERT_EQUAL_UINT(14, sent.size());
    TEST_ASSERT_EQUAL_UINT(14, controlNonces.size());
    TEST_ASSERT_EQUAL_UINT(14, emergencyStates.size());
    TEST_ASSERT_EQUAL_UINT(1, state.txBurstCount);
    TEST_ASSERT_EQUAL_UINT32(1001, controlNonces.front());
    TEST_ASSERT_EQUAL_UINT32(1014, controlNonces.back());
    TEST_ASSERT_EQUAL_UINT32(1014, state.rollingNonce);
    TEST_ASSERT_EQUAL_INT(1, burstStarts);
    TEST_ASSERT_EQUAL_INT(1, burstEnds);
    TEST_ASSERT_EQUAL_INT(14, delays);

    TEST_ASSERT_EQUAL_UINT8(1, sent[0].field_id);
    TEST_ASSERT_EQUAL_UINT8(0, sent[0].chunk_idx);
    TEST_ASSERT_EQUAL_UINT32(1001, sent[0].rolling_nonce);
    TEST_ASSERT_EQUAL_MEMORY("Loc", sent[0].text_chunk, 3);

    size_t destFrames = 0;
    for (const auto &pkt : sent)
    {
        if (pkt.field_id == 2)
        {
            TEST_ASSERT_EQUAL_UINT8(destFrames, pkt.chunk_idx);
            destFrames++;
        }
        TEST_ASSERT_EQUAL_HEX8(1, emergencyStates[&pkt - sent.data()]);
    }
    TEST_ASSERT_EQUAL_UINT(5, destFrames);

    TEST_ASSERT_EQUAL_MEMORY("A-DESTINAT", sent[1].text_chunk, 10);
    TEST_ASSERT_EQUAL_MEMORY("ION-NAME-L", sent[2].text_chunk, 10);

    bool sawCombinedCriticality = false;
    for (const auto &pkt : sent)
    {
        if (pkt.field_id == 4)
        {
            sawCombinedCriticality = true;
            TEST_ASSERT_EQUAL_MEMORY("P | C", pkt.text_chunk, 5);
        }
    }
    TEST_ASSERT_TRUE(sawCombinedCriticality);
}

static void test_emergency_codes_offline_and_empty_field(void)
{
    obu::TelemetryState state;
    state.radioOnline = true;
    state.sos = "STANDBY";

    std::vector<obu::EncryptedPerimeterPacket> sent;
    std::vector<uint8_t> emergencyStates;

    obu::TelemetryTransmitter tx(
        state,
        [&sent](const obu::EncryptedPerimeterPacket &pkt)
        {
            sent.push_back(pkt);
            return true;
        },
        [&emergencyStates](uint8_t out[16], uint32_t, uint8_t emergencyState)
        {
            std::memset(out, 0, 16);
            emergencyStates.push_back(emergencyState);
        });

    TEST_ASSERT_TRUE(tx.sendField(9, ""));
    TEST_ASSERT_EQUAL_UINT(1, sent.size());
    TEST_ASSERT_EQUAL_UINT8(9, sent[0].field_id);
    TEST_ASSERT_EQUAL_UINT8(0, sent[0].chunk_idx);
    for (size_t i = 0; i < obu::kTextChunkSize; ++i)
    {
        TEST_ASSERT_EQUAL_HEX8(0, sent[0].text_chunk[i]);
    }
    TEST_ASSERT_EQUAL_HEX8(0, emergencyStates.back());

    state.isStuck = true;
    TEST_ASSERT_TRUE(tx.sendField(1, "x"));
    TEST_ASSERT_EQUAL_HEX8(2, emergencyStates.back());

    state.isStuck = false;
    state.sos = "EMERGENCY SOS ACTIVE";
    TEST_ASSERT_TRUE(tx.sendField(1, "x"));
    TEST_ASSERT_EQUAL_HEX8(1, emergencyStates.back());

    sent.clear();
    emergencyStates.clear();
    state.radioOnline = false;
    tx.broadcast();
    TEST_ASSERT_EQUAL_UINT(0, sent.size());
    TEST_ASSERT_EQUAL_UINT(0, emergencyStates.size());
    TEST_ASSERT_EQUAL_UINT(1, state.txBurstCount);
    TEST_ASSERT_FALSE(tx.sendField(1, "x"));
}

// -----------------------------------------------------------------------------
// CLI
// -----------------------------------------------------------------------------

struct CliHarness
{
    obu::TelemetryState state;
    obu::EventLog log;
    int broadcasts = 0;
    int mutes = 0;
    int stations = 2;
    uint32_t lastAesNonce = 0;
    std::vector<obu::PaLevel> appliedPa;
    std::vector<std::string> logSink;
    obu::AesTestResult aesResult;
    obu::CliDeps deps;
    std::unique_ptr<obu::ObuCli> cli;

    CliHarness()
        : log([]() { return 0.0; }, 20,
              [this](const std::string &entry) { logSink.push_back(entry); })
    {
        deps.stationCount = [this]() { return stations; };
        deps.broadcast = [this]() { broadcasts++; };
        deps.applyPaLevel = [this](obu::PaLevel level) { appliedPa.push_back(level); };
        deps.muteBuzzer = [this]() { mutes++; };
        deps.aesTest = [this](uint32_t nonce)
        {
            lastAesNonce = nonce;
            obu::AesTestResult result = aesResult;
            result.nonce = nonce;
            return result;
        };
        cli = std::make_unique<obu::ObuCli>(state, log, deps);
    }

    std::string run(const std::string &command)
    {
        return cli->execute(command);
    }
};

static void test_cli_help_and_unknown_command(void)
{
    CliHarness h;

    const std::string help = h.run("  help  ");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, help.find("Available OBU Shell Commands:"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, help.find("aes test"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, help.find("backend status"));

    TEST_ASSERT_EQUAL_STRING("", h.run("").c_str());
    TEST_ASSERT_EQUAL_STRING("", h.run("clear").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "bash: bogus: command not found (type 'help' for OBU commands)",
        h.run("bogus").c_str());
}

static void test_cli_status_and_pa_control(void)
{
    CliHarness h;
    h.state.radioOnline = true;
    h.state.rollingNonce = 1500;
    h.state.txBurstCount = 7;
    h.state.patientInfo = "P-202 | F/32 | Trauma";
    h.state.location = "Somewhere";
    h.state.originCoords = "12.1,77.2";

    const std::string status = h.run("status");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.find("=== OBU NODE 1"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.find("ONLINE (nRF24L01+ Ch 88)"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.find("Nonce Seq   : #1500 (Bursts: 7)"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.find("P-202 | F/32 | Trauma"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.find("Origin      : Somewhere [12.1,77.2]"));

    TEST_ASSERT_EQUAL_STRING(
        "OK: RF Perimeter Power set to PA_MAX (+20 dBm / 303m Urban)",
        h.run("pa 3").c_str());
    TEST_ASSERT_TRUE(h.state.paLevel == obu::PaLevel::Max);
    TEST_ASSERT_EQUAL_UINT(1, h.appliedPa.size());
    TEST_ASSERT_TRUE(h.appliedPa[0] == obu::PaLevel::Max);

    TEST_ASSERT_EQUAL_STRING(
        "OK: RF Perimeter Power set to PA_LOW (+6 dBm / 120m)",
        h.run("Pa LoW").c_str());
    TEST_ASSERT_TRUE(h.state.paLevel == obu::PaLevel::Low);
    TEST_ASSERT_EQUAL_UINT(2, h.appliedPa.size());

    TEST_ASSERT_EQUAL_STRING("Usage: pa <0|1|2|3>", h.run("pa 9").c_str());

    h.state.radioOnline = false;
    TEST_ASSERT_EQUAL_STRING(
        "OK: RF Perimeter Power set to PA_MIN (0 dBm / Foil Tabletop)",
        h.run("pa min").c_str());
    TEST_ASSERT_EQUAL_UINT(2, h.appliedPa.size());

    TEST_ASSERT_NOT_EQUAL(std::string::npos,
                          h.log.dump().find("RF PA_LEVEL updated -> PA_MIN"));
}

static void test_cli_sos_siren_and_stuck(void)
{
    CliHarness h;
    h.state.sos = "STANDBY";
    h.state.isStuck = true;

    TEST_ASSERT_EQUAL_STRING(
        "OK: EMERGENCY SOS ACTIVE (Broadcasting preemption frames)",
        h.run("sos on").c_str());
    TEST_ASSERT_EQUAL_STRING("EMERGENCY SOS ACTIVE", h.state.sos.c_str());
    TEST_ASSERT_EQUAL_INT(1, h.broadcasts);

    TEST_ASSERT_EQUAL_STRING("OK: SOS set to STANDBY", h.run("sos 0").c_str());
    TEST_ASSERT_EQUAL_STRING("STANDBY", h.state.sos.c_str());
    TEST_ASSERT_FALSE(h.state.isStuck);
    TEST_ASSERT_EQUAL_INT(2, h.broadcasts);

    TEST_ASSERT_EQUAL_STRING("Usage: sos <on|off>", h.run("sos maybe").c_str());

    TEST_ASSERT_EQUAL_STRING(
        "OK: OBU Buzzer Siren MUTED (Red/Blue strobe LEDs remain active)",
        h.run("siren off").c_str());
    TEST_ASSERT_FALSE(h.state.sirenEnabled);
    TEST_ASSERT_EQUAL_INT(1, h.mutes);

    TEST_ASSERT_EQUAL_STRING("OK: OBU Buzzer Siren UNMUTED", h.run("siren on").c_str());
    TEST_ASSERT_TRUE(h.state.sirenEnabled);

    TEST_ASSERT_EQUAL_STRING("Usage: siren <on|off>", h.run("siren x").c_str());

    TEST_ASSERT_EQUAL_STRING(
        "ALERT: Out-of-Radio-Perimeter Bottleneck Advisory transmitted!",
        h.run("stuck on").c_str());
    TEST_ASSERT_TRUE(h.state.isStuck);
    TEST_ASSERT_EQUAL_STRING("STUCK: OUT-OF-PERIMETER GRIDLOCK", h.state.status.c_str());
    TEST_ASSERT_EQUAL_INT(3, h.broadcasts);

    TEST_ASSERT_EQUAL_STRING("OK: Resumed normal transit status", h.run("stuck off").c_str());
    TEST_ASSERT_FALSE(h.state.isStuck);
    TEST_ASSERT_EQUAL_STRING("In Transit - Approaching Perimeter", h.state.status.c_str());
    TEST_ASSERT_EQUAL_INT(4, h.broadcasts);
}

static void test_cli_gps_patient_and_destination(void)
{
    CliHarness h;

    TEST_ASSERT_EQUAL_STRING(
        "OK: OBU GPS updated to [12.9570, 77.6950]",
        h.run("gps 12.9570, 77.6950").c_str());
    TEST_ASSERT_EQUAL_STRING("12.9570, 77.6950", h.state.originCoords.c_str());
    TEST_ASSERT_EQUAL_INT(1, h.broadcasts);

    TEST_ASSERT_EQUAL_STRING(
        "Usage: gps <lat,lng> (e.g. gps 12.9570, 77.6950)",
        h.run("gps nope").c_str());
    TEST_ASSERT_EQUAL_INT(1, h.broadcasts);

    TEST_ASSERT_EQUAL_STRING(
        "OK: Patient triage updated to 'P-202 | F/32 | Trauma'",
        h.run("patient P-202 | F/32 | Trauma").c_str());
    TEST_ASSERT_EQUAL_STRING("P-202 | F/32 | Trauma", h.state.patientInfo.c_str());

    TEST_ASSERT_EQUAL_STRING(
        "bash: patient: command not found (type 'help' for OBU commands)",
        h.run("patient   ").c_str());

    TEST_ASSERT_EQUAL_STRING("OK: Destination set to 'HAL Hospital'",
                             h.run("dest HAL Hospital").c_str());
    TEST_ASSERT_EQUAL_STRING("HAL Hospital", h.state.destination.c_str());
    TEST_ASSERT_EQUAL_STRING(
        "bash: dest: command not found (type 'help' for OBU commands)",
        h.run("dest ").c_str());

    TEST_ASSERT_EQUAL_INT(3, h.broadcasts);
}

static void test_cli_aes_dmesg_and_backend(void)
{
    CliHarness h;

    h.aesResult.passed = true;
    h.aesResult.cipher[0] = 0xAA;
    h.aesResult.cipher[1] = 0xBB;
    h.aesResult.cipher[2] = 0xCC;
    h.aesResult.cipher[3] = 0xDD;
    h.aesResult.cipher[14] = 0x11;
    h.aesResult.cipher[15] = 0x22;

    TEST_ASSERT_EQUAL_STRING(
        "AES-128 Hardware Self-Test: PASSED [SALT+SIG VERIFIED]\n"
        "Sample Ciphertext: 0xAABBCCDD...1122 (Nonce #1001)",
        h.run("aes test").c_str());
    TEST_ASSERT_EQUAL_UINT32(1001, h.lastAesNonce);

    h.aesResult.passed = false;
    const std::string failed = h.run("aes test");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, failed.find("FAILED"));

    h.log.add("event one");
    h.log.add("event two");
    const std::string dmesg = h.run("dmesg");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, dmesg.find("[0.00s] event one"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, dmesg.find("[0.00s] event two"));

    h.stations = 3;
    TEST_ASSERT_EQUAL_STRING(
        "[BACKEND BRIDGE] OBU Wi-Fi AP Active @ 192.168.4.1 | Clients connected: 3\n"
        "Telemetry queued for Void Linux Backend Relay (UDP/HTTP Sync Ready).",
        h.run("backend status").c_str());
}

static void test_cli_json_set_lights_ping_and_save(void)
{
    CliHarness h;
    int pings = 0;
    int saves = 0;
    int radioApplies = 0;
    h.deps.sendPing = [&pings]() { pings++; };
    h.deps.saveConfig = [&saves]() { saves++; };
    h.deps.applyRadioConfig = [&radioApplies]() { radioApplies++; };
    h.cli = std::make_unique<obu::ObuCli>(h.state, h.log, h.deps);

    TEST_ASSERT_EQUAL_STRING(
        "",
        h.run("JSON:{\"location\": \"MG Road\", \"destination\": \"Apollo\", "
              "\"vitals\": \"HR 130\", \"sos\": \"STANDBY\", \"is_stuck\": true}")
            .c_str());
    TEST_ASSERT_EQUAL_STRING("MG Road", h.state.location.c_str());
    TEST_ASSERT_EQUAL_STRING("Apollo", h.state.destination.c_str());
    TEST_ASSERT_EQUAL_STRING("HR 130", h.state.patientInfo.c_str());
    TEST_ASSERT_EQUAL_STRING("STANDBY", h.state.sos.c_str());
    TEST_ASSERT_TRUE(h.state.isStuck);

    // JSON light_mode overrides sos and applies hardware mode
    int ledsOff = 0;
    h.deps.turnOffLeds = [&ledsOff]() { ledsOff++; };
    h.cli = std::make_unique<obu::ObuCli>(h.state, h.log, h.deps);
    TEST_ASSERT_EQUAL_STRING("", h.run("JSON:{\"light_mode\":\"OFF\"}").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Off);
    TEST_ASSERT_FALSE(h.state.strobeEnabled);
    TEST_ASSERT_FALSE(h.state.sirenEnabled);
    TEST_ASSERT_EQUAL_STRING("STANDBY", h.state.sos.c_str());
    TEST_ASSERT_EQUAL_INT(1, ledsOff);

    TEST_ASSERT_EQUAL_STRING("OK: Hardware Light/Siren Mode -> FLOOD", h.run("mode flood").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Flood);
    TEST_ASSERT_TRUE(h.state.strobeEnabled);
    TEST_ASSERT_TRUE(h.state.sirenEnabled);
    TEST_ASSERT_EQUAL_STRING("EMERGENCY SOS ACTIVE", h.state.sos.c_str());
    TEST_ASSERT_EQUAL_INT(1, h.broadcasts);

    // Turning mode off then re-engaging sos on restores Strobe mode
    TEST_ASSERT_EQUAL_STRING("OK: Hardware Light/Siren Mode -> OFF", h.run("mode off").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Off);
    TEST_ASSERT_EQUAL_STRING(
        "OK: EMERGENCY SOS ACTIVE (Broadcasting preemption frames)",
        h.run("sos on").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Strobe);

    // Wi-Fi CLI commands
    int wifiConnects = 0;
    h.deps.wifiConnect = [&wifiConnects]() { wifiConnects++; return std::string("[WIFI] Connected"); };
    h.deps.isWifiConnected = []() { return true; };
    h.deps.wifiIp = []() { return std::string("192.168.1.42"); };
    h.cli = std::make_unique<obu::ObuCli>(h.state, h.log, h.deps);
    h.state.wifiSsid = "AmbulanceNet";
    TEST_ASSERT_EQUAL_STRING("[WIFI] Connected", h.run("wifi connect").c_str());
    TEST_ASSERT_EQUAL_INT(1, wifiConnects);
    TEST_ASSERT_EQUAL_STRING(
        "[WIFI] Connected to AmbulanceNet | [WIFI-IP] http://192.168.1.42",
        h.run("wifi status").c_str());

    TEST_ASSERT_EQUAL_STRING("OK: ambId=KA-02-ALS-09", h.run("set id KA-02-ALS-09").c_str());
    TEST_ASSERT_EQUAL_STRING("OK: rfChannel=92", h.run("set ch 92").c_str());
    TEST_ASSERT_EQUAL_INT(1, radioApplies);
    TEST_ASSERT_EQUAL_STRING("Usage: set ch <1..125>", h.run("set ch abc").c_str());
    TEST_ASSERT_EQUAL_STRING("OK: beaconMs=500", h.run("set beacon 500").c_str());
    TEST_ASSERT_EQUAL_STRING("Usage: set beacon <100..2000>", h.run("set beacon xyz").c_str());

    TEST_ASSERT_EQUAL_STRING("OK: Lightbar Mode -> OFF", h.run("lights off").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Off);
    TEST_ASSERT_FALSE(h.state.strobeEnabled);
    TEST_ASSERT_EQUAL_STRING("OK: Strobe=ON", h.run("lights on").c_str());
    TEST_ASSERT_TRUE(h.state.strobeEnabled);
    TEST_ASSERT_EQUAL_STRING("OK: Lightbar Mode -> FLOOD", h.run("lights flood").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Flood);
    TEST_ASSERT_EQUAL_STRING("OK: Lightbar Mode -> STROBE", h.run("lights strobe").c_str());
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Strobe);

    const std::string pong = h.run("ping");
    TEST_ASSERT_EQUAL_INT(1, pings);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, pong.find("PONG [OBU TX]"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, pong.find("Ch 92"));

    TEST_ASSERT_EQUAL_STRING("OK: Saved to NVS Flash", h.run("save").c_str());
    TEST_ASSERT_EQUAL_INT(1, saves);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("logs").find("saved to NVS"));

    // Broker mode, RSU host URL, and stuck HTTP sync
    int rsuSyncs = 0;
    bool lastSyncedStuck = false;
    h.deps.syncRsuHost = [&rsuSyncs, &lastSyncedStuck](bool st) {
        rsuSyncs++;
        lastSyncedStuck = st;
    };
    h.cli = std::make_unique<obu::ObuCli>(h.state, h.log, h.deps);

    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("mode host").find("HOST"));
    TEST_ASSERT_EQUAL_STRING("HOST", h.state.brokerMode.c_str());
    TEST_ASSERT_EQUAL_STRING("OK: rsuHostUrl=http://192.168.1.45", h.run("set rsuip http://192.168.1.45").c_str());

    h.state.isStuck = false;
    h.run("{\"is_stuck\":true}");
    TEST_ASSERT_TRUE(h.state.isStuck);
    TEST_ASSERT_EQUAL_INT(1, rsuSyncs);
    TEST_ASSERT_TRUE(lastSyncedStuck);

    h.run("stuck off");
    TEST_ASSERT_FALSE(h.state.isStuck);
    TEST_ASSERT_EQUAL_INT(2, rsuSyncs);
    TEST_ASSERT_FALSE(lastSyncedStuck);

    // sos off after stuck on also clears stuck on the RSU
    h.run("stuck on");
    TEST_ASSERT_TRUE(h.state.isStuck);
    TEST_ASSERT_EQUAL_INT(3, rsuSyncs);
    TEST_ASSERT_TRUE(lastSyncedStuck);
    h.run("sos off");
    TEST_ASSERT_FALSE(h.state.isStuck);
    TEST_ASSERT_EQUAL_INT(4, rsuSyncs);
    TEST_ASSERT_FALSE(lastSyncedStuck);

    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("wifi scan").find("[WIFI-SCAN]"));

    TEST_ASSERT_EQUAL_STRING("OK: severityLevel=5", h.run("severity 9").c_str());
    TEST_ASSERT_EQUAL_UINT8(5, h.state.severityLevel);
    TEST_ASSERT_EQUAL_STRING("OK: severityLevel=1", h.run("severity 0").c_str());
    TEST_ASSERT_EQUAL_UINT8(1, h.state.severityLevel);
    TEST_ASSERT_EQUAL_STRING("Usage: severity <1..5>", h.run("severity abc").c_str());

    // Voice/UI patient slot presets & clinical requirements
    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("patient 1").find("STEMI"));
    TEST_ASSERT_EQUAL_UINT8(1, h.state.activePatient);
    TEST_ASSERT_EQUAL_UINT8(5, h.state.severityLevel);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("req add Ventricular Assist").find("Ventricular Assist"));
    TEST_ASSERT_EQUAL(std::string::npos, h.run("req remove Ventricular Assist").find("Ventricular Assist"));
    h.run("{\"protocols\":\"Burn Unit\",\"severity\":3,\"patient_slot\":2,\"lights\":\"flood\"}");
    TEST_ASSERT_EQUAL_STRING("Burn Unit", h.state.clinicalReqs.c_str());
    TEST_ASSERT_EQUAL_UINT8(3, h.state.severityLevel);
    TEST_ASSERT_EQUAL_UINT8(2, h.state.activePatient);
    TEST_ASSERT_TRUE(h.state.lightMode == obu::LightMode::Flood);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, h.run("wifi mister").find("[WIFI]"));
    TEST_ASSERT_EQUAL_STRING(".xlsx", h.state.wifiSsid.c_str());
    TEST_ASSERT_EQUAL_STRING("http://192.168.4.1", h.state.rsuHostUrl.c_str());
}

static void test_web_ui_escapes_html_and_hides_password(void)
{
    obu::TelemetryState state;
    state.ambId = "AMB'<script>";
    state.wifiSsid = "Net&\"1\"";
    state.wifiPass = "super_secret_pw";

    state.rsuHostUrl = "http://gcor-rsu.local";
    const std::string html = obu::renderConfigGuiHtml(state);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, html.find("AMB&#39;&lt;script&gt;"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, html.find("Net&amp;&quot;1&quot;"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, html.find("name='rsuip'"));
    TEST_ASSERT_EQUAL(std::string::npos, html.find("super_secret_pw"));
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    UNITY_BEGIN();
    RUN_TEST(test_packet_is_exactly_one_rf_frame);
    RUN_TEST(test_control_block_layout);
    RUN_TEST(test_chunk_count_preserves_firmware_behavior);
    RUN_TEST(test_chunk_text);
    RUN_TEST(test_event_log_formats_and_rings);
    RUN_TEST(test_broadcast_encrypts_and_chunks_every_field);
    RUN_TEST(test_emergency_codes_offline_and_empty_field);
    RUN_TEST(test_cli_help_and_unknown_command);
    RUN_TEST(test_cli_status_and_pa_control);
    RUN_TEST(test_cli_sos_siren_and_stuck);
    RUN_TEST(test_cli_gps_patient_and_destination);
    RUN_TEST(test_cli_aes_dmesg_and_backend);
    RUN_TEST(test_cli_json_set_lights_ping_and_save);
    RUN_TEST(test_web_ui_escapes_html_and_hides_password);
    return UNITY_END();
}
