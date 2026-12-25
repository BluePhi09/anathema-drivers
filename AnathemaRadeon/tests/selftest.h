/* SPDX-License-Identifier: MIT */
#ifndef XKPI_SELFTEST_H
#define XKPI_SELFTEST_H
extern int st_fail, st_ok;
void st_check(int cond, const char *what, const char *file, int line);
#define ST(c) st_check(!!(c), #c, __FILE__, __LINE__)
int xkpi_selftest_bsd(void);
int xkpi_selftest_linux(void);
int xkpi_selftest_guard(void);
int xkpi_lset_entries(const char *set);
unsigned long xkpi_malloc_live(unsigned long *bytes);
#endif
