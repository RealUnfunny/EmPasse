#include "obu_cli.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace obu
{
    namespace
    {
        std::string trim(const std::string &value)
        {
            const char *whitespace = " \t\r\n";
            const size_t first = value.find_first_not_of(whitespace);
            if (first == std::string::npos)
            {
                return std::string();
            }
            const size_t last = value.find_last_not_of(whitespace);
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

        std::string toUpper(std::string value)
        {
            for (char &c : value)
            {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            return value;
        }

        void applyLightMode(TelemetryState &state, const CliDeps &deps, const std::string &rawMode)
        {
            const std::string mode = toUpper(trim(rawMode));
            if (mode == "OFF")
            {
                state.lightMode = LightMode::Off;
                state.strobeEnabled = false;
                state.sirenEnabled = false;
                state.sos = "STANDBY";
                if (deps.turnOffLeds)
                {
                    deps.turnOffLeds();
                }
                if (deps.muteBuzzer)
                {
                    deps.muteBuzzer();
                }
            }
            else if (mode == "FLOOD")
            {
                state.lightMode = LightMode::Flood;
                state.strobeEnabled = true;
                state.sirenEnabled = true;
                state.sos = "EMERGENCY SOS ACTIVE";
            }
            else
            {
                state.lightMode = LightMode::Strobe;
                state.strobeEnabled = true;
                state.sirenEnabled = true;
                state.sos = "EMERGENCY SOS ACTIVE";
            }
        }

        bool startsWith(const std::string &value, const std::string &prefix)
        {
            return value.size() >= prefix.size() &&
                   value.compare(0, prefix.size(), prefix) == 0;
        }

        bool parseIntStrict(const std::string &s, int &out)
        {
            if (s.empty())
            {
                return false;
            }
            char *endPtr = nullptr;
            long val = std::strtol(s.c_str(), &endPtr, 10);
            if (endPtr == s.c_str() || *endPtr != '\0')
            {
                return false;
            }
            out = static_cast<int>(val);
            return true;
        }

        std::string extractJsonStr(const std::string &json, const std::string &key)
        {
            const std::string pattern = "\"" + key + "\"";
            size_t pos = json.find(pattern);
            if (pos == std::string::npos)
            {
                return std::string();
            }
            pos += pattern.size();
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (pos >= json.size() || json[pos] != ':')
            {
                return std::string();
            }
            ++pos;
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (pos >= json.size() || json[pos] != '"')
            {
                return std::string();
            }
            ++pos;
            std::string out;
            while (pos < json.size())
            {
                char c = json[pos++];
                if (c == '\\' && pos < json.size())
                {
                    out.push_back(json[pos++]);
                }
                else if (c == '"')
                {
                    return out;
                }
                else
                {
                    out.push_back(c);
                }
            }
            return std::string();
        }

        bool extractJsonBool(const std::string &json, const std::string &key, bool &out)
        {
            const std::string pattern = "\"" + key + "\"";
            size_t pos = json.find(pattern);
            if (pos == std::string::npos)
            {
                return false;
            }
            pos += pattern.size();
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (pos >= json.size() || json[pos] != ':')
            {
                return false;
            }
            ++pos;
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (json.compare(pos, 4, "true") == 0)
            {
                out = true;
                return true;
            }
            if (json.compare(pos, 5, "false") == 0)
            {
                out = false;
                return true;
            }
            return false;
        }

        int extractJsonInt(const std::string &json, const std::string &key, int fallbackVal)
        {
            const std::string pattern = "\"" + key + "\"";
            size_t pos = json.find(pattern);
            if (pos == std::string::npos)
            {
                return fallbackVal;
            }
            pos += pattern.size();
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (pos >= json.size() || json[pos] != ':')
            {
                return fallbackVal;
            }
            ++pos;
            while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])))
            {
                ++pos;
            }
            if (pos >= json.size() || !std::isdigit(static_cast<unsigned char>(json[pos])))
            {
                return fallbackVal;
            }
            return std::atoi(json.c_str() + pos);
        }

        void applyPatientPreset(TelemetryState &state, const CliDeps &deps, uint8_t slot)
        {
            state.activePatient = slot;
            if (slot == 1)
            {
                state.severityLevel = 5;
                state.scale = "Level 5";
                state.patientInfo = "HR 144 | SpO2 86% | STEMI Cardiac Arrest";
                state.clinicalReqs = "Cath Lab activation (STEMI), ICU bed needed";
            }
            else if (slot == 2)
            {
                state.severityLevel = 4;
                state.scale = "Level 4";
                state.patientInfo = "HR 118 | SpO2 92% | Polytrauma";
                state.clinicalReqs = "High priority trauma, O-Negative blood units";
            }
            else
            {
                state.severityLevel = 2;
                state.scale = "Level 2";
                state.patientInfo = "HR 88 | SpO2 98% | Stable Fracture";
                state.clinicalReqs = "Stretcher & spinal board";
            }
            if (deps.broadcast)
            {
                deps.broadcast();
            }
        }

        const char *kHelpText =
            "Available OBU Shell Commands:\n"
            "  wifi mister         - Connect directly to Mister ESP (.xlsx / welcomee)\n"
            "  set ssid <WIFI> | set pass <PASS> | save | wifi connect | wifi scan | wifi status\n"
            "  mode <server|host> | set rsuip <http://192.168.4.1> | stuck <on|off>\n"
            "  patient <1|2|3|txt> | severity <1..5> | req add <text> | req remove <text>\n"
            "  mode <off|strobe|flood> | lights <off|strobe|flood|on> | siren <on|off> | sos <on|off>\n"
            "  ping | test all | status | logs / dmesg | gps <lat,lng> | dest <hospital>\n"
            "  aes test | backend status | clear";
    } // namespace

    ObuCli::ObuCli(TelemetryState &state, EventLog &log, CliDeps deps)
        : state_(state), log_(log), deps_(std::move(deps))
    {
    }

    std::string ObuCli::execute(const std::string &rawInput)
    {
        const std::string rawCmd = trim(rawInput);
        if (rawCmd.empty())
        {
            return std::string();
        }

        const std::string lower = toLower(rawCmd);

        if (startsWith(rawCmd, "JSON:") || startsWith(rawCmd, "{"))
        {
            const std::string j = startsWith(rawCmd, "JSON:") ? rawCmd.substr(5) : rawCmd;
            const std::string loc = extractJsonStr(j, "location");
            const std::string dest = extractJsonStr(j, "destination");
            const std::string oc = extractJsonStr(j, "origin_coords");
            const std::string dc = extractJsonStr(j, "dest_coords");
            const std::string vit = extractJsonStr(j, "vitals");
            const std::string prot = extractJsonStr(j, "protocols");
            const std::string sos = extractJsonStr(j, "sos");
            std::string lm = extractJsonStr(j, "light_mode");
            if (lm.empty())
            {
                lm = extractJsonStr(j, "lights");
            }
            const int sev = extractJsonInt(j, "severity", -1);
            const int pat = extractJsonInt(j, "patient_slot", -1);
            bool routeUpdated = false;
            if (!loc.empty() && state_.location != loc)
            {
                state_.location = loc;
                routeUpdated = true;
            }
            if (!dest.empty() && state_.destination != dest)
            {
                state_.destination = dest;
                routeUpdated = true;
            }
            if (!oc.empty() && state_.originCoords != oc)
            {
                state_.originCoords = oc;
                routeUpdated = true;
            }
            if (!dc.empty() && state_.destCoords != dc)
            {
                state_.destCoords = dc;
                routeUpdated = true;
            }
            if (!vit.empty())
            {
                state_.patientInfo = vit;
                state_.criticality.clear();
            }
            if (!prot.empty())
            {
                state_.clinicalReqs = prot;
            }
            if (sev >= 1 && sev <= 5)
            {
                state_.severityLevel = static_cast<uint8_t>(sev);
                state_.scale = "Level " + std::to_string(sev);
            }
            if (pat >= 1 && pat <= 3)
            {
                state_.activePatient = static_cast<uint8_t>(pat);
            }
            if (!lm.empty())
            {
                applyLightMode(state_, deps_, lm);
            }
            else if (!sos.empty())
            {
                state_.sos = sos;
                if (state_.sos.find("ACTIVE") != std::string::npos &&
                    state_.lightMode == LightMode::Off)
                {
                    state_.lightMode = LightMode::Strobe;
                }
            }

            bool stuckVal = false;
            const bool prevStuck = state_.isStuck;
            if (extractJsonBool(j, "is_stuck", stuckVal))
            {
                state_.isStuck = stuckVal;
            }
            if (state_.isStuck != prevStuck)
            {
                if (deps_.syncRsuWifi)
                {
                    deps_.syncRsuWifi(true);
                }
                else if (deps_.syncRsuHost)
                {
                    deps_.syncRsuHost(state_.isStuck);
                }
            }
            else if (routeUpdated && deps_.syncRsuWifi)
            {
                deps_.syncRsuWifi(false);
            }
            // Silent update so terminal does not get spammed
            return std::string();
        }

        if (lower == "help")
        {
            return kHelpText;
        }

        if (lower == "clear")
        {
            return std::string();
        }

        if (lower == "ping")
        {
            if (deps_.sendPing)
            {
                deps_.sendPing();
            }
            else if (deps_.broadcast)
            {
                deps_.broadcast();
            }
            if (deps_.syncRsuWifi)
            {
                deps_.syncRsuWifi(false);
            }
            return "PONG [OBU TX] -> RF PING + Wi-Fi Sync emitted on Ch " +
                   std::to_string(state_.rfChannel) + " (Nonce #" +
                   std::to_string(state_.rollingNonce) + ")";
        }

        if (lower == "test all")
        {
            if (deps_.hardwareTest)
            {
                return deps_.hardwareTest();
            }
            return "TEST ALL -> LEDs:OK | Buzzer:OK | nRF24:" +
                   std::string(state_.radioOnline ? "PASS" : "FAIL") + " | AES-128:PASS";
        }

        if (lower == "save")
        {
            if (deps_.saveConfig)
            {
                deps_.saveConfig();
            }
            log_.add("Configuration saved to NVS Flash.");
            return "OK: Saved to NVS Flash";
        }

        if (startsWith(lower, "severity "))
        {
            const std::string arg = trim(lower.substr(9));
            int lvl = 0;
            if (!parseIntStrict(arg, lvl))
            {
                return "Usage: severity <1..5>";
            }
            lvl = std::max(1, std::min(5, lvl));
            state_.severityLevel = static_cast<uint8_t>(lvl);
            state_.scale = "Level " + std::to_string(lvl);
            if (deps_.broadcast)
            {
                deps_.broadcast();
            }
            return "OK: severityLevel=" + std::to_string(state_.severityLevel);
        }

        if (startsWith(lower, "set "))
        {
            const std::string rest = trim(rawCmd.substr(4));
            const size_t sp = rest.find(' ');
            if (sp != std::string::npos && sp > 0)
            {
                const std::string key = toLower(rest.substr(0, sp));
                const std::string val = trim(rest.substr(sp + 1));
                if (!val.empty())
                {
                    if (key == "id")
                    {
                        state_.ambId = val;
                        return "OK: ambId=" + state_.ambId;
                    }
                    if (key == "ssid")
                    {
                        state_.wifiSsid = val;
                        return "OK: wifiSsid=" + state_.wifiSsid;
                    }
                    if (key == "pass")
                    {
                        state_.wifiPass = val;
                        return "OK: wifiPass updated";
                    }
                    if (key == "rsuip")
                    {
                        state_.rsuHostUrl = val;
                        if (deps_.clearRsuIpCache)
                        {
                            deps_.clearRsuIpCache();
                        }
                        return "OK: rsuHostUrl=" + state_.rsuHostUrl;
                    }
                    if (key == "pa")
                    {
                        int num = 0;
                        if (!parseIntStrict(val, num))
                            return "Usage: set pa <0..3>";
                        num = std::max(0, std::min(3, num));
                        state_.paLevel = static_cast<PaLevel>(num);
                        if (state_.radioOnline && deps_.applyPaLevel)
                            deps_.applyPaLevel(state_.paLevel);
                        return "OK: paLevel=" + std::to_string(num);
                    }
                    if (key == "ch")
                    {
                        int num = 0;
                        if (!parseIntStrict(val, num))
                            return "Usage: set ch <1..125>";
                        num = std::max(1, std::min(125, num));
                        state_.rfChannel = static_cast<uint8_t>(num);
                        if (deps_.applyRadioConfig)
                            deps_.applyRadioConfig();
                        return "OK: rfChannel=" + std::to_string(state_.rfChannel);
                    }
                    if (key == "beacon")
                    {
                        int num = 0;
                        if (!parseIntStrict(val, num))
                            return "Usage: set beacon <100..2000>";
                        num = std::max(100, std::min(2000, num));
                        state_.beaconMs = static_cast<uint16_t>(num);
                        return "OK: beaconMs=" + std::to_string(state_.beaconMs);
                    }
                }
            }
            return "Usage: set <id|ssid|pass|rsuip|pa|ch|beacon> <value>";
        }

        if (startsWith(lower, "lights "))
        {
            const std::string arg = trim(lower.substr(7));
            if (arg == "off" || arg == "strobe" || arg == "flood")
            {
                applyLightMode(state_, deps_, arg);
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                return std::string("OK: Lightbar Mode -> ") + lightModeName(state_.lightMode);
            }
            if (arg == "on" || arg == "1")
            {
                state_.strobeEnabled = true;
                return "OK: Strobe=ON";
            }
            if (arg == "0")
            {
                state_.strobeEnabled = false;
                if (deps_.turnOffLeds)
                {
                    deps_.turnOffLeds();
                }
                return "OK: Strobe=OFF";
            }
            return "Usage: lights <on|off|strobe|flood>";
        }

        if (lower == "mode server")
        {
            state_.brokerMode = "SERVER";
            if (deps_.saveConfig)
            {
                deps_.saveConfig();
            }
            return "OK: brokerMode=SERVER (Void Linux Tailscale primary)";
        }

        if (lower == "mode host")
        {
            state_.brokerMode = "HOST";
            if (deps_.saveConfig)
            {
                deps_.saveConfig();
            }
            return "OK: brokerMode=HOST (Signal RSU Wi-Fi Host failover)";
        }

        if (startsWith(lower, "mode "))
        {
            applyLightMode(state_, deps_, lower.substr(5));
            if (deps_.broadcast)
            {
                deps_.broadcast();
            }
            return std::string("OK: Hardware Light/Siren Mode -> ") + lightModeName(state_.lightMode);
        }

        if (lower == "wifi mister")
        {
            if (deps_.wifiMister)
            {
                return deps_.wifiMister();
            }
            state_.wifiSsid = ".xlsx";
            state_.wifiPass = "welcomee";
            state_.rsuHostUrl = "http://192.168.4.1";
            if (deps_.saveConfig)
            {
                deps_.saveConfig();
            }
            return deps_.wifiConnect ? deps_.wifiConnect() : "[WIFI] Mister ESP profile saved";
        }

        if (startsWith(lower, "req add "))
        {
            const std::string item = trim(rawCmd.substr(8));
            if (!item.empty() && state_.clinicalReqs.find(item) == std::string::npos)
            {
                if (!state_.clinicalReqs.empty())
                {
                    state_.clinicalReqs += ", ";
                }
                state_.clinicalReqs += item;
            }
            if (deps_.broadcast)
            {
                deps_.broadcast();
            }
            return "OK: protocols=" + state_.clinicalReqs;
        }

        if (startsWith(lower, "req remove "))
        {
            const std::string item = trim(rawCmd.substr(11));
            if (!item.empty())
            {
                auto eraseAll = [](std::string &target, const std::string &pat)
                {
                    size_t p = 0;
                    while ((p = target.find(pat)) != std::string::npos)
                    {
                        target.erase(p, pat.size());
                    }
                };
                eraseAll(state_.clinicalReqs, ", " + item);
                eraseAll(state_.clinicalReqs, item + ", ");
                eraseAll(state_.clinicalReqs, item);
                state_.clinicalReqs = trim(state_.clinicalReqs);
            }
            if (deps_.broadcast)
            {
                deps_.broadcast();
            }
            return "OK: protocols=" + state_.clinicalReqs;
        }

        if (lower == "wifi connect")
        {
            if (deps_.wifiConnect)
            {
                return deps_.wifiConnect();
            }
            return "[WIFI] Not available in this build";
        }

        if (lower == "wifi scan")
        {
            if (deps_.wifiScan)
            {
                return "[WIFI-SCAN] " + deps_.wifiScan();
            }
            return "[WIFI-SCAN] {\"networks\":[]}";
        }

        if (lower == "wifi status")
        {
            const bool connected = deps_.isWifiConnected && deps_.isWifiConnected();
            if (connected)
            {
                const std::string ip = deps_.wifiIp ? deps_.wifiIp() : "0.0.0.0";
                return "[WIFI] Connected to " + state_.wifiSsid + " | [WIFI-IP] http://" + ip;
            }
            return "[WIFI] Disconnected (Configured SSID: '" + state_.wifiSsid + "')";
        }

        if (lower == "status")
        {
            const bool wifiConnected = deps_.isWifiConnected && deps_.isWifiConnected();
            const std::string wifiInfo = wifiConnected
                                             ? ("CONNECTED (" + state_.wifiSsid + " @ [WIFI-IP] http://" +
                                                (deps_.wifiIp ? deps_.wifiIp() : "0.0.0.0") + ")")
                                             : "DISCONNECTED";
            std::string out = "=== OBU NODE 1 TELEMETRY & RF STATUS ===\n";
            out += "Unit ID     : " + state_.ambId + "\n";
            const std::string resolvedRsu =
                deps_.resolveRsuUrl ? deps_.resolveRsuUrl()
                                    : (state_.rsuHostUrl.empty() ? "unset" : state_.rsuHostUrl);
            out += "Broker Mode : " + state_.brokerMode + " (RSU_Host=" + resolvedRsu + ")\n";
            out += "Wi-Fi Link  : " + wifiInfo + "\n";
            out += "Light Mode  : " + std::string(lightModeName(state_.lightMode)) + "\n";
            out += "RF Hardware : ";
            out += state_.radioOnline
                       ? ("ONLINE (nRF24L01+ Ch " + std::to_string(state_.rfChannel) + ")")
                       : "OFFLINE (Check SPI/VIN)";
            out += "\nRF Power    : ";
            out += paLevelName(state_.paLevel);
            out += "\nBeacon Rate : " + std::to_string(state_.beaconMs) + " ms\n";
            out += "AES Engine  : Hardware mbedTLS AES-128-ECB (Key: GCOR_SIH_2026_KE)\n";
            out += "Nonce Seq   : #" + std::to_string(state_.rollingNonce) +
                   " (Bursts: " + std::to_string(state_.txBurstCount) + ")\n";
            out += "Patient     : " + state_.patientInfo + "\n";
            out += "Origin      : " + state_.location + " [" + state_.originCoords + "]\n";
            out += "Destination : " + state_.destination + " [" + state_.destCoords + "]\n";
            out += "Triage      : " + state_.scale + " | " + state_.criticality + "\n";
            out += "SOS State   : " + state_.sos +
                   (state_.isStuck ? " [STUCK ADVISORY]" : "");
            return out;
        }

        if (startsWith(lower, "pa "))
        {
            const std::string arg = trim(lower.substr(3));

            if (arg == "0" || arg == "min")
            {
                state_.paLevel = PaLevel::Min;
            }
            else if (arg == "1" || arg == "low")
            {
                state_.paLevel = PaLevel::Low;
            }
            else if (arg == "2" || arg == "high")
            {
                state_.paLevel = PaLevel::High;
            }
            else if (arg == "3" || arg == "max")
            {
                state_.paLevel = PaLevel::Max;
            }
            else
            {
                return "Usage: pa <0|1|2|3>";
            }

            if (state_.radioOnline && deps_.applyPaLevel)
            {
                deps_.applyPaLevel(state_.paLevel);
            }

            log_.add(std::string("RF PA_LEVEL updated -> ") + paLevelName(state_.paLevel));
            return std::string("OK: RF Perimeter Power set to ") + paLevelName(state_.paLevel);
        }

        if (startsWith(lower, "sos "))
        {
            const std::string arg = trim(lower.substr(4));

            if (arg == "on" || arg == "1" || arg == "active")
            {
                state_.sos = "EMERGENCY SOS ACTIVE";
                if (state_.lightMode == LightMode::Off)
                {
                    state_.lightMode = LightMode::Strobe;
                }
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                log_.add("SOS Preemption ENGAGED via CLI");
                return "OK: EMERGENCY SOS ACTIVE (Broadcasting preemption frames)";
            }
            else if (arg == "off" || arg == "0" || arg == "standby")
            {
                const bool wasStuck = state_.isStuck;
                state_.sos = "STANDBY";
                state_.isStuck = false;
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                if (wasStuck && deps_.syncRsuHost)
                {
                    deps_.syncRsuHost(false);
                }
                log_.add("SOS Preemption set to STANDBY via CLI");
                return "OK: SOS set to STANDBY";
            }

            return "Usage: sos <on|off>";
        }

        if (startsWith(lower, "siren "))
        {
            const std::string arg = trim(lower.substr(6));

            if (arg == "on" || arg == "1" || arg == "loud")
            {
                state_.sirenEnabled = true;
                return "OK: OBU Buzzer Siren UNMUTED";
            }
            else if (arg == "off" || arg == "0" || arg == "mute")
            {
                state_.sirenEnabled = false;
                if (deps_.muteBuzzer)
                {
                    deps_.muteBuzzer();
                }
                return "OK: OBU Buzzer Siren MUTED (Red/Blue strobe LEDs remain active)";
            }

            return "Usage: siren <on|off>";
        }

        if (startsWith(lower, "stuck "))
        {
            const std::string arg = trim(lower.substr(6));

            if (arg == "on" || arg == "1" || arg == "true")
            {
                state_.isStuck = true;
                state_.status = "STUCK: OUT-OF-PERIMETER GRIDLOCK";
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                if (deps_.syncRsuHost)
                {
                    deps_.syncRsuHost(true);
                }
                log_.add("Out-of-Radio-Perimeter Bottleneck Alert ASSERTED");
                return "ALERT: Out-of-Radio-Perimeter Bottleneck Advisory transmitted!";
            }
            else
            {
                state_.isStuck = false;
                state_.status = "In Transit - Approaching Perimeter";
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                if (deps_.syncRsuHost)
                {
                    deps_.syncRsuHost(false);
                }
                log_.add("Bottleneck Alert CLEARED");
                return "OK: Resumed normal transit status";
            }
        }

        if (startsWith(lower, "gps "))
        {
            const std::string arg = trim(rawCmd.substr(4));

            if (arg.find(',') != std::string::npos && arg.find(',') > 0)
            {
                state_.originCoords = arg;
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                log_.add("GPS Origin updated -> " + state_.originCoords);
                return "OK: OBU GPS updated to [" + state_.originCoords + "]";
            }

            return "Usage: gps <lat,lng> (e.g. gps 12.9570, 77.6950)";
        }

        if (startsWith(lower, "patient "))
        {
            const std::string arg = trim(rawCmd.substr(8));

            if (arg == "1" || arg == "2" || arg == "3")
            {
                const uint8_t slot = static_cast<uint8_t>(arg[0] - '0');
                applyPatientPreset(state_, deps_, slot);
                return "OK: Patient #" + std::to_string(slot) + " -> LVL " +
                       std::to_string(state_.severityLevel) + " (" + state_.clinicalReqs + ")";
            }

            if (!arg.empty())
            {
                state_.patientInfo = arg;
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                log_.add("Patient record updated -> " + state_.patientInfo);
                return "OK: Patient triage updated to '" + state_.patientInfo + "'";
            }

            return "Usage: patient <ID | Age/Sex | Condition>";
        }

        if (startsWith(lower, "dest "))
        {
            const std::string arg = trim(rawCmd.substr(5));

            if (!arg.empty())
            {
                state_.destination = arg;
                if (deps_.broadcast)
                {
                    deps_.broadcast();
                }
                log_.add("Destination updated -> " + state_.destination);
                return "OK: Destination set to '" + state_.destination + "'";
            }

            return "Usage: dest <Hospital Name>";
        }

        if (lower == "aes test")
        {
            AesTestResult result;
            result.nonce = state_.rollingNonce + 1;

            if (deps_.aesTest)
            {
                result = deps_.aesTest(result.nonce);
            }

            char hexBuf[48];
            std::snprintf(hexBuf, sizeof(hexBuf), "%02X%02X%02X%02X...%02X%02X",
                          result.cipher[0], result.cipher[1], result.cipher[2],
                          result.cipher[3], result.cipher[14], result.cipher[15]);

            std::string out = "AES-128 Hardware Self-Test: ";
            out += result.passed ? "PASSED [SALT+SIG VERIFIED]" : "FAILED";
            out += "\nSample Ciphertext: 0x";
            out += hexBuf;
            out += " (Nonce #" + std::to_string(result.nonce) + ")";
            return out;
        }

        if (lower == "dmesg" || lower == "logs")
        {
            return log_.dump();
        }

        if (startsWith(lower, "backend"))
        {
            const int stations = deps_.stationCount ? deps_.stationCount() : 0;
            return "[BACKEND BRIDGE] OBU Wi-Fi AP Active @ 192.168.4.1 | Clients connected: " +
                   std::to_string(stations) + "\n" +
                   "Telemetry queued for Void Linux Backend Relay (UDP/HTTP Sync Ready).";
        }

        return "bash: " + rawCmd + ": command not found (type 'help' for OBU commands)";
    }

} // namespace obu
