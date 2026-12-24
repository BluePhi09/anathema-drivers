/* What trap.c needs of the kernel, for trap_test.c on Linux: names and values from the SDK's Kernel.framework headers,
 * the functions in trap_test.c */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int boolean_t, SInt32, kern_return_t;
typedef int64_t SInt64;
typedef uint32_t mach_msg_type_number_t, mach_port_t;
typedef uint64_t UInt64, user_addr_t, mach_vm_address_t, mach_vm_size_t;
typedef void *vm_map_t, *task_t, *vm_region_info_t, *task_info_t;
typedef struct { int unused; } vm_region_basic_info_data_64_t;
struct task_dyld_info { uint64_t all_image_info_addr, all_image_info_size; int all_image_info_format; };
enum { FALSE, TRUE };
enum { THREAD_STATE_NONE = 13, T_DEBUG = 1, T_GENERAL_PROTECTION = 13, MACH_PORT_NULL = 0, VM_REGION_BASIC_INFO_64 = 9, VM_REGION_BASIC_INFO_COUNT_64 = 9, TASK_DYLD_INFO = 17, TASK_DYLD_INFO_COUNT = 5 };
int copyin(user_addr_t from, void *to, size_t n);
int copyout(const void *from, user_addr_t to, size_t n);
int proc_selfpid(void);
void proc_selfname(char *to, int n);
void clock_get_uptime(uint64_t *t);
void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t);
task_t current_task(void);
vm_map_t get_task_map(task_t);
kern_return_t mach_vm_region(vm_map_t, mach_vm_address_t *, mach_vm_size_t *, int, vm_region_info_t, mach_msg_type_number_t *, mach_port_t *);
kern_return_t task_info(task_t, int, task_info_t, mach_msg_type_number_t *);
boolean_t PE_parse_boot_argn(const char *name, void *to, int n);
boolean_t ml_set_interrupts_enabled(boolean_t on);
int kernel_printf(const char *f, ...) __attribute__((format(printf, 1, 2)));
size_t fake_strlcpy(char *to, const char *from, size_t n);
#define printf kernel_printf
#define strlcpy fake_strlcpy
#define OSIncrementAtomic64(p) ((void)__sync_fetch_and_add(p, 1))
#define OSCompareAndSwap64(o, n, p) __sync_bool_compare_and_swap(p, o, n)
/* sysctl: only what a declaration needs */
struct sysctl_req;
struct fake_oid { const char *name; int flags; int (*handler)(void *, int, struct sysctl_req *); };
enum { OID_AUTO = -1, CTLFLAG_RW = 3, CTLFLAG_RD = 1, CTLFLAG_ANYBODY = 0x10000000, CTLFLAG_LOCKED = 0x00800000, CTLTYPE_QUAD = 4 };
#define SYSCTL_HANDLER_ARGS (void *arg1 __attribute__((unused)), int arg2, struct sysctl_req *req __attribute__((unused)))
#define SYSCTL_OUT(req, p, n) ((void)(p), (void)(n), 0)
#define SYSCTL_INT(parent, nr, name, f, ptr, val, descr) struct fake_oid sysctl_##parent##_##name = {#name, f, 0}
#define SYSCTL_PROC(parent, nr, name, f, ptr, arg, h, fmt, descr) struct fake_oid sysctl_##parent##_##name = {#name, f, h}
void sysctl_register_oid(struct fake_oid *);
