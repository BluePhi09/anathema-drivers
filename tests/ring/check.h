// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#include <stdarg.h>
#include <initializer_list>
#include <unistd.h>
static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static int result() { puts(failures ? "FAILED" : "ok"); return failures != 0; }
void IODelay(unsigned) {}
void IOLog(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
