// What a driver is told about the _PSx method it asked for. No IOKit and no ACPICA in here: tests/device_power_test.cpp.
#pragma once

enum DevicePower { kPowerDone, kPowerNoSuchState, kPowerUnsupported, kPowerFailed };

// `there`: the device has a method _PS<state>; `ok`: it ran to its end (`run` is called only when it is there).
// A device that has none for state 0 is simply on (ACPI specification 7.3); any other state it can't be put into.
template <class There, class Run> DevicePower devicePower(unsigned state, There there, Run run) {
    if (state > 3) return kPowerNoSuchState;
    if (!there(state)) return state == 0 ? kPowerDone : kPowerUnsupported;
    return run(state) ? kPowerDone : kPowerFailed;
}
