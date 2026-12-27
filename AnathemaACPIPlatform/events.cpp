// ACPI events: the SCI, the firmware's _Lxx/_Exx methods and Notify() to the devices' drivers. Copyright Anathema.
//
// Boot-arg anacpi_events: 1 on, 0 (the default) off, and then nothing here does anything. The stick scripts set it with
// M27_LAPTOP=1, whose drivers use the events. Off elsewhere because no real firmware's event methods have run on this yet.
#include "anacpi.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
void kprintf(const char *, ...);
}

// ACPICA asks for its interrupt while the tables are loaded, before there is an I/O APIC: kept here until startEvents.
static ACPI_OSD_HANDLER gSciHandler;
static void *gSciContext;
static UINT32 gSciIrq;

extern "C" ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 irq, ACPI_OSD_HANDLER handler, void *context) {
    gSciIrq = irq; gSciContext = context; gSciHandler = handler;
    return AE_OK;
}
extern "C" ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32, ACPI_OSD_HANDLER) { gSciHandler = NULL; return AE_OK; }

// On the work loop's thread, with the (level) interrupt held off until this returns: ACPICA may block in it.
static void sciAction(OSObject *, IOInterruptEventSource *, int) {
    if (gSciHandler) gSciHandler(gSciContext);
}

static bool wanted(void) {
    uint32_t on = 0;
    return PE_parse_boot_argn("anacpi_events", &on, sizeof(on)) && on;
}

static void nubData(ACPI_HANDLE, void *) {}

// As Apple's IOACPITypes.h says: kIOACPIMessageDeviceNotification, the code behind the argument. Drivers get it in
// message(), others by registerInterest(gIOGeneralInterest) on the nub.
static void notified(ACPI_HANDLE handle, UINT32 code, void *) {
    void *nub = NULL;
    if (ACPI_FAILURE(AcpiGetData(handle, nubData, &nub)) || !nub) return;
    UInt32 value = code;
    ((IOACPIPlatformDevice *)nub)->messageClients(kIOACPIMessageDeviceNotification, &value, sizeof(value));
}

// The devices whose _PRW GPE matters while the machine runs as well: the embedded controller and the buttons.
bool anacpiGPERuns(struct acpi_device_info *info) {
    static const char *const runtime[] = { "PNP0C09", "PNP0C0C", "PNP0C0D", "PNP0C0E" };
    for (const char *id : runtime)
        if ((info->Valid & ACPI_VALID_HID) && !strcmp(info->HardwareId.String, id)) return true;
    return false;
}

// A GPE that any other device's _PRW names only wakes the machine. Those stay off; a level one could fire for ever.
static void markWakeGPE(ACPI_HANDLE handle) {
    ACPI_BUFFER out = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(handle, (char *)"_PRW", NULL, &out, ACPI_TYPE_PACKAGE))) return;
    ACPI_OBJECT *prw = (ACPI_OBJECT *)out.Pointer;
    ACPI_DEVICE_INFO *info;
    if (prw->Package.Count >= 2 && prw->Package.Elements[0].Type == ACPI_TYPE_INTEGER &&
        ACPI_SUCCESS(AcpiGetObjectInfo(handle, &info))) {
        if (!anacpiGPERuns(info)) AcpiSetupGpeForWake(handle, NULL, (UINT32)prw->Package.Elements[0].Integer.Value);
        ACPI_FREE(info);
    }
    AcpiOsFree(prw);
}

// For each nub as it is made. It is attached to its namespace node, so that a notification finds its way back.
void AnathemaPlatform::prepareEvents(void *handle, IOACPIPlatformDevice *nub) {
    if (!wanted()) return;
    ACPI_STATUS s = AcpiAttachData((ACPI_HANDLE)handle, nubData, nub);
    if (ACPI_FAILURE(s)) IOLog("AnathemaACPI: %s gets no ACPI events: %s\n", nub->getName(), AcpiFormatException(s));
    markWakeGPE((ACPI_HANDLE)handle);
}

// Last, when every nub exists.
void AnathemaPlatform::startEvents() {
    if (!wanted()) return;
    if (!gSciHandler || !ioapic) { IOLog("AnathemaACPI: no ACPI events, there is no SCI\n"); return; }
    UInt32 gsi = gSciIrq;
    uint8_t flags = 3;                                      // the ACPI default: level, active low
    if (gsi < 16) {
        if (overrideFlags[gsi] || overrideGSI[gsi] != gsi) flags = overrideFlags[gsi];
        gsi = overrideGSI[gsi];
    }
    if (gsi >= ioapic->count) { IOLog("AnathemaACPI: SCI on GSI %u, which no I/O APIC has\n", (unsigned)gsi); return; }
    ioapic->flags[gsi] = flags;

    IOPlatformDevice *nub = OSTypeAlloc(IOPlatformDevice);
    uint32_t spec[2] = { gsi, flags };
    OSData *d = OSData::withBytes(spec, sizeof(spec));
    const OSObject *one = d, *name = ioapicName;
    OSArray *specifiers = d ? OSArray::withObjects(&one, 1) : NULL, *controllers = OSArray::withObjects(&name, 1);
    IOWorkLoop *loop = IOWorkLoop::workLoop();
    IOInterruptEventSource *sci = NULL;
    if (nub && nub->init() && specifiers && controllers) {
        nub->setName("acpi-sci");
        nub->setProperty(gIOInterruptControllersKey, controllers);
        nub->setProperty(gIOInterruptSpecifiersKey, specifiers);
        if (nub->attach(this)) sci = IOInterruptEventSource::interruptEventSource(this, sciAction, nub, 0);
    }
    OSSafeReleaseNULL(d); OSSafeReleaseNULL(specifiers); OSSafeReleaseNULL(controllers);
    if (!loop || !sci || loop->addEventSource(sci) != kIOReturnSuccess) {
        IOLog("AnathemaACPI: the SCI (GSI %u) did not register\n", (unsigned)gsi);
        OSSafeReleaseNULL(sci); OSSafeReleaseNULL(loop);
        if (nub) { nub->detach(this); nub->release(); }
        return;
    }
    ACPI_STATUS s = AcpiInstallNotifyHandler(ACPI_ROOT_OBJECT, ACPI_ALL_NOTIFY, notified, NULL);
    if (ACPI_FAILURE(s)) {                                  // the drivers go on asking, as without events
        IOLog("AnathemaACPI: no ACPI events: %s\n", AcpiFormatException(s));
        loop->removeEventSource(sci);
        sci->release(); loop->release(); nub->detach(this); nub->release();
        return;
    }
    sci->enable();
    s = AcpiUpdateAllGpes();
    if (!setProperty("AnathemaACPIEvents", true))        // drivers that find it need not poll
        IOLog("AnathemaACPI: no memory to say that there are ACPI events, the drivers go on asking\n");
    IOLog("AnathemaACPI: events on GSI %u (%s, active %s): %s\n", (unsigned)gsi, flags & 1 ? "level" : "edge",
          flags & 2 ? "low" : "high", AcpiFormatException(s));
}
