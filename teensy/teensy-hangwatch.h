#ifndef __TEENSY_HANGWATCH_H
#define __TEENSY_HANGWATCH_H

#include <stdint.h>

// Helper to find causes of hangs (used while troubleshooting the
// PSRAM speculative prefetch hang):
//
// - Breadcrumbs (the Teensy core's CrashReport.breadcrumb()) mark where
//   the main loop is and the 65816's PC. They live in RAM where they won't
//   be cleared by a reset.
// - The watchdog (WDOG3) is set to about 10 seconds, fed from the
//   main loop. Its interrupt comes at the timeout, 255 bus clocks
//   before the reset and saves the ARM PC of whatever was running. If
//   interrupts are off, or the ARM is stuck on the bus, the reset
//   still happens.
// - At the next boot, hangWatchBoot() saves the last breadcrumbs, the
//   reset's cause, and any CrashReport; and the test console's H prints
//   them with the PSRAM controller's timeout flags.

enum {
  HW_PHASE = 1,   // where the main loop is (the HWP_ values)
  HW_PC = 2,      // the 65816's PC (bank << 16 | PC), every 256 steps
  HW_ARMPC = 3,   // the ARM PC the watchdog's interrupt found
};

enum {
  HWP_GS_INPUT = 0x101,
  HWP_GS_BIOS,
  HWP_GS_CPU,
  HWP_GS_SPEAKER,
  HWP_GS_DRAW,
  HWP_GS_BATTERY,
  HWP_GS_SAVE,
  HWP_GS_STATUS,
  HWP_GS_PACING,
  HWP_GS_DRAWN,     // video->draw() is done
  HWP_GS_STRIPPED,  // and drawStrip()
  HWP_GS_BLITTED,   // and blit()
  HWP_IIE_LOOP = 0x201,
};

#ifdef AIIE_HANG_WATCH
#include <Arduino.h>

void hangCrumb(unsigned n, uint32_t v);
static inline void hangWatchFeed() { WDOG3_CNT = 0xB480A602; }
void hangWatchBoot();    // first thing in setup()
void hangWatchStart();   // the end of setup(): the watchdog starts
void hangWatchStop();    // before something that blocks for a long time
void hangWatchReport(void (*line)(const char *));
#else
static inline void hangCrumb(unsigned n, uint32_t v) {}
static inline void hangWatchFeed() {}
static inline void hangWatchBoot() {}
static inline void hangWatchStart() {}
static inline void hangWatchStop() {}
static inline void hangWatchReport(void (*line)(const char *)) {}
#endif

#endif
