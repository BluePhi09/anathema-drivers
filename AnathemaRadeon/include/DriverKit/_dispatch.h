/* stand-in for the kernel half of iig's output: xnu's DriverKit .iig files are compiled by iig into headers that
 * define <Class>_Methods and <Class>_KernelMethods. For kext builds only the Dispatch override matters: it fills
 * an existing OSMetaClassBase slot, so the vtable layout matches the kernel's. */
#pragma once
#define ANATHEMA_DISPATCH_METHODS(c)                                \
    public:                                                         \
    virtual kern_return_t Dispatch(const IORPC rpc) APPLE_KEXT_OVERRIDE; \
    static kern_return_t _Dispatch(c *self, const IORPC rpc);
#define OSObject_Methods ANATHEMA_DISPATCH_METHODS(OSObject)
#define OSObject_KernelMethods
#define IOService_Methods ANATHEMA_DISPATCH_METHODS(IOService)
#define IOService_KernelMethods
#define IOUserClient_Methods ANATHEMA_DISPATCH_METHODS(IOUserClient)
#define IOUserClient_KernelMethods
#define IOUserServer_Methods ANATHEMA_DISPATCH_METHODS(IOUserServer)
#define IOUserServer_KernelMethods
#define IOMemoryDescriptor_Methods ANATHEMA_DISPATCH_METHODS(IOMemoryDescriptor)
#define IOMemoryDescriptor_KernelMethods
#define IOMemoryMap_Methods ANATHEMA_DISPATCH_METHODS(IOMemoryMap)
#define IOMemoryMap_KernelMethods
#define IOBufferMemoryDescriptor_Methods ANATHEMA_DISPATCH_METHODS(IOBufferMemoryDescriptor)
#define IOBufferMemoryDescriptor_KernelMethods
#define IODMACommand_Methods ANATHEMA_DISPATCH_METHODS(IODMACommand)
#define IODMACommand_KernelMethods
#define IOExtensiblePaniclog_Methods ANATHEMA_DISPATCH_METHODS(IOExtensiblePaniclog)
#define IOExtensiblePaniclog_KernelMethods
