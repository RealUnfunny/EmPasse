#pragma once

#include "obu_telemetry.h"

#include <string>

namespace obu
{

    inline std::string escapeHtmlAttr(const std::string &input)
    {
        std::string out;
        out.reserve(input.size());
        for (char c : input)
        {
            switch (c)
            {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&#39;";
                break;
            default:
                out.push_back(c);
                break;
            }
        }
        return out;
    }

    // Zero-idle on-demand configuration HTML: only built and sent when an HTTP
    // client explicitly requests GET /.
    inline std::string renderConfigGuiHtml(const TelemetryState &state)
    {
        std::string html;
        html.reserve(1400);
        html +=
            "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<title>OBU Node Config</title><style>"
            "body{font-family:sans-serif;background:#091326;color:#f8fafc;padding:20px;max-width:440px;margin:auto}"
            ".card{background:#0f172a;border:1px solid #1e3a8a;border-radius:16px;padding:18px}"
            "label{display:block;font-size:11px;color:#93c5fd;margin-top:10px;text-transform:uppercase}"
            "input,select{width:100%;padding:9px;margin-top:4px;border-radius:8px;border:1px solid #334155;background:#020617;color:#fff;box-sizing:border-box}"
            "button{width:100%;margin-top:16px;padding:11px;border:none;border-radius:10px;background:#0284c7;color:#fff;font-weight:700;cursor:pointer}"
            "</style></head><body><div class='card'><h3>Ambulance OBU Hardware Config</h3>"
            "<form action='/save' method='POST'>";

        html += "<label>Ambulance Unit ID</label><input name='ambId' value='" + escapeHtmlAttr(state.ambId) + "'>";
        html += "<label>Wi-Fi Hotspot SSID (Mister ESP: .xlsx)</label><input name='ssid' value='" + escapeHtmlAttr(state.wifiSsid) + "'>";
        html += "<label>Wi-Fi Hotspot Password (Mister ESP: welcomee)</label><input type='password' name='pass' value=''>";
        html += "<label>Mister ESP / RSU Host URL</label><input name='rsuip' value='" + escapeHtmlAttr(state.rsuHostUrl) + "'>";
        html += "<label>RF Perimeter Power (0=Foil/MIN, 3=303m/MAX)</label><input type='number' min='0' max='3' name='pa' value='" + std::to_string(static_cast<int>(state.paLevel)) + "'>";
        html += "<label>RF Channel (1-125)</label><input type='number' min='1' max='125' name='ch' value='" + std::to_string(state.rfChannel) + "'>";
        html += "<label>Beacon Interval (ms)</label><input type='number' min='100' max='2000' name='bms' value='" + std::to_string(state.beaconMs) + "'>";
        html += "<button type='submit'>Save to NVS &amp; Apply</button></form></div></body></html>";

        return html;
    }

} // namespace obu
