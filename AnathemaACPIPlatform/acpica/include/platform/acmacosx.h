/******************************************************************************
 *
 * Name: acmacosx.h - OS specific defines for the XNU kernel (Anathema)
 *
 * Modified by Anathema on 2026-12-11: replaced the upstream file (which includes
 * the Linux configuration) with a configuration for a macOS kernel extension.
 * This is the only changed file of ACPICA 20260930 in this tree. Derived from
 * Original Intel Code.
 *
 *****************************************************************************/

/******************************************************************************
 *
 * Copyright (c) 1999 - 2026, Intel Corp.
 * SPDX-License-Identifier: BSD-3-Clause OR GPL-2.0-only
 * Anathema uses it under the BSD-3-Clause licence.
 *
 *****************************************************************************/

#ifndef __ACMACOSX_H__
#define __ACMACOSX_H__

#include <stdint.h>
#include <stdarg.h>
#include <string.h>

/* the kernel has no <ctype.h> */
static __inline__ int isdigit(int c) { return c >= '0' && c <= '9'; }
static __inline__ int isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static __inline__ int isupper(int c) { return c >= 'A' && c <= 'Z'; }
static __inline__ int islower(int c) { return c >= 'a' && c <= 'z'; }
static __inline__ int isalpha(int c) { return isupper(c) || islower(c); }
static __inline__ int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static __inline__ int isprint(int c) { return c >= 0x20 && c < 0x7f; }
static __inline__ int toupper(int c) { return islower(c) ? c - 'a' + 'A' : c; }
static __inline__ int tolower(int c) { return isupper(c) ? c - 'A' + 'a' : c; }

/* The kernel's strcpy takes a length. ACPICA wants the C one. */
#undef strcpy
#undef strcat
#define strcpy(d, s)    __builtin___strcpy_chk((d), (s), __builtin_object_size((d), 1))
#define strcat(d, s)    __builtin___strcat_chk((d), (s), __builtin_object_size((d), 1))

#define ACPI_MACHINE_WIDTH              64
#define COMPILER_DEPENDENT_INT64        long long
#define COMPILER_DEPENDENT_UINT64       unsigned long long
#define ACPI_USE_NATIVE_DIVIDE
#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_LOCAL_CACHE
#define ACPI_CACHE_T                    ACPI_MEMORY_LIST
#define ACPI_SPINLOCK                   void *
#define ACPI_SEMAPHORE                  void *
#define ACPI_MUTEX_TYPE                 ACPI_BINARY_SEMAPHORE
#define ACPI_UINTPTR_T                  uintptr_t
#define ACPI_FLUSH_CPU_CACHE()          __asm__ volatile("wbinvd" ::: "memory")

#endif /* __ACMACOSX_H__ */
