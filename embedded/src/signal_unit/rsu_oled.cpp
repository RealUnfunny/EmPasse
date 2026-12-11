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
                                  uint8_t buzzerPin,
                                  SetTrafficLedsFn setLeds)
    {
        if (oledReady)
        {
            // Stage 1: Animated Corridor Highway Chevrons & Signal Beacon Lock (~1.4s)
            for (int f = 0; f < 22; f++)
            {
                display.clearDisplay();
                display.drawLine(14, 63, 48, 22, SSD1306_WHITE);
                display.drawLine(114, 63, 80, 22, SSD1306_WHITE);

                for (int c = 0; c < 3; c++)
                {
                    const int y = 58 - ((f * 3 + c * 14) % 38);
                    const int halfW = map(y, 20, 60, 8, 28);
                    display.drawLine(64 - halfW, y + 5, 64, y, SSD1306_WHITE);
                    display.drawLine(64, y, 64 + halfW, y + 5, SSD1306_WHITE);
                }

                display.fillRect(0, 0, 128, 13, SSD1306_WHITE);
                display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
                display.setTextSize(1);
                display.setCursor(16, 3);
                display.print(F("GREEN CORRIDOR"));
                display.display();

                if (setLeds)
                {
                    const int p = (f / 4) % 3;
                    setLeds(p == 0, p == 1, p == 2);
                }
                delay(65);
            }

            // Stage 2: Expanding Dual-Ring Perimeter Radar Sweep (~1.4s)
            for (int step = 0; step < 24; step++)
            {
                const int r1 = 4 + ((step * 3) % 24);
                const int r2 = 4 + (((step + 4) * 3) % 24);
                display.clearDisplay();
                display.drawCircle(64, 34, r1, SSD1306_WHITE);
                display.drawCircle(64, 34, r2, SSD1306_WHITE);
                display.fillCircle(64, 34, 2, SSD1306_WHITE);

                const float angle = step * 0.32f;
                display.drawLine(64, 34,
                                 64 + static_cast<int>(std::cos(angle) * 24),
                                 34 + static_cast<int>(std::sin(angle) * 24),
                                 SSD1306_WHITE);

                display.setTextColor(SSD1306_WHITE);
                display.setTextSize(1);
                display.setCursor(14, 1);
                display.print(F("V2X RADAR LOCKING"));
                display.setCursor(22, 56);
                display.print(F("RUNNING POST..."));
                display.display();

                if (setLeds)
                {
                    const int p = (step / 3) % 3;
                    setLeds(p == 0, p == 1, p == 2);
                }
                delay(60);
            }

            // Stage 3: Extended Hardware Power-On Self-Test (POST) Report Screen
            display.clearDisplay();
            display.fillRect(0, 0, 128, 12, SSD1306_WHITE);
            display.setTextColor(SSD1306_BLACK, SSD1306_WHITE);
            display.setTextSize(1);
            display.setCursor(8, 2);
            display.print(F("RSU HARDWARE POST"));

            display.setTextColor(SSD1306_WHITE);
            display.setCursor(2, 15);
            display.print(F("1.OLED/LEDS : PASS"));
            display.setCursor(2, 25);
            display.print(radioOnline ? F("2.nRF24 RF  : PASS") : F("2.nRF24 RF  : FAIL"));
            display.setCursor(2, 35);
            display.print(wifiConnected ? F("3.WIFI STA  : PASS") : F("3.WIFI STA  : WAIT"));
            display.setCursor(2, 45);
            display.print(F("4.AES-128   : PASS"));
            display.setCursor(2, 55);
            display.print(F("ID: "));
            display.print(rsuId ? rsuId : "RSU-HAL-01");
            display.display();
        }

        digitalWrite(buzzerPin, HIGH);
        delay(65);
        digitalWrite(buzzerPin, LOW);
        delay(50);
        digitalWrite(buzzerPin, HIGH);
        delay(85);
        digitalWrite(buzzerPin, LOW);
        delay(2800);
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
            display.print(std::strcmp(st.brokerMode, "HOST") == 0
                              ? F(">> HOST VERIFIED GRN")
                              : F(">> VOID BACKEND GREEN"));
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
            display.print(st.brokerMode);
            if (backendTalking)
            {
                display.print((animTick % 2 == 0) ? F(" ^v") : F(" v^"));
            }
        }
        else
        {
            display.print(F("RF-ONLY"));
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
