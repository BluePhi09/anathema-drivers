/* what rge.cpp and rge_r26.cpp take from IOKit, for the host test */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define IOLog printf
void IODelay(unsigned us);
void IOSleep(unsigned ms);
