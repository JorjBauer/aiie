#ifndef __GSPREFS_H
#define __GSPREFS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// The IIgs's settings, kept in a file separate from the //e's. The
// IIgs also has "battery RAM", which we also store separately.

// The IIgs was announced September 15, 1986, so that's our magic number!
#define GSPREFSMAGIC 0x09151986
#define GSPREFSVERSION 4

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

  // Version 3: the Uthernet II's slot (1-4), or 0 for none
  uint8_t slotUthernet;
  // Version 4: the parallel printer card's slot (1-4), or 0 for none
  uint8_t slotParallel;
} gsprefs_t;

#define GSPREFS_V2_SIZE 1544
static_assert(offsetof(gsprefs_t, slotUthernet) == GSPREFS_V2_SIZE,
              "version 2's fields have to stay where they were");
#define GSPREFS_V3_SIZE 1548
static_assert(sizeof(gsprefs_t) == GSPREFS_V3_SIZE,
              "version 4 fits in version 3's size");

// Checks a prefs file that's been read into p. A version 2 file is
// moved up to version 4, with no Uthernet; a version 3 file, with no
// parallel card.
static inline bool gsPrefsValid(gsprefs_t *p, size_t got)
{
  if (got < GSPREFS_V2_SIZE || p->magic != GSPREFSMAGIC)
    return false;
  if (p->version == GSPREFSVERSION && p->prefsSize == sizeof(gsprefs_t) &&
      got >= sizeof(gsprefs_t))
    return true;
  if (p->version == 2 && p->prefsSize == GSPREFS_V2_SIZE) {
    memset((uint8_t *)p + GSPREFS_V2_SIZE, 0, sizeof(gsprefs_t) - GSPREFS_V2_SIZE);
    p->version = GSPREFSVERSION;
    p->prefsSize = sizeof(gsprefs_t);
    return true;
  }
  if (p->version == 3 && p->prefsSize == GSPREFS_V3_SIZE && got >= GSPREFS_V3_SIZE) {
    p->slotParallel = 0;
    p->version = GSPREFSVERSION;
    return true;
  }
  return false;
}

#endif
