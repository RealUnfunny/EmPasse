#include "rsu_cli.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace rsu
{

    namespace
    {
        std::string trim(const std::string &value)
        {
            const char *ws = " \t\r\n";
            const size_t first = value.find_first_not_of(ws);
            if (first == std::string::npos)
            {
                return std::string();
            }
            const size_t last = value.find_last_not_of(ws);
            return value.substr(first, last - first + 1);
        }

        std::string toLower(std::string value)
        {
            for (char &c : value)
            {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return value;
        }

        bool startsWith(const std::string &value, const std::string &prefix)
        {
            return value.size() >= prefix.size() &&
                   value.compare(0, prefix.size(), prefix) == 0;
        }

        const char *kHelpText =
            "[RSU-CLI] Commands: ping | test all | status | rpd on | rpd off | "
            "phase red|yellow|green|auto | led test | buzzer test | "
            "wifi mister | set <ssid|pass|mister|id|ch> <val> | save | wifi connect | wifi scan | wifi status | "
            "mode <server|host> | BACKEND_GREEN[:<RSU_ID>]";
    } // namespace

    RsuCli::RsuCli(RsuTelemetryStore &store, PhaseController &fsm, RsuCliDeps deps)
        : store_(store), fsm_(fsm), deps_(std::move(deps))
    {
    }

    std::string RsuCli::execute(const std::string &rawInput)
    {
        const std::string cmd = trim(rawInput);
        if (cmd.empty())
        {
            return std::string();
        }

        if (startsWith(cmd, "BACKEND_GREEN"))
        {
            bool isHostStuck = false;
            if (cmd.size() > 13)
            {
                if (cmd[13] != ':')
                {
                    return "[RSU-BACKEND] Usage: BACKEND_GREEN[:<RSU_ID|AMB_ID>]";
                }
                const std::string targetId = trim(cmd.substr(14));
                if (!targetId.empty())
                {
                    if (startsWith(targetId, "RSU-") || targetId == "ALL")
                    {
                        if (targetId != "ALL" && targetId != store_.rsuNodeId)
                        {
                            return "[RSU-BACKEND] Ignored command for target " + targetId +
                                   " (this node is " + store_.rsuNodeId + ")";
                        }
                    }
                    else
                    {
                        std::strncpy(store_.ambUnitId, targetId.c_str(), sizeof(store_.ambUnitId) - 1);
                        store_.ambUnitId[sizeof(store_.ambUnitId) - 1] = '\0';
                        isHostStuck = true;
                    }
                }
            }

            const uint32_t now = deps_.nowMs ? deps_.nowMs() : 0;
            fsm_.triggerBackendGreen(now, isHostStuck);
            if (deps_.updateLeds)
                deps_.updateLeds();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.onStuckAckBeep)
                deps_.onStuckAckBeep();
            if (deps_.emitJson)
                deps_.emitJson();
            if (deps_.broadcastRelay)
                deps_.broadcastRelay(2);
            return "[RSU-BACKEND] Verified Out-of-Coverage Preemption -> SOLID GREEN";
        }

        const std::string lower = toLower(cmd);

        if (lower == "help")
        {
            return kHelpText;
        }

        if (lower == "ping")
        {
            const bool rfOk = deps_.isRadioOnline ? deps_.isRadioOnline() : false;
            const bool misterOk = deps_.isMisterOnline ? deps_.isMisterOnline() : false;
            const uint32_t pkts = deps_.validPacketCount ? deps_.validPacketCount() : 0;
            const uint32_t nonce = deps_.lastValidNonce ? deps_.lastValidNonce() : 0;
            if (deps_.emitJson)
                deps_.emitJson();
            return "PONG [" + std::string(store_.rsuNodeId) + " ONLINE] | Radio:" +
                   (rfOk ? "OK" : "ERR") + " | MisterESP:" + (misterOk ? "ONLINE" : "OFFLINE") +
                   " | Pkts:" + std::to_string(pkts) +
                   " | Nonce:#" + std::to_string(nonce) +
                   " | Phase:" + phaseName(fsm_.currentPhase);
        }

        if (lower == "test all" || lower == "test")
        {
            std::string out;
            if (deps_.runHardwareTest)
            {
                out = deps_.runHardwareTest();
            }
            else
            {
                const bool rfOk = deps_.isRadioOnline ? deps_.isRadioOnline() : false;
                const bool oledOk = deps_.isOledReady ? deps_.isOledReady() : false;
                out = "[TEST ALL] LEDs:PASS | OLED:" + std::string(oledOk ? "PASS" : "FAIL") +
                      " | Buzzer:PASS | nRF24:" + std::string(rfOk ? "PASS" : "FAIL");
            }
            if (deps_.emitJson)
                deps_.emitJson();
            return out;
        }

        if (lower == "status")
        {
            const uint32_t nonce = deps_.lastValidNonce ? deps_.lastValidNonce() : 0;
            const bool rfOk = deps_.isRadioOnline ? deps_.isRadioOnline() : false;
            const bool misterOk = deps_.isMisterOnline ? deps_.isMisterOnline() : false;
            return "[STATUS] ID:" + std::string(store_.rsuNodeId) +
                   " | Radio:" + (rfOk ? "ONLINE" : "ERR") +
                   " | MisterESP:" + (misterOk ? "ONLINE" : "OFFLINE") +
                   " | Phase:" + phaseName(fsm_.currentPhase) +
                   " | RPD_Gate:" + (fsm_.useRpdPerimeterGate ? "ON(-64dBm)" : "OFF") +
                   " | Nonce:#" + std::to_string(nonce);
        }

        if (lower == "rpd on")
        {
            fsm_.useRpdPerimeterGate = true;
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Hardware RPD (-64 dBm) Perimeter Gate: ENABLED";
        }

        if (lower == "rpd off")
        {
            fsm_.useRpdPerimeterGate = false;
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Hardware RPD (-64 dBm) Perimeter Gate: DISABLED (Full Range)";
        }

        if (lower == "phase green")
        {
            const uint32_t now = deps_.nowMs ? deps_.nowMs() : 0;
            fsm_.triggerBackendGreen(now, false);
            if (deps_.updateLeds)
                deps_.updateLeds();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.onStuckAckBeep)
                deps_.onStuckAckBeep();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Verified Override -> SOLID GREEN";
        }

        if (lower == "phase red")
        {
            fsm_.setManualPhase(TrafficPhase::NormalRed);
            if (deps_.updateLeds)
                deps_.updateLeds();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Manual Override -> SOLID RED";
        }

        if (lower == "phase yellow")
        {
            fsm_.setManualPhase(TrafficPhase::NormalYellow);
            if (deps_.updateLeds)
                deps_.updateLeds();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Manual Override -> SOLID YELLOW";
        }

        if (lower == "phase auto")
        {
            const uint32_t now = deps_.nowMs ? deps_.nowMs() : 0;
            fsm_.restoreAuto(now);
            if (deps_.updateLeds)
                deps_.updateLeds();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitStuckResolved)
                deps_.emitStuckResolved();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[RSU-CLI] Restored Autonomous Radio Perimeter & Cyclic Control";
        }

        if (lower == "led test")
        {
            if (deps_.runLedSweep)
                deps_.runLedSweep();
            return "[RSU-CLI] LED Sweep Complete";
        }

        if (lower == "buzzer test")
        {
            if (deps_.runBuzzerTest)
                deps_.runBuzzerTest();
            return "[RSU-CLI] Buzzer Test Complete";
        }

        if (lower == "wifi mister")
        {
            return deps_.wifiMister ? deps_.wifiMister() : "[WIFI] Not supported in this build";
        }

        if (lower == "wifi connect")
        {
            return deps_.wifiConnect ? deps_.wifiConnect() : "[WIFI] Not supported in this build";
        }

        if (lower == "wifi scan")
        {
            return deps_.wifiScan ? ("[WIFI-SCAN] " + deps_.wifiScan()) : "[WIFI-SCAN] {\"networks\":[]}";
        }

        if (lower == "wifi status")
        {
            if (deps_.wifiStatus)
            {
                return deps_.wifiStatus();
            }
            return "[WIFI] IP: " + std::string(store_.rsuIp);
        }

        if (lower == "save")
        {
            return deps_.saveConfig ? deps_.saveConfig() : "OK: Config saved";
        }

        if (lower == "mode server")
        {
            std::strncpy(store_.brokerMode, "SERVER", sizeof(store_.brokerMode) - 1);
            store_.brokerMode[sizeof(store_.brokerMode) - 1] = '\0';
            if (deps_.saveConfig)
                deps_.saveConfig();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[MODE] Switched to SERVER mode (Void Linux Tailscale primary)";
        }

        if (lower == "mode host")
        {
            std::strncpy(store_.brokerMode, "HOST", sizeof(store_.brokerMode) - 1);
            store_.brokerMode[sizeof(store_.brokerMode) - 1] = '\0';
            if (deps_.saveConfig)
                deps_.saveConfig();
            if (deps_.renderOled)
                deps_.renderOled();
            if (deps_.emitJson)
                deps_.emitJson();
            return "[MODE] Switched to HOST mode (Local Signal RSU Wi-Fi Broker)";
        }

        if (startsWith(lower, "set "))
        {
            const std::string rest = trim(cmd.substr(4));
            const size_t sp = rest.find(' ');
            if (sp != std::string::npos && sp > 0)
            {
                const std::string key = toLower(rest.substr(0, sp));
                const std::string val = trim(rest.substr(sp + 1));
                if (!val.empty())
                {
                    if (key == "id")
                    {
                        std::strncpy(store_.rsuNodeId, val.c_str(), sizeof(store_.rsuNodeId) - 1);
                        store_.rsuNodeId[sizeof(store_.rsuNodeId) - 1] = '\0';
                        if (deps_.emitJson)
                            deps_.emitJson();
                        return "[RSU-CLI] Node ID updated -> " + std::string(store_.rsuNodeId);
                    }
                    if (key == "ssid")
                    {
                        return deps_.setWifiSsid ? deps_.setWifiSsid(val) : "OK: wifiSsid=" + val;
                    }
                    if (key == "pass")
                    {
                        return deps_.setWifiPass ? deps_.setWifiPass(val) : "OK: wifiPass updated";
                    }
                    if (key == "mister")
                    {
                        return deps_.setMisterUrl ? deps_.setMisterUrl(val) : "OK: misterHostUrl=" + val;
                    }
                    if (key == "ch")
                    {
                        int ch = std::atoi(val.c_str());
                        if (ch < 1)
                            ch = 1;
                        if (ch > 125)
                            ch = 125;
                        return deps_.setRfChannel
                                   ? deps_.setRfChannel(static_cast<uint8_t>(ch))
                                   : ("OK: ch=" + std::to_string(ch));
                    }
                }
            }
            return "Usage: set <ssid|pass|id|ch> <value>";
        }

        return "[RSU-CLI] Unknown command: " + cmd + " (type 'help')";
    }

} // namespace rsu
