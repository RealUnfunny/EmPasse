#pragma once

#include "rsu_config.h"

#include <Adafruit_SSD1306.h>
#include <cstdint>

namespace rsu
{

    struct OledRenderState
    {
        bool oledReady = false;
        bool radioOnline = false;
        bool wifiConnected = false;
        bool insidePerimeter = false;
        bool lastRpdHigh = false;
        bool useRpdPerimeterGate = true;
        bool backendTalking = false;
        bool stuckEntered = false;
        TrafficPhase currentPhase = TrafficPhase::NormalRed;
        uint32_t lastValidNonce = 0;
        uint32_t nowMs = 0;
        const char *brokerMode = "HOST";
        const char *wifiSsid = ".xlsx";
        const char *ambUnitId = "KA-01-ALS-01";
    };

    using SetTrafficLedsFn = void (*)(bool r, bool y, bool g);

    void playOpeningBootAnimation(Adafruit_SSD1306 &display,
                                  bool oledReady,
                                  bool radioOnline,
                                  bool wifiConnected,
                                  const char *rsuId,
                                  const char *wifiSsid,
                                  uint8_t buzzerPin,
                                  SetTrafficLedsFn setLeds);

    void renderOledScreen(Adafruit_SSD1306 &display, const OledRenderState &st);

} // namespace rsu
