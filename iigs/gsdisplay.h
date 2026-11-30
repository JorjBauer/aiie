#ifndef __GSDISPLAY_H
#define __GSDISPLAY_H

#include <stdint.h>

class GSMMU;
class PhysicalDisplay;

// The IIgs's video, drawn from the Mega II's RAM in banks $E0 and $E1.
// So far that's just the //e text modes, 40 and 80 columns, in the
// colors TEXTCOL ($C022) sets: the foreground in the high nibble and the
// background in the low one (Apple IIgs Hardware Reference p. 62, Table
// 4-3). Those are the //e's lores colors in the //e's order, so the
// physical displays' palette (the c_* values in appledisplay.h) works
// unchanged.
//
// I'm following the pattern from AppleDisplay, drawing through a
// PhysicalDisplay class: 40 columns as double-wide pixels on a
// 280x192 screen, 80 columns as single ones on 560x192.
//
// FIXME: no graphics modes, no border ($C034), no flashing
// characters, no monochrome ($C021), and no alternate character sets
// ($C02B). Just bootstrapping...

class GSDisplay {
 public:
  GSDisplay(GSMMU *mmu, PhysicalDisplay *display);

  // Draws the whole screen as the video switches have it now
  void draw();

 protected:
  void drawText(uint8_t firstRow);
  void drawCell(uint16_t x, uint8_t row, uint8_t c, bool wide,
                uint8_t fg, uint8_t bg);
  void clearRows(uint8_t firstRow, uint8_t lastRow, uint8_t color);

  GSMMU *mmu;
  PhysicalDisplay *display;
};

#endif
