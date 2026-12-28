// What AnathemaPlatform asks a display driver's panel light (AnathemaFB's class AnathemaPanelPWM) through
// callPlatformFunction(kPanelLightCall, false, (void *)what, (void *)level, uint32_t *out, nullptr). Levels are 0..100, even steps for the eye.
#pragma once
#define kPanelLightCall "AnathemaPanelLight"
#define kPanelLightClass "AnathemaPanelPWM"
enum {
    kPanelLightTake = 1,        // nobody else sets this panel's light: from now on you may
    kPanelLightSet = 2,         // level, or kPanelLightOff
    kPanelLightGet = 3,         // the level now, into out
};
enum : unsigned { kPanelLightOff = 0xffffffff };
