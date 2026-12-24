// What the Metal layer's gate (metal/runtime/gate.m) sets on AnathemaGA from WindowServer (AnathemaGA.cpp ga_setProperties),
// whatever the display's driver is. With display pipes on and no Metal device the screen stays black, so when the layer
// can't draw, Metal and pipes go off for the rest of the boot and WindowServer composites in software. C, for both sides.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define kAnaMetalOffKey "AnathemaMetalOff"       // true: no Metal and no pipes from now on
#define kAnaMetalOffWhyKey "AnathemaMetalOffWhy" // the reason with it, in plain words, for the kernel's log
#define kAnaMetalTriesKey "AnathemaMetalTries"   // WindowServers in a row that ended soon after they took a Metal device
#define kAnaMetalMaxTries 3

static inline bool anaMetalSwitchAllowed(uint32_t uid) { return uid == 0 || uid == 88; } // root, _windowserver
// a driver that takes WindowServer down with it is given up after three times instead of trying for ever
static inline bool anaMetalGivenUp(uint32_t tries) { return tries >= kAnaMetalMaxTries; }
