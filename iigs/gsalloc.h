#ifndef __GSALLOC_H
#define __GSALLOC_H

// Alloc/free methods for the IIgs's big buffers, since we have
// fragmented RAM of different types on the Teensy. It's got 1MB of
// on-chip RAM, mostly consumed by the //e, so it uses PSRAM (slower,
// but cached). Note that extmem_calloc() falls back to on-chip RAM
// when PSRAM isn't available - not terribly important for what we're
// doing since there is PSRAM on the Teensy build I've got, but if
// someone tries to run a GS on a Teensy 4.1 without PSRAM it'll try
// to use main RAM, run out, and I assume crash.

#ifdef TEENSYDUINO
#include <Arduino.h>
#define gsCalloc(n, size) extmem_calloc((n), (size))
#define gsFree(p) extmem_free(p)
#else
#include <stdlib.h>
#define gsCalloc(n, size) calloc((n), (size))
#define gsFree(p) free(p)
#endif

#endif
