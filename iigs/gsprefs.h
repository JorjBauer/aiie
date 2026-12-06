#ifndef __GSPREFS_H
#define __GSPREFS_H

#include <stdint.h>

// The IIgs's settings, kept in a file separate from the //e's. The
// IIgs also has "battery RAM", which we also store separately.

// The IIgs was announced September 15, 1986, so that's our magic number!
#define GSPREFSMAGIC 0x09151986
#define GSPREFSVERSION 2

#define GSPREFS_PATH 255

typedef struct _gsprefs {
  uint32_t magic;
  uint16_t prefsSize;
  uint8_t version;

  uint8_t volume;
  uint16_t windowWidth;
  uint16_t windowHeight;

  char disk35[2][GSPREFS_PATH];   // the IWM's 3.5" drives
  char disk525[2][GSPREFS_PATH];  // its 5.25" drives
  char hd[2][GSPREFS_PATH];       // the HD32 card's drives

  // The BIOS's speed (SDL only), in steps of half the real machine's
  // speed like the //e's: 2 is 1x
  uint16_t speed;
} gsprefs_t;

#endif
