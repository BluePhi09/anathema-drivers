// scanpipe.h: frames from the accelerator's display pipe (AnathemaGA, AnaScanout.h) onto the lit surface.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_SCANPIPE_H
#define NVCLEAN_SCANPIPE_H
#include "AnaScanout.h"
#include "scantwin.h"

struct ScanPipe;
enum { SCAN_PIPES = 4 };                            // as many as nvc_heads can be
// head: the screen (nvc_head_*); one pipe each. va: the lit surface's kernel mapping, 32-bit pixels, pitch bytes a row. NULL when there is no memory or no thread.
ScanPipe *scan_create(int head, void *va, uint32_t width, uint32_t height, uint32_t pitch);
void scan_destroy(ScanPipe *p);                     // ends the thread. One stuck in a copy for 10 s is left behind with p and its frame
// These follow AnaScanoutOps' rules of the same names. p may be NULL.
IOReturn scan_show(ScanPipe *p, AnaScanoutFrame *f);
bool scan_done(ScanPipe *p, uint64_t seq);
uint64_t scan_shown(ScanPipe *p);                    // frames that have reached the screen since the start
// A look at the lit picture, a few hundred points of it: does somebody draw there without the pipe?
enum { SCAN_POINTS = 32 * 18 };
void scan_look(ScanPipe *p, uint32_t *points);
// The pipe is over in this start: the first surface goes back onto the screen, the one the framebuffer's aperture shows and a plain desktop
// draws into, and no frame is shown any more. false: the card does not do it, so what is drawn from here on would not be seen.
bool scan_home(ScanPipe *p);
// Another size of the lit surface. scan_rest: the first surface is on the screen and no frame is copied until scan_resume; false: the card does
// not do it. The newest frame waits meanwhile. scan_resize: between the two.
bool scan_rest(ScanPipe *p);
void scan_resize(ScanPipe *p, uint32_t width, uint32_t height, uint32_t pitch);
void scan_resume(ScanPipe *p);
bool scan_begun(ScanPipe *p);                       // a picture that is not just black has been shown: the login screen
void scan_release(ScanPipe *p);
IOReturn scan_events(ScanPipe *p, AnaScanoutEventFn *fn, void *arg);
bool scan_surface_busy(ScanPipe *p, uint32_t sid, uint64_t *mark);     // "AnathemaFBSurfaceBusy" (AnaBusyMarks.h; scantwin.h, scan_busy)
#endif
