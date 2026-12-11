#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace gcor
{

    struct WifiNetworkEntry
    {
        std::string ssid;
        int rssi = 0;
        bool secure = false;
    };

    /// Removes empty/hidden SSIDs, deduplicates identical SSIDs (keeping the
    /// strongest RSSI), and sorts strongest-first.
    inline void dedupeAndSortWifiNetworks(std::vector<WifiNetworkEntry> &networks)
    {
        std::vector<WifiNetworkEntry> unique;
        unique.reserve(networks.size());
        for (const auto &entry : networks)
        {
            if (entry.ssid.empty())
            {
                continue;
            }
            bool merged = false;
            for (auto &existing : unique)
            {
                if (existing.ssid == entry.ssid)
                {
                    if (entry.rssi > existing.rssi)
                    {
                        existing.rssi = entry.rssi;
                    }
                    existing.secure = existing.secure || entry.secure;
                    merged = true;
                    break;
                }
            }
            if (!merged)
            {
                unique.push_back(entry);
            }
        }
        std::sort(unique.begin(), unique.end(),
                  [](const WifiNetworkEntry &a, const WifiNetworkEntry &b)
                  {
                      if (a.rssi != b.rssi)
                      {
                          return a.rssi > b.rssi;
                      }
                      return a.ssid < b.ssid;
                  });
        networks.swap(unique);
    }

    inline std::string sanitizeJsonString(const std::string &src)
    {
        std::string out;
        out.reserve(src.size() + 4);
        for (unsigned char c : src)
        {
            if (c == '\\')
            {
                out += "\\\\";
            }
            else if (c == '"')
            {
                out += "\\\"";
            }
            else if (c == '\n' || c == '\r' || c < 0x20)
            {
                out.push_back(' ');
            }
            else
            {
                out.push_back(static_cast<char>(c));
            }
        }
        return out;
    }

    inline std::string formatWifiScanJson(const std::vector<WifiNetworkEntry> &networks,
                                            int scanError = 0)
    {
        std::string json = "{\"wifi_scan\":true";
        if (scanError != 0)
        {
            json += ",\"error\":" + std::to_string(scanError);
        }
        json += ",\"networks\":[";
        for (size_t i = 0; i < networks.size(); ++i)
        {
            if (i > 0)
            {
                json += ',';
            }
            const std::string ssid =
                networks[i].ssid.empty() ? "<Hidden Network>" : sanitizeJsonString(networks[i].ssid);
            json += "{\"ssid\":\"" + ssid +
                    "\",\"rssi\":" + std::to_string(networks[i].rssi) +
                    ",\"secure\":" + (networks[i].secure ? "true" : "false") + "}";
        }
        json += "]}";
        return json;
    }

} // namespace gcor
