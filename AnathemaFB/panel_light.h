// The service that offers AnathemaPlatform the panel's own PWM (panel_pwm.h). AnathemaPlatform knows whether the firmware's ACPI
// tables do it already; only if they don't it calls kPanelLightTake, and until then nothing is ever written.
#pragma once
#include "panel_pwm.h"

struct FBHW;
class IOService;
class AnathemaPanelPWM;

AnathemaPanelPWM *panelLightStart(IOService *on, FBHW *h, const PanelIO &io);   // nullptr: none. On return AnathemaPlatform has answered
void panelLightAgain(AnathemaPanelPWM *l);                                     // after a sleep or display off: lit as macOS had it
void panelLightStop(AnathemaPanelPWM *&l);                                     // the firmware's value back, no register access from here on
