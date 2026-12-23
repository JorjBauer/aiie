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

// GS_SMALL_FRAME (the Teensy's) is a 320x240 RGB565 frame instead, the
// size and format of the ILI9341 panel's own buffer, so we can draw
// straight into it. It's obviously half the width we would need, so we
// do the same thing that we do for the //e: blend two pixels to one
// for the //e 560 pixel mode or the IIgs super hires 640 mode. We'll
// never be able to run the 800x240 panel directly for the IIgs anyway,
// because we simply don't have the 750K RAM to back it.

#if defined(TEENSYDUINO) && !defined(GS_SMALL_FRAME)
#define GS_SMALL_FRAME
#endif

#ifdef GS_SMALL_FRAME
#define GS_FRAME_W 320
#define GS_FRAME_H 240
#define GS_XSHIFT 1
typedef uint16_t gspixel_t;   // RGB565
#else
#define GS_FRAME_W 800
#define GS_FRAME_H 240
#define GS_XSHIFT 0
typedef uint32_t gspixel_t;   // 0x00RRGGBB
#endif

// Where the //e's 560x192 picture and super hires's 640x200 sit
#define GS_II_X  ((GS_FRAME_W - (560 >> GS_XSHIFT)) / 2)
#define GS_II_Y  ((GS_FRAME_H - 192) / 2)
#define GS_SHR_X ((GS_FRAME_W - (640 >> GS_XSHIFT)) / 2)
#define GS_SHR_Y ((GS_FRAME_H - 200) / 2)

class GSDisplay {
 public:
  GSDisplay(GSMMU *mmu);

  // Draws the whole screen as the video switches have it now
  void draw();

  // One of the 16 //e colors as 0x00RRGGBB
  static uint32_t appleColor(uint8_t c);

  static gspixel_t pixel(uint32_t rgb);

  // Rows of the frame that the border isn't drawn in; the front-end can 
  // draw its own metadata or debugging info there
  uint16_t reservedFirst, reservedCount;

#ifdef GS_SMALL_FRAME
  // Where to draw: GS_FRAME_W x GS_FRAME_H pixels
  void setFrame(gspixel_t *buf) { frame = (gspixel_t (*)[GS_FRAME_W])buf; }

  // The last frame drawn
  gspixel_t (*frame)[GS_FRAME_W];
#else
  // The last frame drawn, 0x00RRGGBB
  uint32_t frame[GS_FRAME_H][GS_FRAME_W];
#endif

 protected:
  void fillBorder(uint32_t rgb, uint16_t x, uint16_t y, uint16_t w, uint16_t h);
  void put(uint16_t x, uint16_t y, gspixel_t c);   // in the //e's 560x192
  // Two of the //e's pixels of one color, from an even x: one of ours in
  // the small frame, so we skip the blend
  void put2(uint16_t x, uint16_t y, gspixel_t c);

  void drawText(uint8_t firstRow);
  void drawCell(uint16_t x, uint8_t row, uint8_t c, bool wide,
                gspixel_t fg, gspixel_t bg);
  void drawLores(uint8_t lastRow);
  void drawHires(uint8_t lastLine);
  void drawDoubleHires(uint8_t lastLine);
  void drawSuperHires();

  uint16_t graphicsPage(uint16_t page1);

  GSMMU *mmu;

  // The 16 //e colors
  gspixel_t iiColor[16];
};

#endif
