#include "gsdisplay.h"
#include "gsmmu.h"
#include "physicaldisplay.h"
#include "textglyph.h"

#define BANK1 0x10000   // $E1 in GSMMU's slowRam[]

GSDisplay::GSDisplay(GSMMU *m, PhysicalDisplay *d)
{
  mmu = m;
  display = d;
}

// The //e text screen's row addresses: three runs of eight rows.
// Each row is $80 long.
static uint16_t rowBase(uint8_t row)
{
  return 0x0400 + 0x80 * (row % 8) + 0x28 * (row / 8);
}

void GSDisplay::draw()
{
  if (mmu->text) {
    drawText(0);
    return;
  }
  // FIXME: lores, hires, double hires, and super hires
  if (mmu->mixed) {
    clearRows(0, 19, 0);
    drawText(20);
  } else {
    clearRows(0, 23, 0);
  }
}

void GSDisplay::drawText(uint8_t firstRow)
{
  uint8_t fg = mmu->textcol >> 4;
  uint8_t bg = mmu->textcol & 0x0F;

  // As on the //e, 80STORE turns PAGE2 into a main/aux selector for the
  // CPU, and the screen stays on page 1. 80 columns is always page 1.
  uint16_t page = 0;
  if (!mmu->col80 && mmu->page2 && !mmu->store80)
    page = 0x0400;

  for (uint8_t row = firstRow; row < 24; row++) {
    uint16_t base = rowBase(row) + page;
    for (uint8_t col = 0; col < 40; col++) {
      if (mmu->col80) {
        // Each address holds two columns: aux ($E1) on the left, main
        // ($E0) on the right
        drawCell(col * 14, row, mmu->slowRam[BANK1 + base + col], false, fg, bg);
        drawCell(col * 14 + 7, row, mmu->slowRam[base + col], false, fg, bg);
      } else {
        drawCell(col * 7, row, mmu->slowRam[base + col], true, fg, bg);
      }
    }
  }
}

// One character cell, 7 pixels by 8. In a glyph's bytes bit 0 is the
// leftmost pixel.
void GSDisplay::drawCell(uint16_t x, uint8_t row, uint8_t c, bool wide,
                         uint8_t fg, uint8_t bg)
{
  bool invert;
  const unsigned char *g = appleTextGlyph(c, mmu->altchar, &invert);
  uint8_t on = invert ? bg : fg;
  uint8_t off = invert ? fg : bg;
  for (uint8_t y = 0; y < 8; y++) {
    uint8_t d = g[y];
    for (uint8_t x2 = 0; x2 < 7; x2++) {
      uint8_t color = (d & (1 << x2)) ? on : off;
      if (wide)
        display->cacheDoubleWidePixel(x + x2, row * 8 + y, color);
      else
        display->cachePixel(x + x2, row * 8 + y, color);
    }
  }
}

void GSDisplay::clearRows(uint8_t firstRow, uint8_t lastRow, uint8_t color)
{
  for (uint16_t y = firstRow * 8; y < (lastRow + 1) * 8; y++)
    for (uint16_t x = 0; x < 280; x++)
      display->cacheDoubleWidePixel(x, y, color);
}
