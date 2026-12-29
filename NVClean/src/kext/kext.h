// kext.h: declarations shared by the IOKit side.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_KEXT_H
#define NVCLEAN_KEXT_H
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <pexpert/pexpert.h>
#include "irqguard.h"
#include "../mk.h"

void mk_init(void);
void mk_maps_init(void);
uint64_t mk_load_ns(void);              // nanoseconds since the driver loaded
void trace_init(void);
// keep.cpp: every line of the kernel's log that is ours, also as the property "NVClean log" of the card's PCI device
void keep_init(void);
void keep_card(IOPCIDevice *pci, bool taken);
void keep_line(const char *stamp, const char *line);
// When the platform gave the boot screen as the low 32 bits of an address inside BAR1 (bar1 above 4 GB), use the full
// address from then on.
void mk_boot_screen_rebase(IOPCIDevice *card, uint64_t bar1, uint64_t size);
bool mk_other_display(IOPCIDevice *card);       // a graphics device besides this one

// The GPU start is coming or running (on) or over (off). Until it is over, screen_opening (called when the framebuffer
// is opened, before WindowServer gets its mapping) waits.
void screen_start_pending(bool on);
void screen_opening(void);
// The same wait for a client that is about to open it, with no lock of the graphics family held.
void screen_client_wait(void);
bool screen_is_open(void);
// bootpic.cpp: the last picture before the start stays on the screen until WindowServer's first one, with a line of text.
void picture_keep(void);
void picture_line(const char *text, bool draw);
void picture_again(const char *when, bool last);
void picture_over(void);                 // called for the first frame that shows something (scanpipe.cpp)
// At the next release the kernel console moves to the surface in v (v_baseAddr a kernel virtual address).
void screen_move(const PE_Video *v);

// Panics during the start (panic.cpp): without it the panic text stays invisible while drawing is held, and this PC
// reboots a few seconds later.
void panic_watch_start(IOService *owner);
void panic_watch_over(bool ok);          // the start is over, and the card up or not: the panic text says so
void panic_watch_end(void);
// Why the machine last restarted, from the AMD chipset's own register, to the record.
void reset_reason_note(void);

void persist_init(IOService *owner);
int persist_open(uint32_t timeout_ms);
bool screen_wanted(void);       // somebody waits for the framebuffer, or has it (mk.cpp)
void persist_result(const char *result);
bool mk_threads_ran(void);         // a thread of ours was started: the kext stays (keep_unload)
void persist_not_started(const char *at);       // the start ended before its thread, at this stage (a literal): the record says so
void persist_restart_reason(const char *why);                       // both for the history line
void persist_lit(uint32_t width, uint32_t height, uint32_t milli_hz);
void persist_close(void);
#include "accelkeep.h"
// The desktop is drawn without the card from now on: marks the card's PCI device and takes Metal and the display pipes off its
// accelerator. false: it was so already. failed: a reason that counts against the next start (NVCleanFB::accelWatch reads it).
void program_id(uint8_t id[20], uint64_t *process); // the calling program: the hash of its code (strikes.h)
void nvc_restart(void);                             // the whole PC, in order if launchd still can (gpu.cpp)
int nvc_server_lost(void);                          // the WindowServer whose channel RM killed (gpuclient.cpp), 0: none
uint64_t nvc_server_jobs(void);                     // WindowServer's work on the card (accelJobsUnpack)
void nvc_card_busy(char *out, size_t n);            // for the log: the programs with work out on the card, the one that keeps others waiting first
void nvc_link_now(uint32_t *gen, uint32_t *lanes);  // the desktop's card, from its configuration space: PCIe generation (1: 2.5 GT/s) and lanes; 0: not known
bool nvc_desktop_card(void);                        // a card the desktop is, or was to be, drawn on in this start
bool nvc_accel_mark_off(IOPCIDevice *pci, const char *failed);
IOReturn nvc_metal_off(bool noAnswer, bool *did);   // the same for the Metal layer's gate (AGPU_METAL_OFF); no desktop on this card: an error
unsigned trace_panic_lines(char (*out)[200], unsigned max);         // panic context

// Checks done before the driver takes the card (NVCleanFB::probe): which BARs, and whether the host bridge
// decodes them. Fills the BARs and ids of desc; false (with a log line saying why) when the card must be left alone.
bool nvc_check_device(IOPCIDevice *pci, nvc_gpu_desc *desc);
bool nvc_kernel_ok(void);               // the kernel this driver is built for (else a log line, and the card is left alone)

bool gpuclient_init(void);              // gpuclient.cpp, before the GPU's service can be found

// NVCleanGPU: the running card, apart from any display. It starts the GPU (resource manager and GSP firmware) on its
// own thread, delivers its interrupts on a thread, and is published (registerService) once the GPU is up so that
// other clients can find it. The display part (NVCleanFB) is one client; a user-space interface for a Vulkan driver
// would hang off this service later.
class NVCleanGPU : public IOService {
    OSDeclareDefaultStructors(NVCleanGPU)
public:
    typedef void (*UpFn)(void *ctx, bool up);
    // The record of the last starts is there and the card not touched yet: false leaves it alone for this start.
    typedef bool (*RecordFn)(void *ctx, bool mayStart);
    static NVCleanGPU *create(IOPCIDevice *pci, const nvc_gpu_desc *desc);
    bool begin(UpFn fn, void *ctx, RecordFn record = nullptr);     // starts the start-up thread; fn runs on it when the GPU is up or failed
    void end();                         // before detach
    bool isUp() const { return up; }
    void keepClientsOut() { noClients = true; }     // before begin: the card will be stopped for a sleep (cardsleep.h)
    void rest();                        // before a system sleep, with the display off: resource manager and GSP stopped
    bool startAgain();                  // after it, as at boot; false: undone
    void pause();                       // nvc_sleep=2, the same two: resource manager and clients stay
    bool goOn(bool there);              // false: the card is lost for this start
    void free() override;
    // The GPU user client (gpuclient.cpp, AnathemaGPU.h): type AGPU_CLIENT_TYPE once the GPU is up.
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;

private:
    IOPCIDevice *pci;
    nvc_gpu_desc desc;
    IOWorkLoop *irqLoop;
    IOInterruptEventSource *irq;
    IOTimerEventSource *irqBack;        // switches a paused interrupt on again
    UpFn upFn;
    RecordFn recordFn;
    void *upCtx;
    bool up;
    volatile bool ended;
    bool noClients;
    bool setUpInterrupt();
    static void interrupt(OSObject *owner, IOInterruptEventSource *src, int count);
    static void interruptBack(OSObject *owner, IOTimerEventSource *timer);
    // interrupt-storm guard (on the interrupt's work loop only)
    nvc_irq_guard irqGuard;
    uint64_t irqTraceNs;
    static void thread(void *arg);
    static void progress(void *ctx, const char *stage, int done, int ok);
};


// NVCleanRender: a card without outputs (PCI class 0x0302, the second GPU of most laptops), which the framebuffer
// NVCleanFB leaves alone because the boot screen is not on it. Only the GPU core: no framebuffer, no console.
class NVCleanRender : public IOService {
    OSDeclareDefaultStructors(NVCleanRender)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

private:
    NVCleanGPU *gpu;
    static void gpuUp(void *ctx, bool up);
};

// Called by the kernel during a panic (property IOPlatformPanicAction).
class NVCleanPanic : public IOService {
    OSDeclareDefaultStructors(NVCleanPanic)
public:
    IOReturn callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4) override;
};

#endif
