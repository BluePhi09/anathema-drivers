/* SPDX-License-Identifier: MIT */
/* marks the begin of section __DATA,__xkpi_lset; build.py links this object first (see sysinit.c) */
struct __xkpi_lset { const char *set; const void *item; };
__attribute__((visibility("hidden"), used, section("__DATA,__xkpi_lset")))
const struct __xkpi_lset xkpi_lset_begin = { 0, 0 };
