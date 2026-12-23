#include <string.h>

#include "gsdisplay.h"
#include "gsmmu.h"
#include "textglyph.h"

#define BANK1 0x10000   // $E1 in GSMMU's slowRam[]

// The master color values (Apple IIgs Technical Note #63), $0RGB
static const uint16_t masterColors[16] = {
  0x0000,   // black
  0x0D03,   // deep red
  0x0009,   // dark blue
  0x0D2D,   // purple
  0x0072,   // dark green
  0x0555,   // dark gray
  0x022F,   // medium blue
  0x06AF,   // light blue
  0x0850,   // brown
  0x0F60,   // orange
  0x0AAA,   // light gray
  0x0F98,   // pink
  0x01D0,   // light green
  0x0FF0,   // yellow
  0x04F9,   // aquamarine
  0x0FFF    // white
};

// 4 bits of red, green, and blue ($0RGB) as 0x00RRGGBB
static uint32_t rgb12(uint16_t c)
{
  uint32_t r = (c >> 8) & 0x0F, g = (c >> 4) & 0x0F, b = c & 0x0F;
  return (r * 17) << 16 | (g * 17) << 8 | (b * 17);
}

uint32_t GSDisplay::appleColor(uint8_t c)
{
  return rgb12(masterColors[c & 0x0F]);
}

#ifdef GS_SMALL_FRAME
// Two RGB565 pixels' average, without letting one color's carry run
// into the next.
static inline uint16_t blend565(uint16_t a, uint16_t b)
{
  return (uint16_t)((a & b) + (((a ^ b) & 0xF7DE) >> 1));
}
#endif

gspixel_t GSDisplay::pixel(uint32_t rgb)
{
#ifdef GS_SMALL_FRAME
  return (gspixel_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
#else
  return rgb;
#endif
}

GSDisplay::GSDisplay(GSMMU *m)
{
  mmu = m;
  reservedFirst = reservedCount = 0;
  for (int i = 0; i < 16; i++)
    iiColor[i] = pixel(appleColor(i));
#ifdef GS_SMALL_FRAME
  frame = NULL;
#else
  memset(frame, 0, sizeof(frame));
#endif
}

// The //e text screen's row addresses: three runs of eight rows.
// Each row is $80 long.
static uint16_t rowBase(uint8_t row)
{
  return 0x0400 + 0x80 * (row % 8) + 0x28 * (row / 8);
}

// The offset of a hires line in its page: each text row's 8 lines span $400
static uint16_t hiresLine(uint8_t line)
{
  return 0x400 * (line % 8) + 0x80 * ((line / 8) % 8) + 0x28 * (line / 64);
}

void GSDisplay::put(uint16_t x, uint16_t y, gspixel_t c)
{
#ifdef GS_SMALL_FRAME
  // The even pixel of a pair is drawn first, and the odd one is blended
  // into it
  gspixel_t *p = &frame[GS_II_Y + y][GS_II_X + (x >> 1)];
  *p = (x & 1) ? blend565(*p, c) : c;
#else
  frame[GS_II_Y + y][GS_II_X + x] = c;
#endif
}

void GSDisplay::put2(uint16_t x, uint16_t y, gspixel_t c)
{
#ifdef GS_SMALL_FRAME
  frame[GS_II_Y + y][GS_II_X + (x >> 1)] = c;
#else
  frame[GS_II_Y + y][GS_II_X + x] = c;
  frame[GS_II_Y + y][GS_II_X + x + 1] = c;
#endif
}

// Fills everything around the picture (x, y, w, h) with the border
// color. Every mode draws every pixel of its picture, so we never erase
// it first: on the Teensy the frame is the panel's buffer, which DMA is
// sending all the time, and a whole-frame fill flickered there, so this
// is probably better.
void GSDisplay::fillBorder(uint32_t rgb, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
  gspixel_t c = pixel(rgb);
  for (uint16_t row = 0; row < GS_FRAME_H; row++) {
    if (row >= reservedFirst && row < reservedFirst + reservedCount)
      continue;
    if (row < y || row >= y + h) {
      for (uint16_t col = 0; col < GS_FRAME_W; col++)
        frame[row][col] = c;
    } else {
      for (uint16_t col = 0; col < x; col++)
        frame[row][col] = c;
      for (uint16_t col = x + w; col < GS_FRAME_W; col++)
        frame[row][col] = c;
    }
  }
}

void GSDisplay::draw()
{
#ifdef GS_SMALL_FRAME
  if (!frame)
    return;
#endif
  uint32_t border = appleColor(mmu->border);

  // NEWVIDEO bit 7 turns off all of the //e's modes (Hardware
  // Reference p. 90, Table 4-17)
  if (mmu->newvideo & 0x80) {
    fillBorder(border, GS_SHR_X, GS_SHR_Y, 640 >> GS_XSHIFT, 200);
    drawSuperHires();
    return;
  }

  fillBorder(border, GS_II_X, GS_II_Y, 560 >> GS_XSHIFT, 192);
  if (mmu->text) {
    drawText(0);
    return;
  }

  // Mixed mode is graphics down to line 160 and text rows 20-23 below
  uint8_t lastLine = mmu->mixed ? 160 : 192;
  bool dbl = mmu->col80 && mmu->dhires;
  if (mmu->hires) {
    if (dbl)
      drawDoubleHires(lastLine);
    else
      drawHires(lastLine);
  } else {
    drawLores(lastLine / 8);
  }
  if (mmu->mixed)
    drawText(20);
}

// As on the //e, 80STORE turns PAGE2 into a main/aux selector for the
// CPU, and the screen stays on page 1
uint16_t GSDisplay::graphicsPage(uint16_t page1)
{
  if (mmu->page2 && !mmu->store80)
    return page1 * 2;
  return page1;
}

void GSDisplay::drawText(uint8_t firstRow)
{
  gspixel_t fg = iiColor[mmu->textcol >> 4];
  gspixel_t bg = iiColor[mmu->textcol & 0x0F];

  // 80 columns is always page 1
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
        drawCell(col * 14, row, mmu->slowRam[base + col], true, fg, bg);
      }
    }
  }
}

// One character cell, 7 pixels by 8 (14 by 8 if it's wide). In a
// glyph's bytes bit 0 is the leftmost pixel.
void GSDisplay::drawCell(uint16_t x, uint8_t row, uint8_t c, bool wide,
                         gspixel_t fg, gspixel_t bg)
{
  bool invert;
  const unsigned char *g = appleTextGlyph(c, mmu->altchar, &invert);
  gspixel_t on = invert ? bg : fg;
  gspixel_t off = invert ? fg : bg;
  for (uint8_t y = 0; y < 8; y++) {
    uint8_t d = g[y];
    for (uint8_t x2 = 0; x2 < 7; x2++) {
      gspixel_t color = (d & (1 << x2)) ? on : off;
      if (wide) {
        put2(x + x2 * 2, row * 8 + y, color);
      } else {
        put(x + x2, row * 8 + y, color);
      }
    }
  }
}

// In double lores the aux columns have their colors' bits rotated one
// place (as in double hires, Table 4-16)
static uint8_t unswizzle(uint8_t c)
{
  return ((c & 0x77) << 1) | ((c & 0x88) >> 3);
}

// Each byte is two blocks, the low nibble on top (Hardware Reference
// p. 84). In 80 columns (80COL and DHIRES) there are 80 blocks across,
// aux and main alternating like 80-column text.
void GSDisplay::drawLores(uint8_t lastRow)
{
  uint16_t page = graphicsPage(0x400) - 0x400;
  bool dbl = mmu->col80 && mmu->dhires;
  for (uint8_t row = 0; row < lastRow; row++) {
    uint16_t base = rowBase(row) + page;
    for (uint8_t col = 0; col < 40; col++) {
      uint8_t c[2];
      uint8_t n = 1;
      if (dbl) {
        c[0] = unswizzle(mmu->slowRam[BANK1 + base + col]);
        c[1] = mmu->slowRam[base + col];
        n = 2;
      } else {
        c[0] = mmu->slowRam[base + col];
      }
      uint8_t w = 14 / n;
      for (uint8_t i = 0; i < n; i++) {
        gspixel_t top = iiColor[c[i] & 0x0F];
        gspixel_t bottom = iiColor[c[i] >> 4];
        for (uint8_t y = 0; y < 8; y++) {
          gspixel_t color = y < 4 ? top : bottom;
          if (n == 1) {
            // 14 across, from an even x
            for (uint8_t x = 0; x < w; x += 2)
              put2(col * 14 + x, row * 8 + y, color);
          } else {
            for (uint8_t x = 0; x < w; x++)
              put(col * 14 + i * w + x, row * 8 + y, color);
          }
        }
      }
    }
  }
}

// The color rules are the ones in Table 4-15 (p. 87): a lit pixel with
// a lit neighbor is white, and a lone one is purple or green in even
// or odd columns, or blue or orange if its byte has bit 7 set. Each of
// the 280 pixels is two of ours.
//
// FIXME: the real hardware shifts a byte with bit 7 set by half a
// pixel. We don't, so the edges between the two color sets aren't
// quite right. And we don't have the BIOS video modes from the //e build
// yet so a solid color area draws as stripes.
void GSDisplay::drawHires(uint8_t lastLine)
{
  uint16_t page = graphicsPage(0x2000);
  for (uint8_t line = 0; line < lastLine; line++) {
    const uint8_t *src = mmu->slowRam + page + hiresLine(line);
    bool bits[282];
    bool high[280];
    bits[0] = bits[281] = false;
    for (uint8_t col = 0; col < 40; col++) {
      for (uint8_t i = 0; i < 7; i++) {
        bits[1 + col * 7 + i] = src[col] & (1 << i);
        high[col * 7 + i] = src[col] & 0x80;
      }
    }
    for (uint16_t x = 0; x < 280; x++) {
      uint8_t c = 0;   // black
      if (bits[1 + x]) {
        if (bits[x] || bits[2 + x])
          c = 15;   // white
        else if (x & 1)
          c = high[x] ? 9 : 12;   // orange or green
        else
          c = high[x] ? 6 : 3;    // blue or purple
      }
      put2(x * 2, line, iiColor[c]);
    }
  }
}

// Double hires is 560 bits a line, from aux and main bytes in turn
// like 80-column text (p. 88). Each group of 4 bits is one of the 16
// colors (Table 4-16), drawn as a 4-pixel block. NEWVIDEO bit 5 shows
// it in black and white instead (p. 90, Table 4-17).
//
// FIXME: the book describes the color as a 4-pixel window that moves
// along the line a pixel at a time. We use fixed blocks of 4, so the
// edge where one color meets another is off by up to 3 pixels.
void GSDisplay::drawDoubleHires(uint8_t lastLine)
{
  uint16_t page = graphicsPage(0x2000);
  bool mono = mmu->newvideo & 0x20;
  gspixel_t black = iiColor[0], white = iiColor[15];
  for (uint8_t line = 0; line < lastLine; line++) {
    uint16_t a = page + hiresLine(line);
    uint8_t bits[560];
    for (uint8_t col = 0; col < 40; col++) {
      uint8_t aux = mmu->slowRam[BANK1 + a + col];
      uint8_t main = mmu->slowRam[a + col];
      for (uint8_t i = 0; i < 7; i++) {
        bits[col * 14 + i] = (aux >> i) & 1;
        bits[col * 14 + 7 + i] = (main >> i) & 1;
      }
    }
    for (uint16_t x = 0; x < 560; x += 4) {
      if (mono) {
        for (uint8_t i = 0; i < 4; i++)
          put(x + i, line, bits[x + i] ? white : black);
        continue;
      }
      // The first bit on screen is the low bit of the table's pattern,
      // and the result is a lores color with its bits rotated
      uint8_t nibble = bits[x] | (bits[x + 1] << 1) | (bits[x + 2] << 2) |
        (bits[x + 3] << 3);
      gspixel_t c = iiColor[unswizzle(nibble) & 0x0F];
      put2(x, line, c);
      put2(x + 2, line, c);
    }
  }
}

// Super hires is all in bank $E1 (pp. 91-98): 160 bytes of pixels a
// line from $2000, a scan-line control byte (SCB) a line from $9D00,
// and 16 palettes of 16 colors from $9E00. Each SCB picks the line's
// palette, 320 or 640 pixels, and fill mode.
void GSDisplay::drawSuperHires()
{
  const uint8_t *e1 = mmu->slowRam + BANK1;
  for (uint8_t line = 0; line < 200; line++) {
    uint8_t scb = e1[0x9D00 + line];
    const uint8_t *pal = e1 + 0x9E00 + (scb & 0x0F) * 32;
    const uint8_t *src = e1 + 0x2000 + line * 160;

    // A color is two bytes: green and blue in the first, red in the
    // low nibble of the second (Figure 4-20, p. 94)
    gspixel_t colors[16];
    for (uint8_t i = 0; i < 16; i++)
      colors[i] = pixel(rgb12(((pal[i * 2 + 1] & 0x0F) << 8) | pal[i * 2]));

    gspixel_t *out = &frame[GS_SHR_Y + line][GS_SHR_X];
    if (scb & 0x80) {
      // 640 mode: four pixels per byte, leftmost in the high bits. Each
      // pixel in a group of four picks from its own quarter of the
      // palette: $8-$B, $C-$F, $0-$3, then $4-$7 (Table 4-21, p. 96).
      for (uint8_t i = 0; i < 160; i++) {
#ifdef GS_SMALL_FRAME
        // pixel blending
        uint8_t b = src[i];
        *out++ = blend565(colors[8 + (b >> 6)], colors[12 + ((b >> 4) & 3)]);
        *out++ = blend565(colors[0 + ((b >> 2) & 3)], colors[4 + (b & 3)]);
#else
        for (uint8_t p = 0; p < 4; p++) {
          uint8_t v = (src[i] >> (6 - p * 2)) & 3;
          *out++ = colors[((p + 2) & 3) * 4 + v];
        }
#endif
      }
    } else {
      // 320 mode: two pixels per byte, high nibble first, each two of
      // ours. In fill mode color 0 repeats the pixel before it (p. 98);
      // the book says a line that starts with 0 is undefined, and we
      // use color 0 for that.
      bool fillMode = scb & 0x20;
      uint8_t last = 0;
      for (uint8_t i = 0; i < 160; i++) {
        for (uint8_t p = 0; p < 2; p++) {
          uint8_t v = p ? (src[i] & 0x0F) : (src[i] >> 4);
          if (fillMode && v == 0)
            v = last;
          last = v;
          *out++ = colors[v];
#ifndef GS_SMALL_FRAME
          *out++ = colors[v];
#endif
        }
      }
    }
  }
}
