// VMware's 3D side (svga3d.cpp) and what it needs of the display driver (hw_svga.cpp). Off unless the boot argument ansvga3d=1 is there.
// Locks: the 3D side's first, then the display's (the port pair). The display never calls the 3D side with its own lock held.
// SPDX-License-Identifier: MIT
#pragma once
#include "hw.h"

// hw_svga.cpp
uint32_t svgaReg(FBHW *h, uint32_t reg);
void svgaSetReg(FBHW *h, uint32_t reg, uint32_t v);
uint32_t svgaDevCap(FBHW *h, uint32_t i);
void svgaCommand(FBHW *h, uint64_t v);
uint32_t svgaFence(FBHW *h);
bool svgaReset(FBHW *h);         // off and on again, the picture comes back. true: the card has let go of all memory

// svga3d.cpp; all of them do nothing where 3D was not published
void s3dPublish(IOService *fb, FBHW *h);
void s3dUnpublish(FBHW *h);
void s3dTend(FBHW *h);           // from the refresh timer
void s3dGone(FBHW *h);           // the display saw that the card is gone or was reset
void s3dSleep(FBHW *h);
