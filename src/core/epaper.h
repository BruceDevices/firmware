#ifndef __BRUCE_EPAPER_H
#define __BRUCE_EPAPER_H

// E-paper support, enabled by -D E_PAPER_DISPLAY=1 in the board's .ini (independent
// of which display driver is used). The driver must provide tft.display(bool full) and
// tft.takeDirty() -- today only the GxEPD2 backend (USE_GXEPD2) does.
//
// GxEPD2 draws into a RAM framebuffer and only shows it when display() is called;
// the rest of Bruce was written for LCDs and never does that. Instead of sprinkling
// flushes through every screen, a background task watches the framebuffer's dirty
// flag and pushes it to the glass once drawing has settled. Every function here is
// a no-op on every other display backend, so callers need no #ifdef.

// Starts the refresh task. Call once, after tft.init().
void epaperStartRefreshTask();

// Flushes now, from the caller's task, without waiting for the refresh task.
// For code that is about to stop the CPU (deep sleep, restart) and still wants the
// last frame on the glass.
void epaperFlushNow(bool fullRefresh = false);

// Makes the refresh task's next flush a full refresh (the whole glass is cycled),
// which wipes the ghosting partial refreshes leave behind. Used when a menu is
// entered or returned to; the actual refresh still waits for drawing to settle.
void epaperRequestFullRefresh();

#endif
