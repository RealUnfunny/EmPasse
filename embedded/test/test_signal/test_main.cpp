#include <unity.h>

#include "obu_control_block.h"
#include "rsu_cli.h"
#include "rsu_config.h"
#include "rsu_crypto.h"
#include "rsu_phase_fsm.h"
#include "rsu_telemetry.h"
#include "wifi_json_util.h"

#include <cstddef>
#include <cstring>
#include <string>

void setUp(void)
{
}

void tearDown(void)
{
}

static void test_rsu_packet_layout(void)
{
    TEST_ASSERT_EQUAL_UINT(32, sizeof(rsu::EncryptedPerimeterPacket));
    TEST_ASSERT_EQUAL_UINT(0, offsetof(rsu::EncryptedPerimeterPacket, rolling_nonce));
    TEST_ASSERT_EQUAL_UINT(4, offsetof(rsu::EncryptedPerimeterPacket, cipher_block));
    TEST_ASSERT_EQUAL_UINT(20, offsetof(rsu::EncryptedPerimeterPacket, field_id));
    TEST_ASSERT_EQUAL_UINT(21, offsetof(rsu::EncryptedPerimeterPacket, chunk_idx));
    TEST_ASSERT_EQUAL_UINT(22, offsetof(rsu::EncryptedPerimeterPacket, text_chunk));
}

static void test_rsu_replay_protection_and_reboot_reset(void)
{
    // Monotonic increase is accepted
    TEST_ASSERT_FALSE(rsu::isReplayNonce(1001, 1000));
    // Exact duplicate or older nonce is rejected
    TEST_ASSERT_TRUE(rsu::isReplayNonce(1000, 1000));
    TEST_ASSERT_TRUE(rsu::isReplayNonce(999, 1000));
    // Old replay >300 behind must still be rejected (fixes old <300 bug)
    TEST_ASSERT_TRUE(rsu::isReplayNonce(1500, 2000));
    // OBU reboot reset into [1000..1050] after exceeding 1050 is allowed once
    TEST_ASSERT_FALSE(rsu::isReplayNonce(1001, 2000));
    // Immediate replay of 1001 after reset is rejected
    TEST_ASSERT_TRUE(rsu::isReplayNonce(1001, 1001));
    // Within 1500ms stream window, older nonce is rejected; after >1500ms timeout it resyncs
    TEST_ASSERT_TRUE(rsu::isReplayNonce(1500, 2000, 5000, 4000));
    TEST_ASSERT_FALSE(rsu::isReplayNonce(1001, 2000, 6000, 4000));
}

static void test_rsu_verifies_obu_control_plaintext(void)
{
    uint8_t plain[16];
    obu::buildControlPlaintext(rsu::kAuthSalt, 0x00001234, 2, 5, plain);

    uint8_t emerg = 0;
    TEST_ASSERT_TRUE(rsu::verifyControlPlaintext(plain, 0x00001234, emerg));
    TEST_ASSERT_EQUAL_UINT8(2, emerg);

    // Wrong nonce rejected
    TEST_ASSERT_FALSE(rsu::verifyControlPlaintext(plain, 0x00001235, emerg));

    // Corrupted signature rejected
    plain[15] = '2';
    TEST_ASSERT_FALSE(rsu::verifyControlPlaintext(plain, 0x00001234, emerg));
}

static void test_rsu_telemetry_reassembly_and_json(void)
{
    rsu::RsuTelemetryStore store;

    // Multi-chunk location: intermediate 10-byte chunk does not commit until final chunk
    TEST_ASSERT_EQUAL_UINT8(0, store.reassembleField(1, 0, "HAL Old Ai"));
    TEST_ASSERT_EQUAL_STRING("HAL Old Airport Rd", store.location);
    TEST_ASSERT_EQUAL_UINT8(0, store.reassembleField(1, 1, "rport Rd\0\0"));
    TEST_ASSERT_EQUAL_STRING("HAL Old Airport Rd", store.location);

    // Partial chunk 0 clears old trailing chunk 1 but waits for final chunk 1
    TEST_ASSERT_EQUAL_UINT8(0, store.reassembleField(1, 0, "0123456789"));
    TEST_ASSERT_EQUAL_STRING("HAL Old Airport Rd", store.location);
    TEST_ASSERT_EQUAL_UINT8(0, store.reassembleField(1, 1, "ABC\0\0\0\0\0\0\0"));
    TEST_ASSERT_EQUAL_STRING("0123456789ABC", store.location);

    // Short chunk 0 clears old trailing chunk 1
    TEST_ASSERT_EQUAL_UINT8(0, store.reassembleField(1, 0, "MG Road\0\0\0"));
    TEST_ASSERT_EQUAL_STRING("MG Road", store.location);

    // Ping field returns 9 without overwriting location
    TEST_ASSERT_EQUAL_UINT8(9, store.reassembleField(9, 0, "PING_RSU\0\0"));
    TEST_ASSERT_EQUAL_STRING("MG Road", store.location);

    // JSON sanitization of quotes/newlines
    std::strcpy(store.destination, "St. \"John\"\nHospital");
    char json[512];
    const int len = store.formatTelemetryJson(
        json, sizeof(json), false, true, true,
        rsu::TrafficPhase::PreemptGreen, 1042, 12);
    TEST_ASSERT_TRUE(len > 0);
    const std::string js(json);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"type\":\"RSU_TELEMETRY\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"rsu_id\":\"RSU-HAL-01\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"destination\":\"St. 'John' Hospital\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"phase\":\"PREEMPT_GREEN\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"broker_mode\":\"SERVER\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"rsu_ip\":\"0.0.0.0\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"ambulance_id\":\"KA-01-ALS-01\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"nonce\":1042"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, js.find("\"seq\":12"));

    // Telemetry fingerprint deduplication
    TEST_ASSERT_TRUE(store.shouldEmitTelemetry(false, false, true, true, rsu::TrafficPhase::PreemptGreen));
    TEST_ASSERT_FALSE(store.shouldEmitTelemetry(false, false, true, true, rsu::TrafficPhase::PreemptGreen));
    TEST_ASSERT_TRUE(store.shouldEmitTelemetry(true, false, true, true, rsu::TrafficPhase::PreemptGreen));
    TEST_ASSERT_TRUE(store.shouldEmitTelemetry(false, false, true, true, rsu::TrafficPhase::NormalRed));
    store.reassembleField(1, 0, "Indiranaga");
    store.reassembleField(1, 1, "r\0\0\0\0\0\0\0\0\0");
    TEST_ASSERT_TRUE(store.shouldEmitTelemetry(false, false, true, true, rsu::TrafficPhase::NormalRed));
}

static void test_rsu_phase_fsm_preemption_stuck_and_backend_green(void)
{
    rsu::PhaseController fsm;
    fsm.phaseStartTime = 0;

    // Normal cycle: Red -> Green -> Yellow -> Red
    TEST_ASSERT_TRUE(fsm.tick(4000).phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalGreen);
    TEST_ASSERT_TRUE(fsm.tick(8000).phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);
    TEST_ASSERT_TRUE(fsm.tick(10000).phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalRed);

    // RPD=false ignored when gate enabled
    fsm.onPacketVerified(1, false, 10100);
    fsm.onPacketVerified(1, false, 10200);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);

    // 2 hits with RPD=true enters PreemptYellowClear -> PreemptGreen (with keepalive within 2.2s watchdog)
    fsm.onPacketVerified(1, true, 10300);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    const auto enter = fsm.onPacketVerified(1, true, 10400);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(enter.phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::PreemptYellowClear);

    fsm.onPacketVerified(1, true, 11600);
    TEST_ASSERT_TRUE(fsm.tick(10400 + rsu::kYellowClearanceMs).phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::PreemptGreen);
    TEST_ASSERT_TRUE(fsm.shouldSoundSiren());

    // Stuck alert while already inside perimeter transitions to StuckHoldRed
    const auto stuck = fsm.onPacketVerified(2, true, 13000);
    TEST_ASSERT_TRUE(stuck.phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::StuckHoldRed);
    TEST_ASSERT_FALSE(fsm.shouldSoundSiren());

    // Watchdog timeout exits preemption to NormalYellow
    const auto wd = fsm.tick(13000 + rsu::kWatchdogTimeoutMs + 1);
    TEST_ASSERT_TRUE(wd.phaseChanged);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);

    // Immediate preemption release when OBU switches Lights Off (emergState == 0)
    fsm.onPacketVerified(1, true, 20000);
    fsm.onPacketVerified(1, true, 20100);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    const auto rel = fsm.onPacketVerified(0, true, 20200);
    TEST_ASSERT_TRUE(rel.phaseChanged);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);

    // Backend green when outside range sets manualPhaseLock & waits for entry (times out after kMaxPreemptMs)
    fsm.triggerBackendGreen(25000);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::BackendForcedGreen);
    TEST_ASSERT_TRUE(fsm.manualPhaseLock);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_FALSE(fsm.stuckAmbulanceEnteredPerimeter);
    TEST_ASSERT_FALSE(fsm.tick(25000 + rsu::kBackendGreenDurationMs).phaseChanged);
    const auto timeoutExit = fsm.tick(25000 + rsu::kMaxPreemptMs + 1);
    TEST_ASSERT_TRUE(timeoutExit.phaseChanged);
    TEST_ASSERT_FALSE(fsm.manualPhaseLock);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);

    // Backend green while outside -> ambulance enters RF perimeter -> weak RPD=0 packets don't block exit -> auto-restores
    fsm.triggerBackendGreen(26000, true);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    fsm.onPacketVerified(1, true, 26300);
    fsm.onPacketVerified(1, true, 26500);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.stuckAmbulanceEnteredPerimeter);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::BackendForcedGreen);
    // RPD=0 packet once outside -64 dBm perimeter does not refresh lastPerimeterRxTime
    fsm.onPacketVerified(1, false, 27000);
    const auto autoExit = fsm.tick(26500 + rsu::kPerimeterExitMs + 1);
    TEST_ASSERT_TRUE(autoExit.phaseChanged);
    TEST_ASSERT_FALSE(fsm.manualPhaseLock);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_FALSE(fsm.hostStuckOverride);
    TEST_ASSERT_FALSE(fsm.stuckAmbulanceEnteredPerimeter);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);

    // Cooldown prevents immediate re-preemption within 8s of PASS-COMPLETE
    fsm.onPacketVerified(1, true, 31000);
    fsm.onPacketVerified(1, true, 31100);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);

    // After 8s cooldown, backend green even when ambulance was previously inside RF range resets entry tracking
    // and requires fresh 2-hit approach + exit before auto-restoring
    fsm.onPacketVerified(1, true, 40000);
    fsm.onPacketVerified(1, true, 40100);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    fsm.triggerBackendGreen(40200, true);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_FALSE(fsm.stuckAmbulanceEnteredPerimeter);
    TEST_ASSERT_FALSE(fsm.tick(40200 + rsu::kPerimeterExitMs + 1).phaseChanged);
    fsm.onPacketVerified(1, true, 44000);
    fsm.onPacketVerified(1, true, 44100);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.stuckAmbulanceEnteredPerimeter);
    const auto inRangeExit = fsm.tick(44100 + rsu::kPerimeterExitMs + 1);
    TEST_ASSERT_TRUE(inRangeExit.phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);
}

static void test_rsu_cli_commands_and_backend_target(void)
{
    rsu::RsuTelemetryStore store;
    rsu::PhaseController fsm;
    uint32_t now = 5000;
    int emits = 0;

    rsu::RsuCliDeps deps;
    deps.nowMs = [&now]() { return now; };
    deps.isRadioOnline = []() { return true; };
    deps.isOledReady = []() { return true; };
    deps.lastValidNonce = []() { return 1100u; };
    deps.validPacketCount = []() { return 5u; };
    deps.emitJson = [&emits]() { emits++; };

    rsu::RsuCli cli(store, fsm, deps);

    // Mismatched RSU ID is ignored
    const std::string ignored = cli.execute("BACKEND_GREEN:RSU-OTHER-99");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, ignored.find("Ignored"));
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalRed);

    // Matching RSU ID triggers backend green
    const std::string accepted = cli.execute("BACKEND_GREEN:RSU-HAL-01");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, accepted.find("SOLID GREEN"));
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::BackendForcedGreen);

    // Ambulance ID in BACKEND_GREEN updates ambUnitId and sets hostStuckOverride
    const std::string ambAccepted = cli.execute("BACKEND_GREEN:KA-01-ALS-99");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, ambAccepted.find("SOLID GREEN"));
    TEST_ASSERT_EQUAL_STRING("KA-01-ALS-99", store.ambUnitId);
    TEST_ASSERT_TRUE(fsm.hostStuckOverride);

    // RPD toggle & manual phase override
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("rpd off").find("DISABLED"));
    TEST_ASSERT_FALSE(fsm.useRpdPerimeterGate);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("phase red").find("SOLID RED"));
    TEST_ASSERT_TRUE(fsm.manualPhaseLock);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("phase auto").find("Autonomous"));
    TEST_ASSERT_FALSE(fsm.manualPhaseLock);

    // Mode switching & NVS/WiFi/Channel config commands
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("mode host").find("HOST"));
    TEST_ASSERT_EQUAL_STRING("HOST", store.brokerMode);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("mode server").find("SERVER"));
    TEST_ASSERT_EQUAL_STRING("SERVER", store.brokerMode);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("set ssid MyNet").find("MyNet"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("set ch 92").find("92"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("wifi scan").find("[WIFI-SCAN]"));
    TEST_ASSERT_TRUE(emits >= 6);
}

static void test_wifi_scan_json_formatting(void)
{
    const std::string emptyJson = gcor::formatWifiScanJson({});
    TEST_ASSERT_EQUAL_STRING("{\"wifi_scan\":true,\"networks\":[]}", emptyJson.c_str());

    const std::string errJson = gcor::formatWifiScanJson({}, -2);
    TEST_ASSERT_EQUAL_STRING("{\"wifi_scan\":true,\"error\":-2,\"networks\":[]}", errJson.c_str());

    const std::vector<gcor::WifiNetworkEntry> nets = {
        {"", -78, false},
        {"Hospital\"Net\\5G", -52, true},
    };
    const std::string json = gcor::formatWifiScanJson(nets);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, json.find("\"wifi_scan\":true"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, json.find("\"<Hidden Network>\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, json.find("\"Hospital\\\"Net\\\\5G\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, json.find("\"secure\":true"));
}

static void test_wifi_scan_dedupe_and_sort(void)
{
    std::vector<gcor::WifiNetworkEntry> nets = {
        {"", -40, false},
        {"CampusMesh", -74, false},
        {"GuestNet", -65, false},
        {"CampusMesh", -51, true},
        {"AlphaNet", -51, true},
    };
    gcor::dedupeAndSortWifiNetworks(nets);
    TEST_ASSERT_EQUAL_UINT(3, nets.size());
    TEST_ASSERT_EQUAL_STRING("AlphaNet", nets[0].ssid.c_str());
    TEST_ASSERT_EQUAL_INT(-51, nets[0].rssi);
    TEST_ASSERT_EQUAL_STRING("CampusMesh", nets[1].ssid.c_str());
    TEST_ASSERT_EQUAL_INT(-51, nets[1].rssi);
    TEST_ASSERT_TRUE(nets[1].secure);
    TEST_ASSERT_EQUAL_STRING("GuestNet", nets[2].ssid.c_str());
}

static void test_rsu_phase_fsm_max_preempt_and_rpd_expiry(void)
{
    rsu::PhaseController fsm;
    fsm.phaseStartTime = 0;

    // Enter preemption at t=1000..1100
    fsm.onPacketVerified(1, true, 1000);
    fsm.onPacketVerified(1, true, 1100);
    TEST_ASSERT_TRUE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.lastRpdHigh);

    // RPD expires in tick() after kRpdHoldMs without packets
    fsm.tick(1100 + rsu::kRpdHoldMs + 1);
    TEST_ASSERT_FALSE(fsm.lastRpdHigh);

    // Keep feeding packets past kMaxPreemptMs (with RPD off so it stays inside)
    fsm.useRpdPerimeterGate = false;
    fsm.onPacketVerified(1, false, 1100 + rsu::kYellowClearanceMs);
    fsm.tick(1100 + rsu::kYellowClearanceMs);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::PreemptGreen);

    // Refresh lastPerimeterRxTime right before max preempt expires
    const uint32_t maxAt = 1100 + rsu::kMaxPreemptMs + 1;
    fsm.lastPerimeterRxTime = maxAt;
    const auto expired = fsm.tick(maxAt);
    TEST_ASSERT_TRUE(expired.phaseChanged);
    TEST_ASSERT_FALSE(fsm.insidePerimeter);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);
}

static void test_rsu_cli_edge_cases(void)
{
    rsu::RsuTelemetryStore store;
    rsu::PhaseController fsm;
    rsu::RsuCliDeps deps;
    deps.nowMs = []() { return 1000u; };
    deps.isRadioOnline = []() { return false; };
    deps.lastValidNonce = []() { return 42u; };
    deps.validPacketCount = []() { return 3u; };
    deps.setRfChannel = [](uint8_t ch) { return "OK: ch=" + std::to_string(ch); };

    rsu::RsuCli cli(store, fsm, deps);

    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("help").find("wifi scan"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("status").find("Radio:ERR"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("ping").find("PONG"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("BACKEND_GREEN_BAD").find("Usage:"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("BACKEND_GREEN:ALL").find("SOLID GREEN"));
    TEST_ASSERT_EQUAL_STRING("OK: ch=1", cli.execute("set ch 0").c_str());
    TEST_ASSERT_EQUAL_STRING("OK: ch=125", cli.execute("set ch 200").c_str());
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("set id RSU-BLR-02").find("RSU-BLR-02"));
    TEST_ASSERT_EQUAL_STRING("RSU-BLR-02", store.rsuNodeId);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, cli.execute("foobar").find("Unknown command"));
}

static void test_rsu_relay_fsm(void)
{
    // Relay FSM: enters PreemptGreen, tracks ambulance crossing & exit
    rsu::PhaseController fsm;
    TEST_ASSERT_TRUE(fsm.onRelayReceived(1000));
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::PreemptGreen);
    fsm.onPacketVerified(1, true, 5000);
    fsm.onPacketVerified(1, true, 5100);
    TEST_ASSERT_TRUE(fsm.relayAmbulanceEntered);
    // Simulate exit from direct perimeter; relay watchdog restores NormalYellow
    fsm.insidePerimeter = false;
    const auto relayDone = fsm.tick(5100 + rsu::kWatchdogTimeoutMs + 1);
    TEST_ASSERT_TRUE(relayDone.phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);
    TEST_ASSERT_EQUAL_UINT32(0, fsm.relayTriggeredMs);

    // Relay timeout (kRelayHoldMs = 18s) without ambulance entering restores NormalYellow
    TEST_ASSERT_TRUE(fsm.onRelayReceived(10000));
    const auto relayTimeout = fsm.tick(10000 + rsu::kRelayHoldMs + 1);
    TEST_ASSERT_TRUE(relayTimeout.phaseChanged);
    TEST_ASSERT_TRUE(fsm.currentPhase == rsu::TrafficPhase::NormalYellow);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    UNITY_BEGIN();
    RUN_TEST(test_rsu_packet_layout);
    RUN_TEST(test_rsu_replay_protection_and_reboot_reset);
    RUN_TEST(test_rsu_verifies_obu_control_plaintext);
    RUN_TEST(test_rsu_telemetry_reassembly_and_json);
    RUN_TEST(test_rsu_phase_fsm_preemption_stuck_and_backend_green);
    RUN_TEST(test_rsu_cli_commands_and_backend_target);
    RUN_TEST(test_wifi_scan_json_formatting);
    RUN_TEST(test_wifi_scan_dedupe_and_sort);
    RUN_TEST(test_rsu_phase_fsm_max_preempt_and_rpd_expiry);
    RUN_TEST(test_rsu_cli_edge_cases);
    RUN_TEST(test_rsu_relay_fsm);
    return UNITY_END();
}
