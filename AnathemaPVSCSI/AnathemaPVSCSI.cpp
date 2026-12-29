// SPDX-License-Identifier: MIT
// VMware's paravirtual disk controller (15ad:07c0) for macOS 27. src/pvscsi.cpp is the controller itself; this file puts
// it under Apple's IOSCSIParallelInterfaceController, which finds the disks and turns block requests into SCSI commands.
//
// Order at the start, given by the family: CreateDeviceInterrupt (the device is ours: reset it), InitializeController
// (memory), StartController (rings, bus mastering, interrupts), then the targets are made and searched for disks.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/scsi/spi/IOSCSIParallelInterfaceController.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/IOKitKeys.h>
#include <kern/thread_call.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSSerialize.h>
#include "src/pvscsi.h"
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"
#include "../shared/pci_quiet.h"

#define LOG(f, ...) IOLog("AnathemaPVSCSI: " f "\n", ##__VA_ARGS__)

enum { MAX_BYTES = 256 * 1024, TICK_MS = 1000 };

// IODMACommand writes the list straight to where the controller reads it
static_assert(sizeof(IODMACommand::Segment64) == sizeof(struct pvscsi_sg_element), "");
static_assert(offsetof(IODMACommand::Segment64, fIOVMAddr) == offsetof(struct pvscsi_sg_element, addr), "");
static_assert(offsetof(IODMACommand::Segment64, fLength) == offsetof(struct pvscsi_sg_element, length), "");

class AnathemaPVSCSI : public IOSCSIParallelInterfaceController {
	OSDeclareDefaultStructors(AnathemaPVSCSI)

public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	void detach(IOService *provider) override;
	void registerService(IOOptionBits options = 0) override;
	IOReturn setPowerState(unsigned long state, IOService *from) override;
	void systemWillShutdown(IOOptionBits specifier) override;
	bool serializeProperties(OSSerialize *s) const override;

	SCSILogicalUnitNumber ReportHBAHighestLogicalUnitNumber() override { return 0; }
	bool DoesHBASupportSCSIParallelFeature(SCSIParallelFeature) override { return false; }
	bool InitializeTargetForID(SCSITargetIdentifier) override { return true; }
	// Nobody in the system asks for these; a command that hangs is taken back by HandleTimeout().
	SCSIServiceResponse AbortTaskRequest(SCSITargetIdentifier, SCSILogicalUnitNumber, SCSITaggedTaskIdentifier) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	SCSIServiceResponse AbortTaskSetRequest(SCSITargetIdentifier, SCSILogicalUnitNumber) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	SCSIServiceResponse ClearACARequest(SCSITargetIdentifier, SCSILogicalUnitNumber) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	SCSIServiceResponse ClearTaskSetRequest(SCSITargetIdentifier, SCSILogicalUnitNumber) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	SCSIServiceResponse LogicalUnitResetRequest(SCSITargetIdentifier, SCSILogicalUnitNumber) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	SCSIServiceResponse TargetResetRequest(SCSITargetIdentifier) override { return kSCSIServiceResponse_FUNCTION_REJECTED; }
	bool DoesHBAPerformAutoSense() override { return true; }
	void ReportHBAConstraints(OSDictionary *constraints) override;

protected:
	SCSIInitiatorIdentifier ReportInitiatorIdentifier() override { return 7; }
	// One more than there can be: on the way out the family destroys all targets but the highest.
	SCSIDeviceIdentifier ReportHighestSupportedDeviceID() override { return fPV.maxTargets(); }
	UInt32 ReportMaximumTaskCount() override { return PV_SLOTS; }
	UInt32 ReportHBASpecificTaskDataSize() override { return 16; }
	UInt32 ReportHBASpecificDeviceDataSize() override { return 0; }
	bool DoesHBAPerformDeviceManagement() override { return false; }
	bool InitializeController() override;
	void TerminateController() override;
	bool StartController() override;
	void StopController() override;
	void HandleInterruptRequest() override;
	bool FilterInterruptRequest() override;
	SCSIServiceResponse ProcessParallelTask(SCSIParallelTaskIdentifier task) override;
	void HandleTimeout(SCSIParallelTaskIdentifier task) override;
	bool InitializeDMASpecification(IODMACommand *command) override;
	IOInterruptEventSource *CreateDeviceInterrupt(IOInterruptEventSource::Action, IOFilterInterruptEventSource::Filter, IOService *) override;
	bool willTerminate(IOService *provider, IOOptionBits options) override;
	bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;

private:
	Pvscsi fPV;
	IOPCIDevice *fPCI;
	IOMemoryMap *fBar;
	IOLock *fLock;
	IOBufferMemoryDescriptor *fRings, *fSlots;
	IOTimerEventSource *fTick;
	thread_call_t fHotCall;
	volatile UInt32 fTickArmed, fHotNew[PV_TARGETS / 32], fHotGone[PV_TARGETS / 32], fHung[PV_TARGETS / 32];
	volatile bool fRegistered, fGoing, fLost;
	bool fMessageInterrupt, fPolling, fPowered, fPM;
	UInt64 fInterrupts, fInterruptsAtTick, fFoundByClock, fTimeouts, fErrors;

	bool holdsStartDisk(UInt32 id);
	void bringDown(bool flush);
	void arm(UInt32 ms);
	void tick(IOTimerEventSource *);
	void done(const PvDone &d);
	void fail(SCSIParallelTaskIdentifier task, SCSITaskStatus status);
	void hot();
	void kickHot();
	void freeAll();
	void stopTick();
};

#define super IOSCSIParallelInterfaceController
OSDefineMetaClassAndStructors(AnathemaPVSCSI, IOSCSIParallelInterfaceController)

IOService *AnathemaPVSCSI::probe(IOService *provider, SInt32 *score)
{
	return anxOff("pvscsi") ? NULL : super::probe(provider, score);
}

// After stop() and also after a start() that failed. The family leaves the device open then; nobody else could take it.
// The registers are given back only here because a shared interrupt line asks the filter until the family's source is gone.
void AnathemaPVSCSI::detach(IOService *provider)
{
	if (provider == fPCI) {
		if (fPCI->isOpen(this)) { anaPCIQuiet(fPCI); fPCI->close(this); }
		freeAll();
	}
	super::detach(provider);
}

static void say(void *, const char *f, ...)
{
	char b[160];
	va_list a;
	va_start(a, f);
	vsnprintf(b, sizeof(b), f, a);
	va_end(a);
	LOG("%s", b);
}

// The family opened the device just before. Whoever had it last may have left rings with it: reset it first of all.
IOInterruptEventSource *AnathemaPVSCSI::CreateDeviceInterrupt(IOInterruptEventSource::Action action,
    IOFilterInterruptEventSource::Filter filter, IOService *provider)
{
	fPCI = OSDynamicCast(IOPCIDevice, provider);
	if (!fPCI) return NULL;
	anaPCIMaster(fPCI, false);
	fPCI->setMemoryEnable(true);
	// QEMU's device has its registers in BAR0; VMware's own has I/O ports there and the registers in a later one
	uint32_t bars[6];
	for (int i = 0; i < 6; i++) bars[i] = fPCI->configRead32(kIOPCIConfigBaseAddress0 + 4 * i);
	int bar = pvMemoryBar(bars);
	if (bar >= 0) fBar = fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0 + 4 * bar, kIOMapInhibitCache);
	if (!fBar || fBar->getLength() < PVSCSI_REG_OFFSET_KICK_RW_IO + 4) { LOG("no registers"); return NULL; }

	fLock = IOLockAlloc();
	if (!fLock) return NULL;
	PvOS os;
	os.ctx = this;
	os.read = [](void *c, uint32_t r) -> uint32_t { return *(volatile uint32_t *)(((AnathemaPVSCSI *)c)->fBar->getVirtualAddress() + r); };
	os.write = [](void *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)(((AnathemaPVSCSI *)c)->fBar->getVirtualAddress() + r) = v; };
	os.lock = [](void *c) { IOLockLock(((AnathemaPVSCSI *)c)->fLock); };
	os.unlock = [](void *c) { IOLockUnlock(((AnathemaPVSCSI *)c)->fLock); };
	os.sleepMs = [](void *, uint32_t ms) { IOSleep(ms); };
	os.done = [](void *c, const PvDone &d) { ((AnathemaPVSCSI *)c)->done(d); };
	os.changed = [](void *c, uint32_t target, bool added) {
		AnathemaPVSCSI *me = (AnathemaPVSCSI *)c;
		LOG("target %u: %s", target, added ? "new disk" : "disk taken out");
		OSBitOrAtomic(1u << (target & 31), added ? &me->fHotNew[target / 32] : &me->fHotGone[target / 32]);
		me->kickHot();
	};
	os.master = [](void *c, bool on) { anaPCIMaster(((AnathemaPVSCSI *)c)->fPCI, on); };
	// All disks go with it: a disk that only fails keeps its volume, and whoever touches that waits.
	os.lost = [](void *c) {
		AnathemaPVSCSI *me = (AnathemaPVSCSI *)c;
		me->fLost = true;
		for (auto &g : me->fHotGone) g = ~0u;
		me->kickHot();
	};
	os.down = [](void *c) {
		AnathemaPVSCSI *me = (AnathemaPVSCSI *)c;
		me->arm(TICK_MS);
		me->kickHot();                  // to look whether the start disk is on it
	};
	os.hung = [](void *c, uint32_t target) {
		AnathemaPVSCSI *me = (AnathemaPVSCSI *)c;
		OSBitOrAtomic(1u << (target & 31), &me->fHung[target / 32]);
		me->kickHot();
	};
	os.log = say;

	const uint64_t any = ~0ULL << PAGE_SHIFT;
	const IOOptionBits how = kIODirectionInOut | kIOMemoryPhysicallyContiguous;
	fRings = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, how, PV_RINGS_BYTES, any);
	fSlots = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, how, round_page(PV_SLOTS_BYTES), any);
	if (!fRings || !fSlots) { LOG("no memory"); return NULL; }
	bzero(fRings->getBytesNoCopy(), PV_RINGS_BYTES);
	bzero(fSlots->getBytesNoCopy(), PV_SLOTS_BYTES);
	fPV.init(os, fRings->getBytesNoCopy(), fRings->getPhysicalAddress(), fSlots->getBytesNoCopy(), fSlots->getPhysicalAddress());
	fPV.silence();

	int index = 0, type = 0;
	for (int i = 0; fPCI->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) { index = i; fMessageInterrupt = true; break; }
	IOInterruptEventSource *source = IOFilterInterruptEventSource::filterInterruptEventSource(this, action, filter, provider, index);
	if (!source) LOG("no interrupt, asking by the clock instead");
	anaPCIQuiet(fPCI);                      // see shared/pci_quiet.h: the line above switched it on
	return source;
}

bool AnathemaPVSCSI::InitializeController()
{
	if (!fPCI || !fBar || !fRings || !fSlots) { stopTick(); return false; }
	fTick = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaPVSCSI::tick));
	fHotCall = thread_call_allocate([](thread_call_param_t c, thread_call_param_t) { ((AnathemaPVSCSI *)c)->hot(); }, this);
	if (!fTick || !fHotCall || GetWorkLoop()->addEventSource(fTick) != kIOReturnSuccess) { stopTick(); return false; }

	// the family asks how many targets there are before it calls StartController()
	if (!fPV.bringUp(0)) { stopTick(); return false; }

	const struct { const char *key; UInt64 value; UInt8 bits; } limits[] = {
		{ kIOMaximumByteCountReadKey, MAX_BYTES, 64 }, { kIOMaximumByteCountWriteKey, MAX_BYTES, 64 },
		{ kIOMaximumBlockCountReadKey, MAX_BYTES / 512, 64 }, { kIOMaximumBlockCountWriteKey, MAX_BYTES / 512, 64 },
	};
	for (auto &l : limits) setProperty(l.key, l.value, l.bits);

	OSDictionary *d = OSDictionary::withCapacity(4);
	if (d) {
		OSObject *old = copyProperty(kIOPropertyProtocolCharacteristicsKey);
		if (OSDictionary *o = OSDynamicCast(OSDictionary, old)) d->merge(o);
		OSSafeReleaseNULL(old);
		const OSSymbol *spi = OSSymbol::withCString(kIOPropertyPhysicalInterconnectTypeSCSIParallel);
		const OSSymbol *in = OSSymbol::withCString(kIOPropertyInternalKey);
		if (spi) d->setObject(kIOPropertyPhysicalInterconnectTypeKey, spi);
		if (in) d->setObject(kIOPropertyPhysicalInterconnectLocationKey, in);
		setProperty(kIOPropertyProtocolCharacteristicsKey, d);
		OSSafeReleaseNULL(spi); OSSafeReleaseNULL(in);
		d->release();
	}
	LOG("revision %x, %u targets, %s interrupt", fPCI->configRead8(kIOPCIConfigRevisionID), fPV.maxTargets(),
	    fMessageInterrupt ? "message" : "line");
	return true;
}

void AnathemaPVSCSI::ReportHBAConstraints(OSDictionary *constraints)
{
	super::ReportHBAConstraints(constraints);
	const struct { const char *key; UInt64 value; UInt8 bits; } v[] = {
		{ kIOMaximumSegmentCountReadKey, PV_SG, 64 }, { kIOMaximumSegmentCountWriteKey, PV_SG, 64 },
		{ kIOMaximumSegmentByteCountReadKey, MAX_BYTES, 64 }, { kIOMaximumSegmentByteCountWriteKey, MAX_BYTES, 64 },
		{ kIOMinimumSegmentAlignmentByteCountKey, 1, 64 }, { kIOMaximumSegmentAddressableBitCountKey, 64, 64 },
		{ kIOMinimumHBADataAlignmentMaskKey, ~0ULL, 64 },
	};
	for (auto &l : v) {
		OSNumber *n = OSNumber::withNumber(l.value, l.bits);
		if (n) { constraints->setObject(l.key, n); n->release(); }
	}
}

bool AnathemaPVSCSI::InitializeDMASpecification(IODMACommand *command)
{
	return command->initWithSpecification(kIODMACommandOutputHost64, 64, MAX_BYTES, IODMACommand::kMapped, MAX_BYTES, 1);
}

// Afterwards the device touches nothing of ours. In the gate, or when nobody else is left.
void AnathemaPVSCSI::bringDown(bool flush)
{
	if (!fPV.up() && !fPV.trying()) return;
	if (flush) {
		if (!fPV.waitIdle(10000)) LOG("%u commands still under way", fPV.busy());
		(void)fPV.flush(10000);
	}
	fPV.stop();
}

bool AnathemaPVSCSI::StartController()
{
	fPowered = true;
	fPV.enableInterrupts();
	static IOPMPowerState states[2] = {
		{ kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
	};
	PMinit();
	fPCI->joinPMtree(this);
	registerPowerDriver(this, states, 2);
	makeUsable();
	fPM = true;
	return true;
}

void AnathemaPVSCSI::registerService(IOOptionBits options)
{
	super::registerService(options);
	fRegistered = true;                     // the family's start() is through: targets may be made by others now
	kickHot();
}

void AnathemaPVSCSI::StopController()
{
	bringDown(false);
	if (fPM) { fPM = false; PMstop(); }
}

void AnathemaPVSCSI::TerminateController()
{
	bringDown(false);
	stopTick();
}

// The object stays until detach(): a command sent just before on another thread still sets it (which then does nothing).
void AnathemaPVSCSI::stopTick()
{
	if (!fTick) return;
	fTick->cancelTimeout();
	if (fTick->getWorkLoop()) fTick->getWorkLoop()->removeEventSource(fTick);
}

void AnathemaPVSCSI::freeAll()
{
	if (fHotCall) { thread_call_cancel_wait(fHotCall); thread_call_free(fHotCall); fHotCall = NULL; }
	OSSafeReleaseNULL(fTick);
	OSSafeReleaseNULL(fRings);
	OSSafeReleaseNULL(fSlots);
	OSSafeReleaseNULL(fBar);
	if (fLock) { IOLockFree(fLock); fLock = NULL; }
}

bool AnathemaPVSCSI::willTerminate(IOService *provider, IOOptionBits options)
{
	fGoing = true;
	return super::willTerminate(provider, options);
}

// Still open here, stop() comes with it closed.
bool AnathemaPVSCSI::didTerminate(IOService *provider, IOOptionBits options, bool *defer)
{
	if (fHotCall) thread_call_cancel_wait(fHotCall);
	if (IOWorkLoop *w = GetWorkLoop())
		w->runAction([](OSObject *me, void *, void *, void *, void *) -> IOReturn { ((AnathemaPVSCSI *)me)->bringDown(true); return 0; }, this);
	return super::didTerminate(provider, options, defer);
}

IOReturn AnathemaPVSCSI::setPowerState(unsigned long state, IOService *)
{
	if (!GetWorkLoop()) return kIOPMAckImplied;
	GetWorkLoop()->runAction([](OSObject *o, void *on, void *, void *, void *) -> IOReturn {
		AnathemaPVSCSI *me = (AnathemaPVSCSI *)o;
		if (!on && me->fPowered) { me->bringDown(true); me->fPowered = false; }
		else if (on && !me->fPowered) {
			if (me->fPV.bringUp(3000)) {
				me->fPowered = true;
				me->fPV.enableInterrupts();
				if (me->fLost) {        // it had been given up before; its disks are looked for anew
					me->fLost = false;
					for (auto &n : me->fHotNew) n = ~0u;
					me->kickHot();
				}
			} else {
				LOG("the controller didn't come back after sleep");
				me->fLost = true;
				for (auto &g : me->fHotGone) g = ~0u;
				me->kickHot();
			}
		}
		return kIOReturnSuccess;
	}, this, (void *)state);
	return kIOPMAckImplied;
}

// The disks were told before us. stop() isn't called when the machine goes off or restarts.
void AnathemaPVSCSI::systemWillShutdown(IOOptionBits specifier)
{
	if (GetWorkLoop() && (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart))
		GetWorkLoop()->runAction([](OSObject *me, void *, void *, void *, void *) -> IOReturn { ((AnathemaPVSCSI *)me)->bringDown(true); return 0; }, this);
	super::systemWillShutdown(specifier);
}

bool AnathemaPVSCSI::FilterInterruptRequest()
{
	volatile uint32_t *status = (volatile uint32_t *)(fBar->getVirtualAddress() + PVSCSI_REG_OFFSET_INTR_STATUS);
	uint32_t s = *status;
	if (!s || s == 0xffffffff) return false;
	*status = s;
	fInterrupts++;
	return true;
}

void AnathemaPVSCSI::HandleInterruptRequest()
{
	(void)fPV.service();
}

void AnathemaPVSCSI::arm(UInt32 ms)
{
	if (OSCompareAndSwap(0, 1, &fTickArmed)) fTick->setTimeoutMS(ms);
}

// Interrupts can get lost, and some machines never deliver one. While commands are under way somebody looks.
void AnathemaPVSCSI::tick(IOTimerEventSource *)
{
	fTickArmed = 0;
	bool silent = fInterrupts == fInterruptsAtTick;
	fInterruptsAtTick = fInterrupts;
	if (fPV.service() && silent) {
		if (++fFoundByClock == 3 && !fInterrupts) { fPolling = true; LOG("no interrupt ever came, asking every millisecond"); }
		else if (fFoundByClock == 1) LOG("an answer without its interrupt");
	}
	if (fPV.trying()) (void)fPV.revive();
	if (fPV.busy()) (void)fPV.lose();       // pulled out: no interrupt and no answer will say so
	if (fPolling && fInterrupts) { fPolling = false; LOG("interrupts come after all"); }
	if (fPV.trying()) arm(TICK_MS);
	else if (fPV.busy()) arm(fPolling ? 1 : TICK_MS);
}

// From ProcessParallelTask only ever this way: the family takes any other answer than "in process" for a finished
// command but leaves it in its list of time limits.
void AnathemaPVSCSI::fail(SCSIParallelTaskIdentifier task, SCSITaskStatus status)
{
	SetRealizedDataTransferCount(task, 0);
	CompleteParallelTask(task, status, status == kSCSITaskStatus_TASK_SET_FULL ? kSCSIServiceResponse_TASK_COMPLETE
	    : kSCSIServiceResponse_SERVICE_DELIVERY_OR_TARGET_FAILURE);
}

// on the thread of whoever wants something from the disk, several at once
SCSIServiceResponse AnathemaPVSCSI::ProcessParallelTask(SCSIParallelTaskIdentifier task)
{
	PvCmd c;
	bzero(&c, sizeof(c));
	c.target = (uint32_t)GetTargetIdentifier(task);
	c.lun = (uint8_t)GetLogicalUnitNumber(task);
	c.cdbLen = GetCommandDescriptorBlockSize(task);
	if (c.target >= fPV.maxTargets() || c.lun) {
		fail(task, kSCSITaskStatus_DeviceNotPresent);
		return kSCSIServiceResponse_Request_In_Process;
	}
	SCSICommandDescriptorBlock cdb;
	bzero(&cdb, sizeof(cdb));
	if (c.cdbLen > sizeof(c.cdb) || !GetCommandDescriptorBlock(task, &cdb)) {
		fail(task, kSCSITaskStatus_DeliveryFailure);
		return kSCSIServiceResponse_Request_In_Process;
	}
	bcopy(&cdb, c.cdb, sizeof(c.cdb));
	switch (GetTaskAttribute(task)) {
	case kSCSITask_ORDERED: c.tag = 0x22; break;
	case kSCSITask_HEAD_OF_QUEUE: c.tag = 0x21; break;
	default: c.tag = 0x20; break;
	}
	UInt8 direction = GetDataTransferDirection(task);
	c.bytes = direction == kSCSIDataTransfer_NoDataTransfer ? 0 : GetRequestedDataTransferCount(task);
	c.flags = !c.bytes ? PVSCSI_FLAG_CMD_DIR_NONE : direction == kSCSIDataTransfer_FromInitiatorToTarget
	    ? PVSCSI_FLAG_CMD_DIR_TODEVICE : PVSCSI_FLAG_CMD_DIR_TOHOST;

	int slot = fPV.take(task);
	if (slot < 0) {                         // the family has no more tasks than there are slots: the controller is off
		fail(task, fLost ? kSCSITaskStatus_DeviceNotPresent : fPowered ? kSCSITaskStatus_TASK_SET_FULL : kSCSITaskStatus_DeliveryFailure);
		return kSCSIServiceResponse_Request_In_Process;
	}
	IODMACommand *dma = GetDMACommand(task);
	bool prepared = false, ok = true;
	if (c.bytes) {
		ok = prepared = dma->prepare(GetDataBufferOffset(task), c.bytes) == kIOReturnSuccess;
		UInt64 offset = 0;
		UInt32 n = PV_SG;
		ok = ok && dma->gen64IOVMSegments(&offset, (IODMACommand::Segment64 *)fPV.sg(slot), &n) == kIOReturnSuccess && offset == c.bytes;
		c.segments = n;
	}
	*(bool *)GetHBADataPointer(task) = prepared;
	SetControllerTaskIdentifier(task, slot);
	if (ok) {
		SetTimeoutForTask(task);
		ok = fPV.post(slot, c);         // once this is true the task may be finished already
	}
	if (!ok) {
		if (prepared) dma->complete();
		fPV.release(slot);
		if (fErrors++ < 5) LOG("target %u: command %02x couldn't be sent", c.target, c.cdb[0]);
		fail(task, kSCSITaskStatus_DeliveryFailure);
		return kSCSIServiceResponse_Request_In_Process;
	}
	arm(fPolling ? 1 : TICK_MS);
	return kSCSIServiceResponse_Request_In_Process;
}

// in the gate; the device is through with the command and its memory
void AnathemaPVSCSI::done(const PvDone &d)
{
	SCSIParallelTaskIdentifier task = (SCSIParallelTaskIdentifier)d.owner;
	SCSITaskStatus status;
	SCSIServiceResponse response = kSCSIServiceResponse_SERVICE_DELIVERY_OR_TARGET_FAILURE;
	switch (d.what) {
	case PV_DONE:
		status = (SCSITaskStatus)d.scsi;
		response = kSCSIServiceResponse_TASK_COMPLETE;
		if (d.senseLen) SetAutoSenseData(task, (SCSI_Sense_Data *)d.sense, (UInt8)d.senseLen);
		break;
	case PV_RETRY:                          // the family sends these again, three times
		status = kSCSITaskStatus_TASK_SET_FULL;
		response = kSCSIServiceResponse_TASK_COMPLETE;
		break;
	case PV_NO_DEVICE: status = kSCSITaskStatus_DeviceNotPresent; break;
	case PV_TIMED_OUT: status = kSCSITaskStatus_TaskTimeoutOccurred; break;
	default:
		status = kSCSITaskStatus_DeliveryFailure;
		if (fErrors++ < 20) LOG("target %llu: error %x from the controller", (unsigned long long)GetTargetIdentifier(task), d.host);
		break;
	}
	SetRealizedDataTransferCount(task, d.moved);
	if (*(bool *)GetHBADataPointer(task)) GetDMACommand(task)->complete();
	fPV.release(d.slot);
	CompleteParallelTask(task, status, response);
}

// In the gate. The family's own version would report the command as failed with the device still writing to its memory.
void AnathemaPVSCSI::HandleTimeout(SCSIParallelTaskIdentifier task)
{
	int slot = (int)GetControllerTaskIdentifier(task);
	fTimeouts++;
	if (fPV.taken(slot, task)) { SetTimeoutForTask(task, 1000); return; }   // its sender is about to post it
	(void)fPV.recover(slot, task);
}

void AnathemaPVSCSI::kickHot()
{
	if (fRegistered && !fGoing && fHotCall) thread_call_enter(fHotCall);
}

// Without its start disk the system stops at the first page it needs; while the disk may still answer again it stays.
bool AnathemaPVSCSI::holdsStartDisk(UInt32 id)
{
	IORegistryEntry *target = (IOService *)GetTargetForID(id);
	OSObject *o = getResourceService()->copyProperty("boot-uuid-media");
	IORegistryEntry *root = OSDynamicCast(IORegistryEntry, o);
	bool yes = false;
	if (root && target)
		if (IORegistryIterator *it = IORegistryIterator::iterateOver(root, gIOServicePlane, kIORegistryIterateParents | kIORegistryIterateRecursively)) {
			if (OSOrderedSet *all = it->iterateAll()) {
				yes = all->containsObject(target);
				all->release();
			}
			it->release();
		}
	OSSafeReleaseNULL(o);
	return yes;
}

// Disks that came or went, on a thread of its own: making a target sends it commands and waits for them.
void AnathemaPVSCSI::hot()
{
	for (UInt32 id = 0; fPV.trying() && id < fPV.maxTargets() && !fGoing; id++)
		if (holdsStartDisk(id)) { LOG("target %u: holds the start disk, the controller is tried until it runs", id); fPV.keep(); break; }
	for (UInt32 id = 0; id < fPV.maxTargets() && !fGoing; id++) {
		const UInt32 bit = 1u << (id & 31);
		bool gone = OSBitAndAtomic(~bit, &fHotGone[id / 32]) & bit, fresh = OSBitAndAtomic(~bit, &fHotNew[id / 32]) & bit;
		if (OSBitAndAtomic(~bit, &fHung[id / 32]) & bit) {
			gone = gone || !holdsStartDisk(id);
			LOG("target %u: %s", id, gone ? "taken away" : "holds the start disk and stays");
		}
		if (gone && GetTargetForID(id)) DestroyTargetForID(id);
		if (!fresh) continue;
		// The target object of an empty place stays; only a new one looks for a disk again. One with a disk is left alone.
		IOService *there = (IOService *)GetTargetForID(id);
		if (there && there->getClient()) continue;
		if (there) DestroyTargetForID(id);
		if (!CreateTargetForID(id)) LOG("target %u: couldn't be added", id);
	}
}

bool AnathemaPVSCSI::serializeProperties(OSSerialize *s) const
{
	OSDictionary *d = OSDictionary::withCapacity(16);
	if (d) {
		const struct { const char *key; UInt64 v; } all[] = {
			{ "Commands", fPV.count.commands }, { "Under way", fPV.busy() }, { "Interrupts", fInterrupts },
			{ "Found by the clock", fFoundByClock }, { "Polling", fPolling }, { "Timeouts", fTimeouts }, { "Errors", fErrors },
			{ "Aborts", fPV.count.aborts }, { "Device resets", fPV.count.deviceResets }, { "Bus resets", fPV.count.busResets },
			{ "Controller resets", fPV.count.resets }, { "Strange answers", fPV.count.strange }, { "Flushes", fPV.count.flushes },
			{ "Running", fPV.up() }, { "Message interrupt", fMessageInterrupt },
		};
		for (auto &a : all) if (OSNumber *n = OSNumber::withNumber(a.v, 64)) { d->setObject(a.key, n); n->release(); }
		const_cast<AnathemaPVSCSI *>(this)->setProperty("PVSCSI", d);
		d->release();
	}
	return super::serializeProperties(s);
}
