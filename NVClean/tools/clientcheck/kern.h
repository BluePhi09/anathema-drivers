/*
 * kern.h: the parts of IOKit and the kernel that src/kext/gpuclient.cpp, gpusync.cpp and surffence.cpp use, on the build
 * machine with threads. build.sh makes the header names they include (tools/clientcheck/headers) point here.
 *
 * Stricter than the kernel where that finds mistakes: a free with another size than the allocation, a lock taken twice
 * and a sleep with a second lock held are reported.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>
#include <sys/types.h>
#include <new>

typedef int IOReturn;
typedef uint32_t UInt32, IOOptionBits;
typedef int32_t SInt32;
typedef uint64_t user_addr_t;
typedef struct task *task_t;
#define kernel_task ((task_t)1)
#define TASK_NULL ((task_t)0)

#define kIOReturnSuccess         0
#define kIOReturnError           ((IOReturn)0xe00002bc)
#define kIOReturnNoMemory        ((IOReturn)0xe00002bd)
#define kIOReturnNoResources     ((IOReturn)0xe00002be)
#define kIOReturnNoDevice        ((IOReturn)0xe00002c0)
#define kIOReturnNotPrivileged   ((IOReturn)0xe00002c1)
#define kIOReturnNotPermitted    ((IOReturn)0xe00002e2)
#define kIOReturnBadArgument     ((IOReturn)0xe00002c2)
#define kIOReturnExclusiveAccess ((IOReturn)0xe00002c5)
#define kIOReturnUnsupported     ((IOReturn)0xe00002c7)
#define kIOReturnIOError         ((IOReturn)0xe00002ca)
#define kIOReturnBusy            ((IOReturn)0xe00002d5)
#define kIOReturnTimeout         ((IOReturn)0xe00002d6)
#define kIOReturnNotReady        ((IOReturn)0xe00002d8)
#define kIOReturnNotPermitted    ((IOReturn)0xe00002e2)
#define kIOReturnNotAttached     ((IOReturn)0xe00002d9)
#define kIOReturnAborted         ((IOReturn)0xe00002eb)
#define kIOReturnNotFound        ((IOReturn)0xe00002f0)

/* memory */
void *kern_alloc(size_t n);
void kern_free(void *p, size_t n);
#define IOMalloc(n) kern_alloc(n)
#define IOMallocZero(n) kern_alloc(n)
#define IOFree(p, n) kern_free(p, n)
#define IONew(T, n) ((T *)kern_alloc(sizeof(T) * (n)))
#define IODelete(p, T, n) kern_free(p, sizeof(T) * (n))
int copyin(user_addr_t from, void *to, size_t n);

/* locks and time */
struct IOLock;
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_UNINT = 0, THREAD_ABORTSAFE = 2 };
enum { kSecondScale = 1000000000, kMillisecondScale = 1000000, kMicrosecondScale = 1000, kNanosecondScale = 1 };
IOLock *IOLockAlloc(void);
void IOLockFree(IOLock *l);
void IOLockLock(IOLock *l);
void IOLockUnlock(IOLock *l);
void IOLockWakeup(IOLock *l, void *event, bool one);
int IOLockSleep(IOLock *l, void *event, int how);
int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int how);
void IOSleep(unsigned ms);
void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *deadline);

/* objects */
struct OSDictionary;
struct OSSymbol;
struct PE_Video;
class OSObject {
    int refs = 1;
public:
    virtual ~OSObject() {}
    virtual void free() { this->~OSObject(); ::free(this); }
    virtual int getRetainCount() const { return __atomic_load_n(&refs, __ATOMIC_ACQUIRE); }
    void retain() { __atomic_add_fetch(&refs, 1, __ATOMIC_RELAXED); }
    void release() { if (!__atomic_sub_fetch(&refs, 1, __ATOMIC_ACQ_REL)) free(); }
};
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, s)
#define OSTypeAlloc(T) (new (calloc(1, sizeof(T))) T())

enum { kIODirectionOut = 2, kIODirectionInOut = 3, kIOMemoryMapperNone = 0x800, kIOMemoryKernelUserShared = 0x10000 };
enum { kIOMapDefaultCache = 0, kIOMapWriteCombineCache = 0x400, kIOMapAnywhere = 1, kIOMapReadOnly = 0x1000, kIOMapUnique = 0x4000000, kIOMapPrefault = 0x10000000, kIOMemoryPersistent = 0x20000 };
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
struct IOAddressRange { uint64_t address, length; };
class IOMemoryMap : public OSObject {           /* of a program's memory in the kernel */
public:
    uint8_t *at = nullptr;
    uint64_t length = 0;
    uint64_t getAddress() const { return (uint64_t)at; }
    uint64_t getVirtualAddress() const { return (uint64_t)at; }
    void free() override;           /* clientcheck.cpp */
};
class IOMemoryDescriptor : public OSObject {
public:
    uint64_t phys = 0, length = 0;
    uint8_t *bytes = nullptr;
    int prepared = 0;
    int fd = -1;                    /* an IOBufferMemoryDescriptor's pages: a memory file, which every mapping of it maps again */
    uint8_t *range = nullptr;       /* a program's memory by address: prepare() makes bytes, a view that stays when the program unmaps it */
    uint8_t *held = nullptr;        /* kIOMemoryPersistent: a view from the start, whatever the program puts there afterwards */
    static IOMemoryDescriptor *withAddressRange(uint64_t phys, uint64_t n, IOOptionBits, task_t);
    static IOMemoryDescriptor *withAddressRanges(IOAddressRange *r, uint32_t n, IOOptionBits, task_t);
    IOMemoryMap *createMappingInTask(task_t, uint64_t, IOOptionBits, uint64_t = 0, uint64_t = 0);
    static IOMemoryDescriptor *forUser(const void *p, uint64_t n);
    void free() override;
    IOReturn prepare(int how = 0) { if (range && !wireUser(how)) return kIOReturnError; prepared++; return kIOReturnSuccess; }
    IOReturn complete(int = 0) { prepared--; if (range) unwireUser(); return kIOReturnSuccess; }
    bool wireUser(int how);         /* clientcheck.cpp */
    void unwireUser();
    uint64_t getLength() const { return length; }
    uint64_t readBytes(uint64_t off, void *to, uint64_t n) { memcpy(to, bytes + off, n); return n; }
    uint64_t repeat = 0;            /* the program's memory is so many pages, again and again; 0: each there once */
    uint64_t getPhysicalSegment(uint64_t off, uint64_t *, IOOptionBits) { return (uint64_t)bytes + (repeat ? off % (repeat * 4096) : off); }
};
class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
public:
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t, IOOptionBits, uint64_t n, uint64_t);
    static IOBufferMemoryDescriptor *inTaskWithOptions(task_t, IOOptionBits, uint64_t n, uint64_t align);     // no body: only where nobody calls it
    void free() override;
    void *getBytesNoCopy() { return bytes; }
};

class IOUserClient;
#define kOSBooleanFalse ((OSObject *)nullptr)
class IOService : public OSObject {
    int inactive = 0;
public:
    virtual IOService *probe(IOService *, SInt32 *) { return this; }
    virtual void stop(IOService *) {}
    virtual bool start(IOService *) { return true; }
    virtual bool attach(IOService *) { return true; }
    virtual void detach(IOService *) {}
    bool terminate(int = 0) { inactive = 1; return true; }
    bool isInactive() const { return inactive; }
    bool setProperty(const char *, OSObject *) { return true; }
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) { return kIOReturnUnsupported; }
    virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
};
struct IOPCIDevice;
struct IOWorkLoop;
struct IOInterruptEventSource;
struct IOTimerEventSource;
struct IOExternalMethodDispatch;
struct IOExternalMethodArguments {
    const uint64_t *scalarInput;
    uint32_t scalarInputCount;
    const void *structureInput;
    uint32_t structureInputSize;
    IOMemoryDescriptor *structureInputDescriptor;
    uint64_t *scalarOutput;
    uint32_t scalarOutputCount;
    void *structureOutput;
    uint32_t structureOutputSize;
    IOMemoryDescriptor *structureOutputDescriptor;
};
#define kIOClientPrivilegeLocalUser "local"
class IOUserClient : public IOService {
    uint8_t pad[0xd8 - sizeof(IOService) - sizeof(pthread_rwlock_t) - 8];      /* the KDK's size: gpuclient.cpp checks it */
public:
    /* IOKit's own lock around the calls of a client that does not turn it off (xnu IOUserClient.cpp, ipcEnter and defaultLocking):
     * who wants it alone goes before those who come later to share it */
    uint64_t defaultLocking = 1;
    pthread_rwlock_t ipc = PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP;
    bool setProperty(const char *key, bool v) { if (!strcmp(key, "IOUserClientDefaultLocking")) defaultLocking = v; return true; }
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    virtual IOReturn clientClose() { return kIOReturnUnsupported; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) { return kIOReturnUnsupported; }
    virtual IOReturn clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) { return kIOReturnUnsupported; }
    static IOReturn clientHasPrivilege(task_t, const char *);
};
/* who calls (clientcheck.cpp sets it), and how many references on tasks are out */
extern uid_t test_uid;
extern bool test_console;
extern int test_tasks;
task_t current_task(void);
static inline void task_reference(task_t) { __atomic_add_fetch(&test_tasks, 1, __ATOMIC_RELAXED); }
static inline void task_deallocate(task_t) { __atomic_sub_fetch(&test_tasks, 1, __ATOMIC_RELAXED); }
static inline int kauth_cred_get(void) { return 0; }
static inline uid_t kauth_cred_getuid(int) { return test_uid; }
inline int test_pid = 1;
static inline int proc_selfpid(void) { return test_pid; }
static inline void proc_selfname(char *b, int n) { snprintf(b, (size_t)n, "check"); }
/* mach/vm_region.h, and the kernel's own mappings (clientcheck.cpp) */
typedef uint64_t mach_vm_address_t, mach_vm_size_t;
typedef int kern_return_t, vm_region_flavor_t;
typedef uint32_t mach_msg_type_number_t;
#ifndef MACHSHIM_PORT
typedef unsigned mach_port_t;
#endif
typedef struct vm_map *vm_map_t;
typedef int *vm_region_info_t;
struct vm_region_extended_info_data_t { uint8_t external_pager, share_mode; };
enum { VM_REGION_EXTENDED_INFO = 13, VM_REGION_EXTENDED_INFO_COUNT = 1, SM_COW = 1, SM_PRIVATE = 2, SM_EMPTY = 3 };

