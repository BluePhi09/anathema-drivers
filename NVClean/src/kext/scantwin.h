// scantwin.h: surfaces the display shows from video memory (AGPU_SURFACE_TWIN): what the GPU user client and the framebuffer
// call in scanpipe.cpp.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_SCANTWIN_H
#define NVCLEAN_SCANTWIN_H
#include <stdint.h>
#include <IOKit/IOReturn.h>

// The task that has the framebuffer open as its server (fb.cpp). Only it may give surfaces twins.
void scan_server(const void *task);
struct nvc_accel_conn;
// AGPU_SURFACE_TWIN of the GPU user client. from: the connection that has va mapped (set only), kept as it is by the caller.
IOReturn scan_twin(const void *task, uint32_t sid, uint32_t op, nvc_accel_conn *from, uint64_t va, uint64_t size, uint32_t pitch,
                   uint64_t *state);
#ifdef AGPU_SURFACE_MARKS
// AGPU_TWIN_BUSY / IDLE: seq is the command buffer's submission number, not 0
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool start);
#endif
void scan_twin_gone(const void *task);              // a GPU connection of the task closes: its twins go
// AGPU_TWIN_BUSY / IDLE of the GPU user client: seq is the command buffer's submission number (not 0)
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool start);
#endif
