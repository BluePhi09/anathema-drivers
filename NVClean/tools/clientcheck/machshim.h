/* machshim.h: the Mach names tools/agpu-smoke.c uses, for clientcheck (mach/mach.h and mach/mach_time.h). SPDX-License-Identifier: MIT */
#pragma once
#include <stdarg.h>
#include <stdint.h>
typedef int kern_return_t;
typedef unsigned mach_port_t;
#define mach_task_self() 1u
#ifdef __cplusplus
extern "C"
#endif
uint64_t mach_absolute_time(void);
