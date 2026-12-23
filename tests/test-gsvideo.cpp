// test-gsvideo: GSDisplay's graphics modes and border, pixel by pixel.
//
// We write bytes straight into banks $E0 and $E1, set the video
// switches, draw a frame, and check pixels against the Apple IIgs
// Hardware Reference, chapter 4: lores and its colors (pp. 84-85), the
// hires color rules (Table 4-15, p. 87), the double hires byte patterns
// (Table 4-16, p. 88), NEWVIDEO (Table 4-17, p. 90), and super hires
// (pp. 91-98). Runs ROM-less.
//
// tests/test-gstext covers the text modes.

#include <stdio.h>
#include <string.h>

#include "iigs/gsmmu.h"
#include "iigs/gsdisplay.h"

static GSMMU mmu;
static GSDisplay gs(&mmu);
static int failures = 0;

static uint8_t *e0 = NULL;
static uint8_t *e1 = NULL;

static void frame()
{
  memset(gs.frame, 0xEE, sizeof(gs.frame));   // nothing GSDisplay could draw
  gs.draw();
}

// Every pixel in a rectangle of the frame is rgb
static void expectRect(const char *what, int x0, int y0, int w, int h,
                       uint32_t rgb)
{
  for (int y = y0; y < y0 + h; y++)
    for (int x = x0; x < x0 + w; x++)
      if (gs.frame[y][x] != rgb) {
        printf("FAIL %s: pixel (%d,%d) is $%06X, wanted $%06X\n", what, x, y,
               gs.frame[y][x], rgb);
        failures++;
        return;
      }
  printf("ok   %s\n", what);
}

// The same in the //e's 560x192 picture, with one of the 16 colors
static void expectII(const char *what, int x0, int y0, int w, int h, uint8_t c)
{
  expectRect(what, GS_II_X + x0, GS_II_Y + y0, w, h, GSDisplay::appleColor(c));
}

// The same in super hires's 640x200
static void expectSHR(const char *what, int x0, int y0, int w, int h,
                      uint32_t rgb)
{
  expectRect(what, GS_SHR_X + x0, GS_SHR_Y + y0, w, h, rgb);
}

static void clearVideo()
{
  memset(e0, 0, 0x10000);
  memset(e1, 0, 0x10000);
  mmu.Reset();
}

int main()
{
  e0 = mmu.slowRam;
  e1 = mmu.slowRam + 0x10000;

  // The master colors (Technical Note #63)
  if (GSDisplay::appleColor(0x1) == 0xDD0033 && GSDisplay::appleColor(0xF) == 0xFFFFFF)
    printf("ok   master colors: deep red $0D03, white $0FFF\n");
  else {
    printf("FAIL master colors: deep red $%06X, white $%06X\n",
           GSDisplay::appleColor(0x1), GSDisplay::appleColor(0xF));
    failures++;
  }

  // border area
  clearVideo();
  mmu.border = 0x6;
  frame();
  expectRect("border: top left corner", 0, 0, 8, 8, GSDisplay::appleColor(6));
  expectRect("border: just left of the //e picture", GS_II_X - 1, GS_II_Y, 1, 192,
             GSDisplay::appleColor(6));
  expectRect("border: just below the //e picture", GS_II_X, GS_II_Y + 192, 560, 1,
             GSDisplay::appleColor(6));
  mmu.border = 0;

  // Lores: $D8 is a brown block atop a yellow one (p. 84)
  clearVideo();
  mmu.text = false;
  e0[0x400] = 0xD8;
  e0[0x401] = 0x0F;
  e0[0x800] = 0x11;      // page 2
  frame();
  expectII("lores: $D8 top is brown", 0, 0, 14, 4, 0x8);
  expectII("lores: $D8 bottom is yellow", 0, 4, 14, 4, 0xD);
  expectII("lores: next block is white over black", 14, 0, 14, 4, 0xF);
  expectII("lores: next block's bottom", 14, 4, 14, 4, 0x0);
  mmu.page2 = true;
  frame();
  expectII("lores: PAGE2 shows page 2", 0, 0, 14, 8, 0x1);
  mmu.store80 = true;
  frame();
  expectII("lores: PAGE2 with 80STORE shows page 1", 0, 0, 14, 4, 0x8);
  mmu.page2 = mmu.store80 = false;

  // Double lores: aux on the left with its color bits rotated
  mmu.col80 = mmu.dhires = true;
  e1[0x400] = 0x88;      // shows as $11
  e0[0x400] = 0x2C;
  frame();
  expectII("double lores: aux $88 is deep red", 0, 0, 7, 8, 0x1);
  expectII("double lores: main $2C top is light green", 7, 0, 7, 4, 0xC);
  expectII("double lores: main $2C bottom is dark blue", 7, 4, 7, 4, 0x2);

  // Mixed: rows 20-23 are text
  mmu.col80 = mmu.dhires = false;
  e0[0x650] = 0xFF;          // lores row 20, all white
  frame();
  expectII("lores without mixed: row 20 drawn", 0, 160, 14, 8, 0xF);
  mmu.mixed = true;
  mmu.textcol = 0x22;        // dark blue on dark blue, to tell it apart
  frame();
  expectII("lores mixed: row 20 is text", 0, 160, 14, 8, 0x2);
  mmu.mixed = false;

  // Hires (Table 4-15). Pixel n is at 2n in the 560 picture.
  clearVideo();
  mmu.text = false;
  mmu.hires = true;
  e0[0x2000] = 0x01;     // line 0: pixel 0 alone, even
  e0[0x2400] = 0x02;     // line 1: pixel 1 alone, odd
  e0[0x2800] = 0x81;     // line 2: even with bit 7
  e0[0x2C00] = 0x82;     // line 3: odd with bit 7
  e0[0x3000] = 0x03;     // line 4: two together
  e0[0x2080] = 0x40;     // line 8: pixel 6
  e0[0x2081] = 0x01;     //         and pixel 7 next to it, in the next byte
  e0[0x3FF7] = 0x40;     // line 191, pixel 279
  frame();
  expectII("hires: even pixel is purple", 0, 0, 2, 1, 0x3);
  expectII("hires: its neighbor is black", 2, 0, 2, 1, 0x0);
  expectII("hires: odd pixel is green", 2, 1, 2, 1, 0xC);
  expectII("hires: even with bit 7 is blue", 0, 2, 2, 1, 0x6);
  expectII("hires: odd with bit 7 is orange", 2, 3, 2, 1, 0x9);
  expectII("hires: two together are white", 0, 4, 4, 1, 0xF);
  expectII("hires: neighbors across a byte are white", 12, 8, 4, 1, 0xF);
  expectII("hires: line 191's last pixel is green", 558, 191, 2, 1, 0xC);
  e0[0x4000] = 0x01;
  mmu.page2 = true;
  frame();
  expectII("hires: PAGE2 shows page 2", 0, 0, 2, 1, 0x3);
  expectII("hires: page 2's line 1 is empty", 2, 1, 2, 1, 0x0);
  mmu.page2 = false;

  // Double hires: each color's repeating byte pattern (Table 4-16),
  // aux byte 0, main byte 1, aux byte 2, main byte 3, across a whole
  // line
  clearVideo();
  mmu.text = false;
  mmu.hires = mmu.col80 = mmu.dhires = true;
  struct { const char *name; uint8_t c; uint8_t b[4]; } dhr[] = {
    { "black",       0x0, { 0x00, 0x00, 0x00, 0x00 } },
    { "deep red",    0x1, { 0x08, 0x11, 0x22, 0x44 } },
    { "brown",       0x8, { 0x44, 0x08, 0x11, 0x22 } },
    { "orange",      0x9, { 0x4C, 0x19, 0x33, 0x66 } },
    { "dark green",  0x4, { 0x22, 0x44, 0x08, 0x11 } },
    { "dark gray",   0x5, { 0x2A, 0x55, 0x2A, 0x55 } },
    { "green",       0xC, { 0x66, 0x4C, 0x19, 0x33 } },
    { "yellow",      0xD, { 0x6E, 0x5D, 0x3B, 0x77 } },
    { "dark blue",   0x2, { 0x11, 0x22, 0x44, 0x08 } },
    { "purple",      0x3, { 0x19, 0x33, 0x66, 0x4C } },
    { "light gray",  0xA, { 0x55, 0x2A, 0x55, 0x2A } },
    { "pink",        0xB, { 0x5D, 0x3B, 0x77, 0x6E } },
    { "medium blue", 0x6, { 0x33, 0x66, 0x4C, 0x19 } },
    { "light blue",  0x7, { 0x3B, 0x77, 0x6E, 0x5D } },
    { "aquamarine",  0xE, { 0x77, 0x6E, 0x5D, 0x3B } },
    { "white",       0xF, { 0x7F, 0x7F, 0x7F, 0x7F } },
  };
  for (unsigned i = 0; i < sizeof(dhr) / sizeof(dhr[0]); i++) {
    uint16_t line = 0x2000 + 0x400 * (i % 8) + 0x80 * (i / 8);   // lines 0-15
    for (int col = 0; col < 40; col += 2) {
      e1[line + col] = dhr[i].b[0];
      e0[line + col] = dhr[i].b[1];
      e1[line + col + 1] = dhr[i].b[2];
      e0[line + col + 1] = dhr[i].b[3];
    }
  }
  frame();
  for (unsigned i = 0; i < sizeof(dhr) / sizeof(dhr[0]); i++) {
    char what[64];
    snprintf(what, sizeof(what), "double hires: %s", dhr[i].name);
    expectII(what, 0, i, 560, 1, dhr[i].c);
  }
  expectII("double hires: line 16 is black", 0, 16, 560, 1, 0x0);

  // Without 80COL it's plain hires: the main bytes alone
  mmu.col80 = false;
  frame();
  expectII("80COL off: deep red's main $11 is hires", 0, 1, 2, 1, 0x3);
  mmu.col80 = true;

  // NEWVIDEO bit 5: black and white, a pixel per bit
  memset(e0 + 0x2000, 0, 0x2000);
  memset(e1 + 0x2000, 0, 0x2000);
  e1[0x2000] = 0x05;
  mmu.newvideo = 0x20;
  frame();
  expectII("double hires mono: bit 0 is white", 0, 0, 1, 1, 0xF);
  expectII("double hires mono: bit 1 is black", 1, 0, 1, 1, 0x0);
  expectII("double hires mono: bit 2 is white", 2, 0, 1, 1, 0xF);
  mmu.newvideo = 0;
  frame();
  expectII("double hires color: $05 is one block", 0, 0, 4, 1, 0xA);

  // Super hires. Colors are $0RGB, stored green/blue then red (p. 94).
  clearVideo();
  mmu.newvideo = 0xC1;   // text is still on: bit 7 overrides it
  mmu.border = 0x9;
  uint8_t *pal0 = e1 + 0x9E00;
  uint8_t *pal3 = e1 + 0x9E00 + 3 * 32;
  pal0[1 * 2] = 0x23; pal0[1 * 2 + 1] = 0x01;   // color 1 is $0123
  pal0[2 * 2] = 0xF0; pal0[2 * 2 + 1] = 0x00;   // color 2 is green
  pal0[8 * 2] = 0x00; pal0[8 * 2 + 1] = 0x0F;   // 8 red
  pal0[13 * 2] = 0x0F; pal0[13 * 2 + 1] = 0x00; // 13 blue
  pal0[7 * 2] = 0xFF; pal0[7 * 2 + 1] = 0x0F;   // 7 white
  pal3[1 * 2] = 0x0F; pal3[1 * 2 + 1] = 0x00;   // palette 3's color 1 is blue

  uint8_t *pix = e1 + 0x2000;
  pix[0] = 0x12;                   // line 0, 320 mode, palette 0
  e1[0x9D01] = 0x03;               // line 1, palette 3
  pix[160] = 0x10;
  e1[0x9D02] = 0x20;               // line 2, fill mode
  pix[320] = 0x10;
  pix[480] = 0x10;                 // line 3, no fill
  e1[0x9D04] = 0x80;               // line 4, 640 mode
  pix[640] = 0x1B;                 // pixel values 0, 1, 2, 3
  pix[0x7CFF] = 0x02;              // line 199's last byte
  frame();
  expectSHR("super hires: $0123 is $112233", 0, 0, 2, 1, 0x112233);
  expectSHR("super hires: 320 pixel is two wide", 2, 0, 2, 1, 0x00FF00);
  expectSHR("super hires: SCB palette 3", 0, 1, 2, 1, 0x0000FF);
  expectSHR("super hires: fill mode repeats across the line", 0, 2, 640, 1, 0x112233);
  expectSHR("super hires: no fill, color 0 is black", 2, 3, 638, 1, 0x000000);
  expectSHR("super hires 640: pixel 1 uses color 8", 0, 4, 1, 1, 0xFF0000);
  expectSHR("super hires 640: pixel 2 uses color 13", 1, 4, 1, 1, 0x0000FF);
  expectSHR("super hires 640: pixel 3 uses color 2", 2, 4, 1, 1, 0x00FF00);
  expectSHR("super hires 640: pixel 4 uses color 7", 3, 4, 1, 1, 0xFFFFFF);
  expectSHR("super hires: line 199's last pixel", 638, 199, 2, 1, 0x00FF00);
  expectRect("super hires: border on the left", GS_SHR_X - 1, GS_SHR_Y, 1, 200,
             GSDisplay::appleColor(9));
  expectRect("super hires: border below", GS_SHR_X, GS_SHR_Y + 200, 640, 1,
             GSDisplay::appleColor(9));

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
