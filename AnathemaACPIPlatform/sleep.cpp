// System sleep: ACPI S3 (suspend to RAM), the wake sources and the RTC alarm. Copyright Anathema.
//
// What XNU expects of the platform driver (iokit/Kernel/IOCPU.cpp, osfmk/i386/acpi.c in Apple's published source):
// IOCPUSleepKernel calls haltCPU() on every other CPU and takes it off line itself, then haltCPU() on the boot CPU.
// That call is the sleep: it returns once the machine is awake again. acpi_sleep_kernel saves the CPU, calls back with
// interrupts off for the registers to be written, and returns after the firmware jumped to acpi_install_wake_handler's
// address. The kernel restores the CPU, its local APIC, MTRRs and time base; everything else of the platform is ours.
#include "anacpi.h"
#include "sleep_guard.h"
#include "wake_light.h"
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
#include "acevents.h"
void kprintf(const char *, ...);
typedef void (*acpi_sleep_callback)(void *refcon);
void acpi_sleep_kernel(acpi_sleep_callback func, void *refcon);
}

// ---- wake sources: the devices with a _PRW that can end S3 ----

struct WakeDevice {
    ACPI_HANDLE device, gpeBlock;
    UINT32 gpe;
    char name[5];
    bool enabled;
};
enum { kMaxWakeDevices = 48 };
static WakeDevice gWake[kMaxWakeDevices];
static unsigned gWakeCount;

// The user's own switches always wake the machine: lid, power and sleep button, and a PS/2 keyboard. Anything else
// (USB, network, PCI ports) is left to its driver, through setDeviceWakeEnable: a source nobody asked for ends a
// sleep at once on many boards.
static bool wakesByDefault(ACPI_DEVICE_INFO *info) {
    static const char *const ids[] = { "PNP0C0C", "PNP0C0D", "PNP0C0E", "PNP0303", "PNP030B", "PNP0320" };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        if ((info->Valid & ACPI_VALID_HID) && !strcmp(info->HardwareId.String, ids[i])) return true;
        if (info->Valid & ACPI_VALID_CID)
            for (UINT32 c = 0; c < info->CompatibleIdList.Count; c++)
                if (!strcmp(info->CompatibleIdList.Ids[c].String, ids[i])) return true;
    }
    return false;
}

static void setWake(WakeDevice *w, bool enable) {
    if (w->enabled == enable) return;
    if (ACPI_SUCCESS(AcpiSetGpeWakeMask(w->gpeBlock, w->gpe, enable ? ACPI_GPE_ENABLE : ACPI_GPE_DISABLE))) w->enabled = enable;
}

static ACPI_STATUS addWakeDevice(ACPI_HANDLE device, UINT32, void *events, void **) {
    ACPI_BUFFER out = { ACPI_ALLOCATE_BUFFER, NULL };
    if (gWakeCount >= kMaxWakeDevices || ACPI_FAILURE(AcpiEvaluateObject(device, (char *)"_PRW", NULL, &out))) return AE_OK;
    ACPI_OBJECT *p = (ACPI_OBJECT *)out.Pointer;
    if (p && p->Type == ACPI_TYPE_PACKAGE && p->Package.Count >= 2 && p->Package.Elements[1].Type == ACPI_TYPE_INTEGER &&
        p->Package.Elements[1].Integer.Value >= ACPI_STATE_S3) {
        WakeDevice w = { device, NULL, 0, { 0 }, false };
        ACPI_OBJECT *e = &p->Package.Elements[0];
        bool ok = false;
        if (e->Type == ACPI_TYPE_INTEGER) {
            w.gpe = (UINT32)e->Integer.Value; ok = true;
        } else if (e->Type == ACPI_TYPE_PACKAGE && e->Package.Count == 2 &&       // a GPE block device and an index
                   e->Package.Elements[0].Type == ACPI_TYPE_LOCAL_REFERENCE && e->Package.Elements[1].Type == ACPI_TYPE_INTEGER) {
            w.gpeBlock = e->Package.Elements[0].Reference.Handle; w.gpe = (UINT32)e->Package.Elements[1].Integer.Value; ok = true;
        }
        ACPI_DEVICE_INFO *info;
        if (ok && ACPI_SUCCESS(AcpiGetObjectInfo(device, &info))) {
            memcpy(w.name, &info->Name, 4);
            if (ACPI_SUCCESS(AcpiSetupGpeForWake(device, w.gpeBlock, w.gpe))) {
                if (wakesByDefault(info)) setWake(&w, true);
                // ACPICA has just turned it off for the time the machine runs, when a lid still has to report
                if (events && anacpiGPERuns(info)) AcpiEnableGpe(w.gpeBlock, w.gpe);
                gWake[gWakeCount++] = w;
            }
            ACPI_FREE(info);
        }
    }
    if (out.Pointer) AcpiOsFree(out.Pointer);
    return AE_OK;
}

IOReturn AnathemaPlatform::setDeviceWakeEnable(IOACPIPlatformDevice *device, bool enable) {
    for (unsigned i = 0; i < gWakeCount; i++)
        if (gWake[i].device == (ACPI_HANDLE)device->getDeviceHandle()) {
            setWake(&gWake[i], enable);
            return gWake[i].enabled == enable ? kIOReturnSuccess : kIOReturnError;
        }
    return kIOReturnUnsupported;
}

// _DSW (or the older _PSW): tells the device's own AML that it is to wake the machine, or no longer
static void armDevices(bool arm) {
    for (unsigned i = 0; i < gWakeCount; i++) {
        if (!gWake[i].enabled) continue;
        ACPI_OBJECT in[3];
        in[0].Type = in[1].Type = in[2].Type = ACPI_TYPE_INTEGER;
        in[0].Integer.Value = arm; in[1].Integer.Value = arm ? ACPI_STATE_S3 : ACPI_STATE_S0; in[2].Integer.Value = 0;
        ACPI_OBJECT_LIST args = { 3, in };
        if (AcpiEvaluateObject(gWake[i].device, (char *)"_DSW", &args, NULL) == AE_NOT_FOUND) {
            args.Count = 1;
            AcpiEvaluateObject(gWake[i].device, (char *)"_PSW", &args, NULL);
        }
    }
}

// ---- alarms: the root domain hands each kind over as a PM setting ----

struct Alarm { const char *setting, *wakeType; bool relative; long at; };    // at: UTC seconds, or seconds from sleep
static Alarm gAlarms[] = {      // the wake types are IOPMrootDomain.cpp's: User and Alarm light the display, the others do not
    { "WakeByCalendarDate",          "Alarm",        false, 0 },
    { "WakeRelativeToSleep",         "Alarm",        true,  0 },
    { "MaintenanceWakeCalendarDate", "Maintenance",  false, 0 },
    { "SleepServiceWakeCalendarKey", "SleepService", false, 0 },
};
enum { kAlarms = sizeof(gAlarms) / sizeof(gAlarms[0]) };
static OSObject *gAlarmHandle;

static IOReturn alarmSet(OSObject *, const OSSymbol *type, OSObject *value, uintptr_t) {
    for (int i = 0; i < kAlarms; i++) {
        if (!type->isEqualTo(gAlarms[i].setting)) continue;
        long at = 0;
        if (gAlarms[i].relative) {
            OSNumber *n = OSDynamicCast(OSNumber, value);
            if (!n) return kIOReturnBadArgument;
            at = n->unsigned32BitValue();
        } else {
            OSData *d = OSDynamicCast(OSData, value);
            if (!d || d->getLength() < sizeof(IOPMCalendarStruct)) return kIOReturnBadArgument;
            const IOPMCalendarStruct *c = (const IOPMCalendarStruct *)d->getBytesNoCopy();
            if (c->year) at = anacpiSeconds(c->year, c->month, c->day, c->hour, c->minute, c->second);
        }
        gAlarms[i].at = at;
        return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

// the earliest alarm, written to the RTC. Returns its index, or -1.
static int armAlarm(AnathemaPlatform *platform) {
    long now = platform->getGMTTimeOfDay(), best = 0;
    int which = -1;
    for (int i = 0; i < kAlarms; i++) {
        if (!gAlarms[i].at) continue;
        long at = gAlarms[i].relative ? now + gAlarms[i].at : gAlarms[i].at;
        if (at <= now + 1) {
            if (at < now - 1) continue;
            at = now + 2;               // due while we were going to sleep: wake at once, the clock has a 1 s step
        }
        if (which < 0 || at < best) { best = at; which = i; }
    }
    if (which >= 0 && !anacpiSetAlarm(best, now, AcpiGbl_FADT.DayAlarm, AcpiGbl_FADT.MonthAlarm)) {
        kprintf("AnathemaACPI: the alarm in %ld s is further away than this RTC can hold\n", best - now);
        which = -1;
    }
    if (which >= 0) kprintf("AnathemaACPI: %s alarm in %ld s\n", gAlarms[which].setting, best - now);
    return which;
}

// ---- PCI interrupt links: the chipset forgets the routing _SRS set ----

struct Link { ACPI_HANDLE handle; ACPI_BUFFER saved; };
static Link gLinks[16];
static unsigned gLinkCount;

void anacpiUsesLink(void *handle) {
    for (unsigned i = 0; i < gLinkCount; i++) if (gLinks[i].handle == handle) return;
    if (gLinkCount < 16) gLinks[gLinkCount++].handle = handle;
}
static void saveLinks() {
    for (unsigned i = 0; i < gLinkCount; i++) {
        gLinks[i].saved.Length = ACPI_ALLOCATE_BUFFER; gLinks[i].saved.Pointer = NULL;
        if (ACPI_FAILURE(AcpiGetCurrentResources(gLinks[i].handle, &gLinks[i].saved))) gLinks[i].saved.Pointer = NULL;
    }
}
static void restoreLinks() {
    for (unsigned i = 0; i < gLinkCount; i++) {
        if (!gLinks[i].saved.Pointer) continue;
        AcpiSetCurrentResources(gLinks[i].handle, &gLinks[i].saved);
        AcpiOsFree(gLinks[i].saved.Pointer);
        gLinks[i].saved.Pointer = NULL;
    }
}

// ---- the sleep itself ----

static bool gCanSleep;

// After failures in a row the root domain is asked to stay awake, so a closed lid leaves the machine dark but running.
// Not from sleepMachine itself: the root domain is in the middle of its sleep there.
static SleepGuard gGuard;
static thread_call_t gStayAwake;
static void stayAwake(thread_call_param_t, thread_call_param_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    enum { kOn = 255 };         // kIOPMDriverAssertionLevelOn, which no header of the SDK defines
    root->createPMAssertion(kIOPMDriverAssertionCPUBit, kOn, root, "AnathemaACPI: sleep fails");
    IOLog("AnathemaACPI: sleep failed %d times in a row, not tried again before the next start\n", gGuard.failed);
}
static void tried(bool slept) { if (gGuard.tried(slept) && gStayAwake) thread_call_enter(gStayAwake); }

// After a full wake: is the display dark because of an order from before the sleep (wake_light.h)? Then it is lit.
// IORequestIdle = false is the display driver's own way to end such an order and report activity. anwakelight=0 leaves it out.
static_assert(WakeLight::kGraphics == (uint32_t)kIOPMSystemCapabilityGraphics && WakeLight::kDidChange == (uint32_t)kIOPMSystemCapabilityDidChange, "RootDomain.h");
static WakeLight gWakeLight;
static thread_call_t gLook;
static bool isTrue(IOService *s, const char *key) {
    OSObject *o = s->copyProperty(key);
    bool yes = o == kOSBooleanTrue;
    OSSafeReleaseNULL(o);
    return yes;
}
static void look(thread_call_param_t, thread_call_param_t) {
    IOService *root = IOService::getPMRootDomain();
    OSDictionary *match = IOService::serviceMatching("IODisplayWrangler");
    IOService *displays = match ? IOService::copyMatchingService(match) : NULL;
    OSDictionary *awake = OSDictionary::withCapacity(1);
    if (displays && awake && awake->setObject("IORequestIdle", kOSBooleanFalse)) {
        unsigned state = displays->getPowerState();
        if (gWakeLight.light(state, isTrue(root, "AppleClamshellState") && isTrue(root, "AppleClamshellCausesSleep"))) {
            IOReturn r = displays->setProperties(awake);
            IOLog("AnathemaACPI: the display was still dark (%u) after a full wake, lit now (0x%x)\n", state, r);
        }
    }
    OSSafeReleaseNULL(awake);
    OSSafeReleaseNULL(displays);
    OSSafeReleaseNULL(match);
}
static IOReturn capabilityChanged(void *, void *, UInt32 message, IOService *, void *argument, vm_size_t) {
    if (message != kIOMessageSystemCapabilityChange || !argument) return kIOReturnUnsupported;
    const IOPMSystemCapabilityChangeParameters *c = (const IOPMSystemCapabilityChangeParameters *)argument;
    switch (gWakeLight.changed(c->changeFlags, c->fromCapabilities, c->toCapabilities)) {
    case WakeLight::kLookLater: {
        uint64_t when;
        clock_interval_to_deadline(WakeLight::kLookAfterMs, kMillisecondScale, &when);
        thread_call_enter_delayed(gLook, when);
        break;
    }
    case WakeLight::kDontLook: thread_call_cancel(gLook); break;
    case WakeLight::kNothing: break;
    }
    return kIOReturnSuccess;
}

void AnathemaPlatform::startSleep(void) {
    UINT8 a, b;
    // PM1 control in memory space would need a mapping made with interrupts off (AcpiOsReadMemory): not attempted
    bool ports = AcpiGbl_FADT.XPm1aControlBlock.SpaceId == ACPI_ADR_SPACE_SYSTEM_IO || AcpiGbl_FADT.Pm1aControlBlock;
    bool machine = !AcpiGbl_ReducedHardware && ports && AcpiGbl_FACS && ACPI_SUCCESS(AcpiGetSleepTypeData(ACPI_STATE_S3, &a, &b));
    gCanSleep = machine && anacpiHasS3Block();
    if (!gCanSleep) { IOLog("AnathemaACPI: no sleep, %s\n", machine ? "the loader has not prepared it" : "no S3 on this machine"); return; }
    gStayAwake = thread_call_allocate(stayAwake, NULL);
    uint32_t wakeLight = 1;
    PE_parse_boot_argn("anwakelight", &wakeLight, sizeof(wakeLight));
    if (wakeLight && (!(gLook = thread_call_allocate(look, NULL)) || !registerPrioritySleepWakeInterest(capabilityChanged, this)))
        IOLog("AnathemaACPI: can't see to the display after a wake\n");
    AcpiGetDevices(NULL, addWakeDevice, getProperty("AnathemaACPIEvents"), NULL);      // set by startEvents
    for (unsigned i = 0; i < gWakeCount; i++)
        IOLog("AnathemaACPI: %s can wake the machine (GPE 0x%x)%s\n", gWake[i].name, (unsigned)gWake[i].gpe, gWake[i].enabled ? ", enabled" : "");
    const OSSymbol *settings[kAlarms + 1];
    bool all = true;
    for (int i = 0; i < kAlarms; i++) all = (settings[i] = OSSymbol::withCString(gAlarms[i].setting)) && all;
    settings[kAlarms] = NULL;
    if (all) getPMRootDomain()->registerPMSettingController(settings, alarmSet, this, 0, &gAlarmHandle);
    else IOLog("AnathemaACPI: no memory for the alarms, the PC won't wake at a set time\n");
    for (int i = 0; i < kAlarms; i++) OSSafeReleaseNULL(settings[i]);
}

bool anacpiCanSleep(void) { return gCanSleep; }

static bool gAlarmArmed, gStillAwake;
static void enterS3(void *) {       // interrupts are off and stay off
    if (gAlarmArmed) {
        AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_STATUS, ACPI_CLEAR_STATUS);
        AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_ENABLE_EVENT);
    }
    ACPI_STATUS s = AcpiEnterSleepState(ACPI_STATE_S3);
    gStillAwake = true;
    kprintf("AnathemaACPI: still awake after the S3 request: %s\n", AcpiFormatException(s));
}

static void stayUp(void *) {}

void AnathemaPlatform::sleepMachine(void) {
    static unsigned cycle;
    cycle++;
    IOPMrootDomain *root = getPMRootDomain();
    root->setProperty("Wake Type", "");
    root->setProperty("Wake Reason", "");

    armDevices(true);
    saveLinks();
    uint64_t vector = gCanSleep ? anacpiWakeVector() : 0;
    ACPI_STATUS s = vector ? AcpiEnterSleepStatePrep(ACPI_STATE_S3) : AE_NOT_FOUND;     // _PTS
    if (ACPI_FAILURE(s)) {
        kprintf("AnathemaACPI: cannot sleep: %s\n", AcpiFormatException(s));
        // The kernel has halted the other CPUs, and only its own way out of a sleep gets them ready to start again: without
        // it the PC restarted as they came back.
        boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
        if (ioapic) ioapic->save();
        acpi_sleep_kernel(stayUp, NULL);
        if (ioapic) ioapic->restore();
        ml_set_interrupts_enabled(interrupts);
        if (vector) { AcpiLeaveSleepStatePrep(ACPI_STATE_S3); AcpiLeaveSleepState(ACPI_STATE_S3); }     // _WAK undoes half a _PTS
        restoreLinks(); armDevices(false);
        tried(false);
        return;
    }
    int alarm = armAlarm(this);
    gAlarmArmed = alarm >= 0;
    gStillAwake = false;
    kprintf("AnathemaACPI: sleep %u, entering S3\n", cycle);

    boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
    if (ioapic) ioapic->save();
    AcpiSetFirmwareWakingVector(vector, 0);
    acpi_sleep_kernel(enterS3, NULL);

    // awake: same CPU, same stack, interrupts off, the chipset as the firmware left it
    AcpiSetFirmwareWakingVector(0, 0);
    AcpiEnable();                   // SCI_EN is the firmware's to set on an S3 resume, and not all do
    UINT32 pm1 = 0;
    AcpiHwRegisterRead(ACPI_REGISTER_PM1_STATUS, &pm1);
    const char *gpeName = NULL;
    for (unsigned i = 0; i < gWakeCount && !gpeName; i++) {
        ACPI_EVENT_STATUS es = 0;
        if (gWake[i].enabled && ACPI_SUCCESS(AcpiGetGpeStatus(gWake[i].gpeBlock, gWake[i].gpe, &es)) && (es & ACPI_EVENT_FLAG_STATUS_SET))
            gpeName = gWake[i].name;
    }
    AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_DISABLE_EVENT);
    bool rtcFired = anacpiClearAlarm();
    AcpiLeaveSleepStatePrep(ACPI_STATE_S3);
    anacpiMaskPIC();
    if (ioapic) ioapic->restore();
    ml_set_interrupts_enabled(interrupts);

    AcpiLeaveSleepState(ACPI_STATE_S3);     // _WAK, the run-time GPEs, the power button
    restoreLinks();
    armDevices(false);
    bool slept = !gStillAwake && !anacpiNeverSlept();
    if (!slept) kprintf("AnathemaACPI: sleep %u, this PC did not enter S3\n", cycle);
    tried(slept);

    // The root domain reads these next. Without a type it takes the wake for one of its own and leaves the display off
    // (a dark wake), so everything that is not a timer counts as the user.
    bool byAlarm = alarm >= 0 && ((pm1 & ACPI_BITMASK_RT_CLOCK_STATUS) || rtcFired) && !gpeName;
    const char *reason = byAlarm ? "RTC" : gpeName ? gpeName : (pm1 & ACPI_BITMASK_POWER_BUTTON_STATUS) ? "PWRB"
                       : (pm1 & ACPI_BITMASK_SLEEP_BUTTON_STATUS) ? "SLPB" : "unknown";
    const char *type = byAlarm ? gAlarms[alarm].wakeType : "User";
    if (byAlarm) gAlarms[alarm].at = 0;
    for (int i = 0; i < kAlarms; i++) if (gAlarms[i].relative) gAlarms[i].at = 0;      // good for one sleep
    root->setProperty("Wake Type", type);
    root->setProperty("Wake Reason", reason);
    kprintf("AnathemaACPI: sleep %u, awake: %s (%s), PM1 status 0x%x\n", cycle, reason, type, (unsigned)pm1);
}
