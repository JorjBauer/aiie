// test-gstext: GSDisplay's text modes, pixel by pixel.
//
// We write characters straight into the Mega II's text page (banks $E0
// and $E1), set the video switches and TEXTCOL, draw a frame into a
// framebuffer, and compare each cell with the glyph from font.h in the
// colors TEXTCOL sets. Runs ROM-less, purely a functional test.

#include <stdio.h>
#include <string.h>

#include "iigs/gsmmu.h"
#include "iigs/gsdisplay.h"
#include "physicaldisplay.h"
#include "font.h"

// GSDisplay never calls these, and the real ones (physicaldisplay.cpp)
// need the //e's VM and UI, so use these stubs for the test
void PhysicalDisplay::redraw() {}
void PhysicalDisplay::drawCharacter(uint8_t, uint16_t, uint16_t, char) {}
void PhysicalDisplay::drawString(uint8_t, uint16_t, uint16_t, const char *) {}

#define W 560
#define H 192
static uint8_t fb[H][W];

// 40 columns arrive as double-wide pixels; we store both halves, so every
// mode is checked at 560 across
class RecordingDisplay : public PhysicalDisplay {
 public:
  virtual void blit() {}
  virtual void flush() {}
  virtual void drawUIImage(uint8_t) {}
  virtual void drawDriveActivity(int8_t, int8_t, int8_t, int8_t) {}
  virtual void drawImageOfSizeAt(const uint8_t *, uint16_t, uint16_t,
                                 uint16_t, uint16_t) {}
  virtual void drawPixel(uint16_t, uint16_t, uint16_t) {}
  virtual void clrScr(uint8_t) {}
  virtual void cachePixel(uint16_t x, uint16_t y, uint8_t c) {
    if (x < W && y < H) fb[y][x] = c;
  }
  virtual void cacheDoubleWidePixel(uint16_t x, uint16_t y, uint8_t c) {
    cachePixel(x * 2, y, c);
    cachePixel(x * 2 + 1, y, c);
  }
};

static GSMMU mmu;
static RecordingDisplay rec;
static GSDisplay gs(&mmu, &rec);
static int failures = 0;

static uint16_t rowBase(int row)
{
  return 0x0400 + 0x80 * (row % 8) + 0x28 * (row / 8);
}

static void clearText(uint8_t v)
{
  for (int r = 0; r < 24; r++)
    for (int c = 0; c < 40; c++) {
      for (int page = 0; page < 2; page++) {
        uint16_t a = rowBase(r) + page * 0x400 + c;
        mmu.slowRam[a] = v;
        mmu.slowRam[0x10000 + a] = v;
      }
    }
}

static void frame()
{
  memset(fb, 0xEE, sizeof(fb));   // nothing GSDisplay could draw
  gs.draw();
}

// Checks one cell: x is in 560-wide pixels, each glyph pixel is 'scale'
// wide (2 for 40 columns, 1 for 80)
static void expectCell(const char *what, int x, int row, const unsigned char *glyph,
                       bool inverse, uint8_t fg, uint8_t bg, int scale)
{
  int bad = 0;
  for (int y = 0; y < 8; y++)
    for (int px = 0; px < 7; px++) {
      bool lit = glyph[y] & (1 << px);
      uint8_t want = (lit != inverse) ? fg : bg;
      for (int s = 0; s < scale; s++) {
        uint8_t got = fb[row * 8 + y][x + px * scale + s];
        if (got != want) {
          if (!bad)
            printf("FAIL %s: pixel (%d,%d) is %d, wanted %d\n", what,
                   x + px * scale + s, row * 8 + y, got, want);
          bad++;
        }
      }
    }
  if (bad) failures++;
  else printf("ok   %s\n", what);
}

static void expectFill(const char *what, int y0, int y1, uint8_t color)
{
  for (int y = y0; y < y1; y++)
    for (int x = 0; x < W; x++)
      if (fb[y][x] != color) {
        printf("FAIL %s: pixel (%d,%d) is %d, wanted %d\n", what, x, y,
               fb[y][x], color);
        failures++;
        return;
      }
  printf("ok   %s\n", what);
}

static const unsigned char *uc(char c) { return &ucase_glyphs[(c & 0x3F) * 8]; }
static const unsigned char *lc(char c) { return &lcase_glyphs[(c - 0x60) * 8]; }

int main()
{
  const uint8_t YELLOW = 0xD, DKBLUE = 0x2;

  // 40 columns, page 1, yellow on dark blue
  mmu.Reset();
  mmu.textcol = (YELLOW << 4) | DKBLUE;
  clearText(0xA0);
  mmu.slowRam[rowBase(0) + 0] = 0xC8;    // 'H', normal
  mmu.slowRam[rowBase(1) + 1] = 0x01;    // 'A', inverse
  mmu.slowRam[rowBase(9) + 20] = 0xE5;   // 'e', normal lowercase
  mmu.slowRam[rowBase(23) + 39] = 0xDA;  // 'Z', bottom right
  mmu.slowRam[0x10000 + rowBase(0) + 0] = 0xC1;   // aux: not shown in 40 columns
  frame();
  expectCell("40 col: normal H at 0,0", 0, 0, uc('H'), false, YELLOW, DKBLUE, 2);
  expectCell("40 col: inverse A at 1,1", 14, 1, uc('A'), true, YELLOW, DKBLUE, 2);
  expectCell("40 col: lowercase e at 20,9", 280, 9, lc('e'), false, YELLOW, DKBLUE, 2);
  expectCell("40 col: Z at 39,23", 546, 23, uc('Z'), false, YELLOW, DKBLUE, 2);
  expectCell("40 col: space is background", 28, 0, uc(' '), false, YELLOW, DKBLUE, 2);

  // TEXTCOL is read at each frame
  mmu.textcol = 0xF0;
  frame();
  expectCell("40 col: TEXTCOL $F0 is white on black", 0, 0, uc('H'), false, 0xF, 0x0, 2);

  // Page 2, and 80STORE pinning the screen to page 1
  clearText(0xA0);
  mmu.slowRam[rowBase(0)] = 0xB1;           // '1' on page 1
  mmu.slowRam[rowBase(0) + 0x400] = 0xB2;   // '2' on page 2
  mmu.page2 = true;
  frame();
  expectCell("40 col: PAGE2 shows page 2", 0, 0, uc('2'), false, 0xF, 0x0, 2);
  mmu.store80 = true;
  frame();
  expectCell("40 col: PAGE2 with 80STORE shows page 1", 0, 0, uc('1'), false, 0xF, 0x0, 2);
  mmu.page2 = mmu.store80 = false;

  // 80 columns: aux is the left column of each pair, main the right
  clearText(0xA0);
  mmu.col80 = true;
  mmu.slowRam[0x10000 + rowBase(3) + 5] = 0xC1;   // 'A', aux
  mmu.slowRam[rowBase(3) + 5] = 0xC2;             // 'B', main
  frame();
  expectCell("80 col: aux A at column 10", 70, 3, uc('A'), false, 0xF, 0x0, 1);
  expectCell("80 col: main B at column 11", 77, 3, uc('B'), false, 0xF, 0x0, 1);
  mmu.page2 = true;
  frame();
  expectCell("80 col: PAGE2 doesn't move the screen", 70, 3, uc('A'), false, 0xF, 0x0, 1);
  mmu.page2 = false;
  mmu.col80 = false;

  // ALTCHAR: $40 is MouseText with it, an inverse '@' without it
  clearText(0xA0);
  mmu.slowRam[rowBase(0)] = 0x40;
  frame();
  expectCell("ALTCHAR off: $40 is inverse @", 0, 0, uc('@'), true, 0xF, 0x0, 2);
  mmu.altchar = true;
  frame();
  expectCell("ALTCHAR on: $40 is MouseText", 0, 0, &mousetext_glyphs[0], false, 0xF, 0x0, 2);
  mmu.altchar = false;

  // Graphics: black until we draw them, with mixed mode's four text lines
  mmu.slowRam[rowBase(20)] = 0xCD;   // 'M'
  mmu.text = false;
  frame();
  expectFill("graphics: all black (no graphics modes yet)", 0, 192, 0);
  mmu.mixed = true;
  frame();
  expectFill("mixed: graphics part black", 0, 160, 0);
  expectCell("mixed: text in row 20", 0, 20, uc('M'), false, 0xF, 0x0, 2);

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
