/* host stand-in: the IOReturn values gpusync uses (xnu's numbers). SPDX-License-Identifier: MIT */
#pragma once
typedef int IOReturn;
#define kIOReturnSuccess     0
#define kIOReturnTimeout     ((IOReturn)0xe00002d6)
#define kIOReturnAborted     ((IOReturn)0xe00002eb)
#define kIOReturnNotAttached ((IOReturn)0xe00002d9)
#define kIOReturnNoMemory ((IOReturn)0xe00002bd)
#define kIOReturnNoResources ((IOReturn)0xe00002be)
