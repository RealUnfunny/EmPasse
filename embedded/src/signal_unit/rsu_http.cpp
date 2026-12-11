#include "rsu_http.h"
#include "rsu_web_ui.h"
#include "wifi_json_util.h"

#include <WiFi.h>
#include <cstring>

namespace rsu
{

    namespace
    {
        void sendCorsHeaders(WebServer &server)
        {
            server.sendHeader("Access-Control-Allow-Origin", "*");
            server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
            server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
        }

        void registerCorsOptions(WebServer &server, const char *path)
        {
            server.on(path, HTTP_OPTIONS, [&server]()
                      {
                          sendCorsHeaders(server);
                          server.send(204);
                      });
        }

        void sendStateJsonResponse(RsuHttpDeps &deps)
        {
            syncWifiIpToTelemetry(deps.telemetry);
            char jsonBuf[768];
            const int n = deps.telemetry.formatTelemetryJson(
                jsonBuf, sizeof(jsonBuf),
                deps.fsm.effectiveStuckAlert(),
                deps.fsm.lastRpdHigh,
                deps.fsm.insidePerimeter,
                deps.fsm.currentPhase,
                deps.lastValidNonce,
                deps.validPacketCount,
                false,
                deps.fsm.stuckAmbulanceEnteredPerimeter);
            deps.server.send(200, "application/json", (n > 0) ? jsonBuf : "{}");
        }

        void copyBounded(char *dst, size_t dstSize, const String &src)
        {
            if (dstSize == 0)
            {
                return;
            }
            std::strncpy(dst, src.c_str(), dstSize - 1);
            dst[dstSize - 1] = '\0';
        }

        struct NrsuPeerRecord
        {
            String id;
            String name;
            String coords;
            String phase;
            String ip;
            bool inside = false;
            bool relay = false;
            unsigned long updatedAt = 0;
        };

        constexpr size_t kMaxNrsuPeers = 6;
        NrsuPeerRecord gNrsuPeers[kMaxNrsuPeers];

        String sanitizeField(const String &src)
        {
            char buf[96];
            copyBounded(buf, sizeof(buf), src);
            rsu::sanitizeJsonStr(buf, sizeof(buf));
            return String(buf);
        }
    } // namespace

    void registerRsuHttpRoutes(RsuHttpDeps &deps)
    {
        WebServer &server = deps.server;

        server.on("/", HTTP_GET, [&server]()
                  { server.send_P(200, "text/html", kPhoneBackendHtml); });

        server.on("/api/state", HTTP_GET, [&deps]()
                  {
                      sendCorsHeaders(deps.server);
                      deps.backendSyncAnimUntil = millis() + 1200;
                      sendStateJsonResponse(deps);
                  });
        registerCorsOptions(server, "/api/state");

        auto handleStuck = [&deps]()
        {
            WebServer &srv = deps.server;
            sendCorsHeaders(srv);
            deps.backendSyncAnimUntil = millis() + 3000;

            const String act = srv.hasArg("active") ? srv.arg("active") : "1";
            const String reason = srv.hasArg("reason") ? srv.arg("reason") : "Out-of-coverage gridlock";
            const bool syncOnly = srv.hasArg("sync_only") && srv.arg("sync_only") == "1";

            if (srv.hasArg("amb_id"))
            {
                copyBounded(deps.telemetry.ambUnitId, sizeof(deps.telemetry.ambUnitId), srv.arg("amb_id"));
            }
            if (srv.hasArg("loc"))
            {
                copyBounded(deps.telemetry.location, sizeof(deps.telemetry.location), srv.arg("loc"));
            }
            if (srv.hasArg("dest"))
            {
                copyBounded(deps.telemetry.destination, sizeof(deps.telemetry.destination), srv.arg("dest"));
            }
            if (srv.hasArg("orig"))
            {
                copyBounded(deps.telemetry.originCoords, sizeof(deps.telemetry.originCoords), srv.arg("orig"));
            }
            if (srv.hasArg("dst"))
            {
                copyBounded(deps.telemetry.destCoords, sizeof(deps.telemetry.destCoords), srv.arg("dst"));
            }

            if (!syncOnly)
            {
                if (act == "1" || act == "true")
                {
                    copyBounded(deps.telemetry.hostStuckReason, sizeof(deps.telemetry.hostStuckReason), reason);
                    deps.backendSyncAnimUntil = millis() + 4000;
                    deps.fsm.triggerBackendGreen(millis(), true);
                    if (deps.updateLeds)
                        deps.updateLeds();
                    if (deps.renderOled)
                        deps.renderOled();
                    if (deps.onStuckAckBeep)
                        deps.onStuckAckBeep();
                    if (deps.emitTelemetry)
                        deps.emitTelemetry(true);
                    if (deps.broadcastRelay)
                        deps.broadcastRelay(2);
                    Serial.println("[SIGNAL-GREEN] Verified override active (HOST_WIFI_STUCK_VERIFY: " + reason + ")");
                }
                else
                {
                    copyBounded(deps.telemetry.hostStuckReason, sizeof(deps.telemetry.hostStuckReason), "None");
                    deps.backendSyncAnimUntil = millis() + 2000;
                    deps.fsm.restoreAuto(millis());
                    if (deps.updateLeds)
                        deps.updateLeds();
                    if (deps.renderOled)
                        deps.renderOled();
                    char rsuCopy[24];
                    char ambCopy[32];
                    copyBounded(rsuCopy, sizeof(rsuCopy), deps.telemetry.rsuNodeId);
                    copyBounded(ambCopy, sizeof(ambCopy), deps.telemetry.ambUnitId);
                    rsu::sanitizeJsonStr(rsuCopy, sizeof(rsuCopy));
                    rsu::sanitizeJsonStr(ambCopy, sizeof(ambCopy));
                    Serial.printf("{\"type\":\"STUCK_RESOLVED\",\"rsu_id\":\"%s\",\"ambulance_id\":\"%s\",\"is_stuck\":false,\"phase\":\"NORMAL_RED\"}\n",
                                  rsuCopy, ambCopy);
                    if (deps.emitTelemetry)
                        deps.emitTelemetry(true);
                    Serial.println(F("[RSU] Restored Autonomous RF & Cyclic Mode"));
                }
            }
            if (deps.syncMisterEsp)
                deps.syncMisterEsp(true);
            sendStateJsonResponse(deps);
        };
        server.on("/api/stuck", HTTP_GET, handleStuck);
        server.on("/api/stuck", HTTP_POST, handleStuck);
        registerCorsOptions(server, "/api/stuck");

        auto handleCmd = [&deps]()
        {
            sendCorsHeaders(deps.server);
            const String c = deps.server.hasArg("c")
                                 ? deps.server.arg("c")
                                 : (deps.server.hasArg("cmd") ? deps.server.arg("cmd") : "");
            const std::string reply = deps.cli.execute(c.c_str());
            deps.server.send(200, "text/plain", reply.c_str());
        };
        server.on("/api/cmd", HTTP_GET, handleCmd);
        server.on("/api/cmd", HTTP_POST, handleCmd);
        registerCorsOptions(server, "/api/cmd");

        server.on("/api/wifi/scan", HTTP_GET, [&deps]()
                  {
                      sendCorsHeaders(deps.server);
                      deps.server.send(200, "application/json", scanWifiNetworksJson());
                  });
        registerCorsOptions(server, "/api/wifi/scan");

        auto handleWifiConnect = [&deps]()
        {
            WebServer &srv = deps.server;
            sendCorsHeaders(srv);
            const String ssid = srv.hasArg("ssid") ? srv.arg("ssid") : "";
            const String pass = srv.hasArg("pass") ? srv.arg("pass") : "";
            if (ssid.length() == 0)
            {
                srv.send(400, "application/json", "{\"connected\":false,\"message\":\"Missing SSID\"}");
                return;
            }
            deps.cfg.wifiSsid = ssid;
            deps.cfg.wifiPass = pass;
            saveConfigToNvs(deps.cfg, deps.telemetry);

            const std::string res = gcor::sanitizeJsonString(
                connectToConfiguredWifi(deps.cfg, deps.telemetry).c_str());
            const bool ok = (WiFi.status() == WL_CONNECTED);
            const String ip = ok ? WiFi.localIP().toString() : "";
            srv.send(200, "application/json",
                     "{\"connected\":" + String(ok ? "true" : "false") +
                         ",\"ip\":\"" + ip + "\",\"message\":\"" + String(res.c_str()) + "\"}");
        };
        server.on("/api/wifi/connect", HTTP_GET, handleWifiConnect);
        server.on("/api/wifi/connect", HTTP_POST, handleWifiConnect);
        registerCorsOptions(server, "/api/wifi/connect");

        server.on("/api/nrsu", HTTP_GET, [&deps]()
                  {
                      WebServer &srv = deps.server;
                      sendCorsHeaders(srv);
                      const String id = srv.hasArg("id") ? srv.arg("id") : "";
                      if (id.length() > 0)
                      {
                          int slot = -1;
                          for (size_t i = 0; i < kMaxNrsuPeers; i++)
                          {
                              if (gNrsuPeers[i].id == id)
                              {
                                  slot = static_cast<int>(i);
                                  break;
                              }
                              if (slot == -1 && gNrsuPeers[i].id.length() == 0)
                              {
                                  slot = static_cast<int>(i);
                              }
                          }
                          if (slot >= 0)
                          {
                              gNrsuPeers[slot].id = id;
                              gNrsuPeers[slot].name = srv.hasArg("name") ? srv.arg("name") : id;
                              gNrsuPeers[slot].coords = srv.hasArg("coords") ? srv.arg("coords") : "12.9610, 77.6890";
                              gNrsuPeers[slot].phase = srv.hasArg("phase") ? srv.arg("phase") : "NORMAL_RED";
                              gNrsuPeers[slot].ip = srv.hasArg("ip") ? srv.arg("ip") : "";
                              gNrsuPeers[slot].inside = (srv.hasArg("inside") && srv.arg("inside") == "1");
                              gNrsuPeers[slot].relay = (srv.hasArg("relay") && srv.arg("relay") == "1");
                              gNrsuPeers[slot].updatedAt = millis();

                              char nrsuBuf[380];
                              std::snprintf(
                                  nrsuBuf, sizeof(nrsuBuf),
                                  "{\"type\":\"RSU_TELEMETRY\",\"rsu_id\":\"%s\",\"name\":\"%s\",\"coords\":\"%s\","
                                  "\"phase\":\"%s\",\"inside_perimeter\":%s,\"rpd_high\":%s,\"relay_active\":%s,\"rsu_ip\":\"%s\"}",
                                  sanitizeField(gNrsuPeers[slot].id).c_str(),
                                  sanitizeField(gNrsuPeers[slot].name).c_str(),
                                  sanitizeField(gNrsuPeers[slot].coords).c_str(),
                                  sanitizeField(gNrsuPeers[slot].phase).c_str(),
                                  gNrsuPeers[slot].inside ? "true" : "false",
                                  gNrsuPeers[slot].inside ? "true" : "false",
                                  gNrsuPeers[slot].relay ? "true" : "false",
                                  sanitizeField(gNrsuPeers[slot].ip).c_str());
                              Serial.println(nrsuBuf);
                          }
                      }
                      srv.send(200, "application/json", "{\"ok\":true}");
                  });
        registerCorsOptions(server, "/api/nrsu");

        server.on("/api/nrsu/list", HTTP_GET, [&deps]()
                  {
                      WebServer &srv = deps.server;
                      sendCorsHeaders(srv);
                      String json = "{\"nodes\":[";
                      bool first = true;
                      for (size_t i = 0; i < kMaxNrsuPeers; i++)
                      {
                          if (gNrsuPeers[i].id.length() == 0)
                          {
                              continue;
                          }
                          if (!first)
                          {
                              json += ",";
                          }
                          first = false;
                          json += "{\"type\":\"RSU_TELEMETRY\",\"rsu_id\":\"" + sanitizeField(gNrsuPeers[i].id) +
                                  "\",\"name\":\"" + sanitizeField(gNrsuPeers[i].name) +
                                  "\",\"coords\":\"" + sanitizeField(gNrsuPeers[i].coords) +
                                  "\",\"phase\":\"" + sanitizeField(gNrsuPeers[i].phase) +
                                  "\",\"inside_perimeter\":" + String(gNrsuPeers[i].inside ? "true" : "false") +
                                  ",\"rpd_high\":" + String(gNrsuPeers[i].inside ? "true" : "false") +
                                  ",\"relay_active\":" + String(gNrsuPeers[i].relay ? "true" : "false") +
                                  ",\"rsu_ip\":\"" + sanitizeField(gNrsuPeers[i].ip) + "\"}";
                      }
                      json += "]}";
                      srv.send(200, "application/json", json);
                  });
        registerCorsOptions(server, "/api/nrsu/list");

        auto handleObuSync = [&deps]()
        {
            WebServer &srv = deps.server;
            sendCorsHeaders(srv);
            deps.backendSyncAnimUntil = millis() + 1800;
            bool changed = false;

            auto updateIfChanged = [&](char *dst, size_t dstSize, const char *argName, bool trackChange)
            {
                if (!srv.hasArg(argName))
                    return;
                const String val = srv.arg(argName);
                if (val.length() == 0)
                    return;
                if (trackChange && std::strncmp(dst, val.c_str(), dstSize) != 0)
                {
                    changed = true;
                }
                copyBounded(dst, dstSize, val);
            };

            updateIfChanged(deps.telemetry.ambUnitId, sizeof(deps.telemetry.ambUnitId), "amb_id", true);
            updateIfChanged(deps.telemetry.location, sizeof(deps.telemetry.location), "loc", true);
            updateIfChanged(deps.telemetry.destination, sizeof(deps.telemetry.destination), "dest", true);
            updateIfChanged(deps.telemetry.originCoords, sizeof(deps.telemetry.originCoords), "orig", true);
            updateIfChanged(deps.telemetry.destCoords, sizeof(deps.telemetry.destCoords), "dst", true);
            updateIfChanged(deps.telemetry.criticality, sizeof(deps.telemetry.criticality), "vit", false);
            updateIfChanged(deps.telemetry.sos, sizeof(deps.telemetry.sos), "sos", false);

            if (srv.hasArg("stuck"))
            {
                const bool reqStuck = (srv.arg("stuck") == "1" || srv.arg("stuck") == "true");
                if (reqStuck && !deps.fsm.hostStuckOverride)
                {
                    copyBounded(deps.telemetry.hostStuckReason, sizeof(deps.telemetry.hostStuckReason), "OBU_WIFI_STUCK");
                    deps.backendSyncAnimUntil = millis() + 4000;
                    deps.fsm.triggerBackendGreen(millis(), true);
                    if (deps.updateLeds) deps.updateLeds();
                    if (deps.renderOled) deps.renderOled();
                    if (deps.onStuckAckBeep) deps.onStuckAckBeep();
                    if (deps.broadcastRelay) deps.broadcastRelay(2);
                    changed = true;
                    Serial.println(F("[SIGNAL-GREEN] Verified override active (OBU_WIFI_STUCK)"));
                }
                else if (!reqStuck && deps.fsm.hostStuckOverride)
                {
                    copyBounded(deps.telemetry.hostStuckReason, sizeof(deps.telemetry.hostStuckReason), "None");
                    deps.fsm.restoreAuto(millis());
                    if (deps.updateLeds) deps.updateLeds();
                    if (deps.renderOled) deps.renderOled();
                    changed = true;
                    Serial.printf("{\"type\":\"STUCK_RESOLVED\",\"rsu_id\":\"%s\",\"ambulance_id\":\"%s\",\"is_stuck\":false,\"phase\":\"NORMAL_RED\"}\n",
                                  sanitizeField(deps.telemetry.rsuNodeId).c_str(),
                                  sanitizeField(deps.telemetry.ambUnitId).c_str());
                }
            }
            if (changed && deps.emitTelemetry)
            {
                deps.emitTelemetry(true);
            }
            sendStateJsonResponse(deps);
        };
        server.on("/api/obu", HTTP_GET, handleObuSync);
        server.on("/api/obu", HTTP_POST, handleObuSync);
        registerCorsOptions(server, "/api/obu");
    }

} // namespace rsu
