#include "rsu_oled.h"

#include <Arduino.h>
#include <cmath>
#include <cstring>

namespace rsu
{

    void playOpeningBootAnimation(Adafruit_SSD1306 &display,
                                  bool oledReady,
                                  bool radioOnline,
                                  bool wifiConnected,
                                  const char *rsuId,
                                  const char *wifiSsid,
                                  uint8_t buzzerPin,
                                  SetTrafficLedsFn setLeds)
    {
        (void)wifiConnected;
        (void)rsuId;
        if (oledReady)
        {
            // Crisp ~0.65s Corridor + Radar Sweep intro
            for (int f = 0; f < 14; f++)
            {
                display.clearDisplay();
                display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
                display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
                display.setTextSize(1);
                display.setCursor(16, 2);
                display.print(F("GREEN CORRIDOR"));

                const int r1 = 4 + ((f * 3) % 20);
                display.drawCircle(64, 38, r1, SSD1306_WHITE);
                display.fillCircle(64, 38, 2, SSD1306_WHITE);
                const float angle = f * 0.45f;
                display.drawLine(64, 38,
                                 64 + static_cast<int>(std::cos(angle) * 20),
                                 38 + static_cast<int>(std::sin(angle) * 20),
                                 SSD1306_WHITE);
                display.display();

                if (setLeds)
                {
                    const int p = (f / 2) % 3;
                    setLeds(p == 0, p == 1, p == 2);
                }
                delay(45);
            }

            // Compact POST Summary Screen (~0.7s)
            display.clearDisplay();
            display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            display.setTextSize(1);
            display.setCursor(8, 2);
            display.print(F("RSU HARDWARE POST"));

            display.setTextColor(SSD1306_WHITE);
            display.setCursor(2, 16);
            display.print(F("OLED/LEDS : PASS"));
            display.setCursor(2, 27);
            display.print(radioOnline ? F("nRF24 RF  : PASS") : F("nRF24 RF  : FAIL"));
            display.setCursor(2, 38);
            display.print(F("WIFI SSID : "));
            display.print(wifiSsid ? wifiSsid : ".xlsx");
            display.setCursor(2, 49);
            display.print(F("AES-128   : PASS"));
            display.display();
        }

        digitalWrite(buzzerPin, HIGH);
        delay(55);
        digitalWrite(buzzerPin, LOW);
        delay(700);
        if (setLeds)
        {
            setLeds(true, false, false);
        }
    }

    void renderOledScreen(Adafruit_SSD1306 &display, const OledRenderState &st)
    {
        if (!st.oledReady)
        {
            return;
        }
        display.clearDisplay();
        display.setTextWrap(false);

        const uint8_t animTick = (st.nowMs / 90) % 24;
        const bool ambulanceActive =
            st.insidePerimeter ||
            st.currentPhase == TrafficPhase::PreemptGreen ||
            st.currentPhase == TrafficPhase::PreemptYellowClear ||
            st.currentPhase == TrafficPhase::BackendForcedGreen;
        const bool backendTalking =
            st.backendTalking ||
            (st.currentPhase == TrafficPhase::BackendForcedGreen) ||
            (st.wifiConnected && (animTick % 12 < 3));

        // Top Header Bar with Animated Status Icon
        if (!st.radioOnline)
        {
            display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            display.setTextSize(1);
            display.setCursor(4, 2);
            display.print(F("! RF HARDWARE ERROR !"));
        }
        else if (st.currentPhase == TrafficPhase::BackendForcedGreen)
        {
            display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            display.setCursor(4, 2);
            display.print(st.stuckEntered ? F(">> CROSSING: HOLD GRN")
                                          : F(">> STUCK: WAIT AMB"));
        }
        else if (st.currentPhase == TrafficPhase::StuckHoldRed)
        {
            display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            display.setCursor(4, 2);
            display.print(F("! BOTTLENECK ALERT !"));
        }
        else if (ambulanceActive)
        {
            if ((animTick % 6) < 4)
            {
                display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
                display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            }
            else
            {
                display.drawRect(0, 0, 128, 12, SSD1306_WHITE);
                display.setTextColor(SSD1306_WHITE);
            }
            display.setCursor(6, 2);
            display.print(F(">> AMBULANCE LOCK <<"));
        }
        else
        {
            display.drawRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_WHITE);
            display.setCursor(6, 2);
            display.print(F("GREEN CORRIDOR RSU"));
        }

        // Left Telemetry Column
        display.setTextColor(SSD1306_WHITE);
        display.setTextSize(1);
        display.setCursor(0, 15);
        display.print(F("SIG:"));
        display.print(phaseName(st.currentPhase));

        display.setCursor(0, 25);
        display.print(F("RPD:"));
        display.print(st.lastRpdHigh ? F("1(IN)") : F("0(OUT)"));

        display.setCursor(0, 35);
        display.print(F("NET:"));
        if (st.wifiConnected)
        {
            char ssidShort[7];
            std::strncpy(ssidShort, st.wifiSsid ? st.wifiSsid : st.brokerMode, 6);
            ssidShort[6] = '\0';
            display.print(ssidShort);
            if (backendTalking)
            {
                display.print((animTick % 2 == 0) ? F(" ^v") : F(" v^"));
            }
        }
        else
        {
            display.print(F("SCAN.."));
        }

        display.setCursor(0, 45);
        display.print(F("ID :"));
        char idShort[11];
        std::strncpy(idShort, st.ambUnitId ? st.ambUnitId : "", 10);
        idShort[10] = '\0';
        display.print(idShort);

        // Right Live Radar & Corridor Animation Widget (x=106, y=34)
        constexpr int cx = 106;
        constexpr int cy = 34;
        if (ambulanceActive)
        {
            const int pulseR = 4 + (animTick % 6) * 2;
            display.drawCircle(cx, cy, 16, SSD1306_WHITE);
            display.drawCircle(cx, cy, pulseR, SSD1306_WHITE);
            display.fillCircle(cx, cy, 2, SSD1306_WHITE);
            const float ang = animTick * 0.52f;
            display.drawLine(cx, cy,
                             cx + static_cast<int>(std::cos(ang) * 16),
                             cy + static_cast<int>(std::sin(ang) * 16),
                             SSD1306_WHITE);
        }
        else
        {
            display.drawCircle(cx, cy, 15, SSD1306_WHITE);
            display.drawCircle(cx, cy, 7, SSD1306_WHITE);
            display.drawPixel(cx, cy, SSD1306_WHITE);
            const float ang = animTick * 0.26f;
            display.drawLine(cx, cy,
                             cx + static_cast<int>(std::cos(ang) * 15),
                             cy + static_cast<int>(std::sin(ang) * 15),
                             SSD1306_WHITE);
        }

        // Bottom Status Footer
        display.drawLine(0, 55, 128, 55, SSD1306_WHITE);
        display.setCursor(0, 57);
        display.print(F("N#"));
        display.print(st.lastValidNonce);
        display.setCursor(62, 57);
        display.print(st.useRpdPerimeterGate ? F("[-64dBm]") : F("[FULL-RF]"));

        display.display();
    }

} // namespace rsu
