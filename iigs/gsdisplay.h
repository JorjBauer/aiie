#ifndef __GSDISPLAY_H
#define __GSDISPLAY_H

#include <stdint.h>

class GSMMU;

// The IIgs's video, drawn from the Mega II's RAM in banks $E0 and $E1:
// the //e's text, lores, hires, and double hires modes, and super
// hires.
//
// Super hires is 640 pixels wide with 4096 colors, which doesn't fit
// the //e's PhysicalDisplay interface (16 indexed colors at the //e's
// bezel inset). So we draw each frame into our own RGB frame buffer
// and the front-end scales it to its window. The frame is 800x240, so
// SDL's 800x480 window doubles each line. Super hires sits in the
// middle at 640x200; the //e modes are 560x192 (each 40-column or
// hires pixel is two of ours) and also sit in the middle, unscaled.
// Everything around the picture is the border color ($C034).
//
// The 16 //e colors (text, border, lores, hires, and double hires) are
// the master color values in Apple IIgs Technical Note #63.
//
// This is the RGB output, so we ignore the Monochrome/Color register
// ($C021): it only changes the composite video (Hardware Reference p.
// 83, Table 4-13).
//
// FIXME: no flashing characters, no alternate character sets ($C02B),
// and the mode is read once per frame, so a program that changes
// modes partway down the screen gets whatever was set at the start of
// the frame.

#define GS_FRAME_W 800
#define GS_FRAME_H 240

// Where the //e's 560x192 picture and super hires's 640x200 sit
#define GS_II_X  ((GS_FRAME_W - 560) / 2)
#define GS_II_Y  ((GS_FRAME_H - 192) / 2)
#define GS_SHR_X ((GS_FRAME_W - 640) / 2)
#define GS_SHR_Y ((GS_FRAME_H - 200) / 2)

class GSDisplay {
 public:
  GSDisplay(GSMMU *mmu);

  // Draws the whole screen as the video switches have it now
  void draw();

  // One of the 16 //e colors as 0x00RRGGBB
  static uint32_t appleColor(uint8_t c);

  // The last frame drawn, 0x00RRGGBB
  uint32_t frame[GS_FRAME_H][GS_FRAME_W];

 protected:
  void fill(uint32_t rgb);
  void put(uint16_t x, uint16_t y, uint32_t rgb);   // in the //e's 560x192

  void drawText(uint8_t firstRow);
  void drawCell(uint16_t x, uint8_t row, uint8_t c, bool wide,
                uint32_t fg, uint32_t bg);
  void drawLores(uint8_t lastRow);
  void drawHires(uint8_t lastLine);
  void drawDoubleHires(uint8_t lastLine);
  void drawSuperHires();

  uint16_t graphicsPage(uint16_t page1);

  GSMMU *mmu;
};

#endif
