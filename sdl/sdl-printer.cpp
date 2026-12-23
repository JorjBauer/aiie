#include "sdl-printer.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <zlib.h>   // deflate + crc32 for the PNG writer
#include "font.h"   // asciiToAppleGlyph() for the "roll full" prompt text

#define WINDOWNAME "printer  [wheel/arrows scroll · S save · C clear · G greenbar]"

// How much the roll grows each time it runs out of room: two pages, so a long
// print job reallocates rarely.
#define GROW_ROWS (PAGE_ROWS * 2)

// Memory guard. The roll is 1 byte/pixel, so a page is WIDTH*PAGE_ROWS = 1.5 MB;
// 100 pages ~ 152 MB. When the roll reaches MAX_PAGES the printer halts (pausing
// the VM) and asks to be saved/cleared. One extra page of slack is allocated so
// the line in flight when the cap is hit is never clipped.
#define MAX_PAGES  100
#define LIMIT_ROWS ((uint32_t)MAX_PAGES * PAGE_ROWS)
#define CAP_ROWS   ((uint32_t)(MAX_PAGES + 1) * PAGE_ROWS)

// Stamp one glyph from the built-in 8x8 font into the ARGB viewport at (px,py),
// magnified by `scale`. Used only to draw the halt prompt over the printout.
static void stampChar(uint32_t *buf, uint32_t vw, int px, int py, char c, uint32_t color, int scale)
{
  const unsigned char *g = asciiToAppleGlyph((unsigned char)c);
  for (int row = 0; row < 8; row++) {
    unsigned char bitsrow = g[row];
    for (int col = 0; col < 8; col++) {
      if (!(bitsrow & (1 << col)))
        continue;
      for (int sy = 0; sy < scale; sy++)
        for (int sx = 0; sx < scale; sx++) {
          int X = px + col * scale + sx, Y = py + row * scale + sy;
          if (X >= 0 && X < (int)vw && Y >= 0 && Y < HEIGHT)
            buf[(size_t)Y * vw + X] = color;
        }
    }
  }
}

static void stampText(uint32_t *buf, uint32_t vw, int px, int py, const char *s, uint32_t color, int scale)
{
  for (int x = px; *s; s++, x += 8 * scale)
    stampChar(buf, vw, x, py, *s, color, scale);
}

// --- fanfold greenbar paper ------------------------------------------------
// Geometry in printer dots: 120 dpi across, 144 dpi down.
// The bars are 1/2" tall and the sprocket holes are on 1/2" centers, so a hole
// sits beside the middle of every bar. A hole is 5/32" across.
#define BAR_ROWS   72                 // 1/2" at 144 dpi
// A text line at 6 lpi is 24 rows: 18 of dots, then a 6-row gap (rows 18..23).
// Bars start at the page top, so an edge every 72 rows would sit exactly on
// the top of every third line; pulling the bars up 4 rows puts each edge in
// the middle of a gap instead, floating between lines.
#define BAR_OFFSET 4
#define HOLE_RX    9                  // half of 5/32" at 120 dpi
#define HOLE_RY    11                 // half of 5/32" at 144 dpi
#define PAPER_WHITE 0xFFFCFCF8u       // plain paper, very slightly warm
#define PAPER_GREEN 0xFFCFE8CFu       // the green bar
#define PAPER_RULE  0xFFA8D0A8u       // the darker rule along a bar's edges
#define PERF_COLOR  0xFFB8BCB4u       // perforation dashes
#define HOLE_COLOR  0xFF6E7278u       // whatever is behind the paper
#define HOLE_RIM    0xFFB0B4B8u       // the punched edge of a hole

// Paint one viewport row of greenbar stock (no ink yet), vw pixels wide.
static void paintGreenbarRow(uint32_t *dst, uint32_t vw, uint32_t row)
{
  uint32_t pr = row % PAGE_ROWS;              // row within its page
  uint32_t br = pr + BAR_OFFSET;              // row within the shifted bars
  uint32_t inBar = br % BAR_ROWS;
  bool green = ((br / BAR_ROWS) & 1) == 0;    // first bar on a page is green
  uint32_t paper = green ? PAPER_GREEN : PAPER_WHITE;
  if (green && (inBar == 0 || inBar == BAR_ROWS - 1))
    paper = PAPER_RULE;                       // a rule top and bottom of each bar

  for (uint32_t x = 0; x < vw; x++)
    dst[x] = (x < MARGIN || x >= vw - MARGIN) ? PAPER_WHITE : paper;

  // Vertical perforations between the strips and the page: dashed.
  if ((pr & 8) == 0) {
    dst[MARGIN - 1] = PERF_COLOR;
    dst[vw - MARGIN] = PERF_COLOR;
  }
  // Horizontal perforation along the fold at the top of every page.
  if (pr == 0)
    for (uint32_t x = 0; x < vw; x++)
      if ((x & 4) == 0) dst[x] = PERF_COLOR;

  // Sprocket holes, centered in each strip beside the middle of the bar.
  int dy = (int)inBar - BAR_ROWS / 2;
  if (dy >= -HOLE_RY && dy <= HOLE_RY) {
    for (int dx = -HOLE_RX; dx <= HOLE_RX; dx++) {
      // ellipse test in dot space, since the dots are not square
      int d = dx * dx * HOLE_RY * HOLE_RY + dy * dy * HOLE_RX * HOLE_RX;
      int r = HOLE_RX * HOLE_RX * HOLE_RY * HOLE_RY;
      if (d > r) continue;
      uint32_t c = (d > (r * 3) / 4) ? HOLE_RIM : HOLE_COLOR;
      dst[MARGIN / 2 + dx] = c;
      dst[vw - MARGIN / 2 + dx] = c;
    }
  }
}

SDLPrinter::SDLPrinter()
{
  isDirty = false;
  halted = false;
  haltShown = false;
  saveToastFrames = 0;
  saveToastPages = 0;
  saveToastMsg[0] = 0;
  ypos = 0;
  contentRows = 0;
  hasColor = false;
  allocRows = 0;
  scrollY = 0;
  follow = true;
  greenbar = false;

  _bitmap = NULL;
  _viewPixels = (uint32_t *)malloc((size_t)VIEWMAX * HEIGHT * sizeof(uint32_t));

  window = NULL;
  renderer = NULL;
  texture = NULL;

  printerMutex = SDL_CreateMutex();
}

SDLPrinter::~SDLPrinter()
{
  if (_bitmap) free(_bitmap);
  if (_viewPixels) free(_viewPixels);
  if (texture) SDL_DestroyTexture(texture);
  SDL_DestroyMutex(printerMutex);
}

// Grow the roll so it can hold at least `need` rows. On out-of-memory we keep
// the existing buffer; drawing then clamps to allocRows rather than crashing.
void SDLPrinter::ensureRows(uint32_t need)
{
  if (need > CAP_ROWS)     // never grow past the hard memory cap
    need = CAP_ROWS;
  if (need <= allocRows)
    return;

  uint32_t newRows = allocRows ? allocRows : HEIGHT;
  while (newRows < need)
    newRows += GROW_ROWS;
  if (newRows > CAP_ROWS)
    newRows = CAP_ROWS;

  uint8_t *nb = (uint8_t *)realloc(_bitmap, (size_t)WIDTH * newRows);
  if (!nb)
    return;

  memset(nb + (size_t)WIDTH * allocRows, 0, (size_t)WIDTH * (newRows - allocRows));
  _bitmap = nb;
  allocRows = newRows;
}

static uint32_t inkOnPaper(uint8_t ink, uint32_t paper)
{
  if (ink & PhysicalPrinter::INK_BLACK)
    return 0xFF000000u;
  static const uint8_t filter[3][3] = {
    { 255, 230, 40 },    // yellow
    { 230, 40, 140 },    // magenta
    { 40, 160, 230 } };  // cyan
  uint32_t r = (paper >> 16) & 0xFF, g = (paper >> 8) & 0xFF, b = paper & 0xFF;
  for (int i = 0; i < 3; i++)
    if (ink & (PhysicalPrinter::INK_YELLOW << i)) {
      r = r * filter[i][0] / 255;
      g = g * filter[i][1] / 255;
      b = b * filter[i][2] / 255;
    }
  return 0xFF000000u | (r << 16) | (g << 8) | b;
}

// Compose one roll row for display or saving: the paper stock, then the ink
// on top. Plain paper is white edge to edge; greenbar adds the sprocket strips
// on either side of the printable area.
void SDLPrinter::renderRow(uint32_t row, uint32_t *dst)
{
  uint32_t vw = viewWidth();
  uint32_t x0 = greenbar ? MARGIN : 0;
  if (greenbar)
    paintGreenbarRow(dst, vw, row);
  else
    for (uint32_t x = 0; x < vw; x++)
      dst[x] = 0xFFFFFFFFu;

  if (row < contentRows && _bitmap) {
    const uint8_t *b = &_bitmap[(size_t)row * WIDTH];
    for (uint32_t x = 0; x < WIDTH; x++)
      if (b[x]) dst[x0 + x] = inkOnPaper(b[x], dst[x0 + x]);
  }
}

// Switch paper stock. The window and texture are sized to the stock, so both
// are rebuilt when the width changes. Only an existing window is marked for
// redraw: the window is created by the first print job, and prefs set the
// paper at startup, which must not open it on its own.
void SDLPrinter::setGreenbar(bool on)
{
  SDL_LockMutex(printerMutex);
  if (on != greenbar) {
    greenbar = on;
    if (window) {
      if (texture) SDL_DestroyTexture(texture);
      texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                  SDL_TEXTUREACCESS_STREAMING, (int)viewWidth(), HEIGHT);
      SDL_SetWindowSize(window, (int)viewWidth(), HEIGHT);
      isDirty = true;
    }
  }
  SDL_UnlockMutex(printerMutex);
}

void SDLPrinter::update()
{
  if (!isDirty)
    return;

  // If we can't get the lock, something else is mid-draw; try again next frame.
  if (SDL_TryLockMutex(printerMutex))
    return;

  isDirty = false; // set early in case there's a race

  if (!window) {
    window = SDL_CreateWindow(WINDOWNAME,
                              SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                              (int)viewWidth(), HEIGHT, SDL_WINDOW_SHOWN);
    renderer = SDL_CreateRenderer(window, -1, 0);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                SDL_TEXTUREACCESS_STREAMING, (int)viewWidth(), HEIGHT);
  }
  const uint32_t vw = viewWidth();

  // Keep the newest output in view unless the user has scrolled back.
  uint32_t maxScroll = (contentRows > HEIGHT) ? (contentRows - HEIGHT) : 0;
  if (follow)              scrollY = maxScroll;
  else if (scrollY > maxScroll) scrollY = maxScroll;

  // Build the viewport: black where a dot was printed, paper elsewhere
  // (including any blank roll below the last line printed).
  for (uint32_t y = 0; y < HEIGHT; y++)
    renderRow(scrollY + y, &_viewPixels[(size_t)y * vw]);

  // Scrollbar + page indicator, so a multi-page roll is obviously navigable and
  // page 1 doesn't just look "cleared" when the view follows to the newest page.
  uint32_t totalPages = (contentRows + PAGE_ROWS - 1) / PAGE_ROWS;
  if (totalPages < 1) totalPages = 1;
  if (contentRows > HEIGHT) {
    const int bxL = (int)vw - 11, bxR = (int)vw - 3;
    for (int y = 0; y < HEIGHT; y++)
      for (int x = bxL; x < bxR; x++)
        _viewPixels[(size_t)y * vw + x] = 0xFFD7DBE1u; // track
    int thumbH = (int)((uint64_t)HEIGHT * HEIGHT / contentRows);
    if (thumbH < 28) thumbH = 28;
    int thumbY = (int)((uint64_t)scrollY * (HEIGHT - thumbH) / (contentRows - HEIGHT));
    for (int y = thumbY; y < thumbY + thumbH && y < HEIGHT; y++)
      for (int x = bxL; x < bxR; x++)
        _viewPixels[(size_t)y * vw + x] = 0xFF8A909Cu; // thumb
  }
  {
    uint32_t curPage = (scrollY + HEIGHT / 2) / PAGE_ROWS + 1;
    if (curPage > totalPages) curPage = totalPages;
    char lbl[40];
    snprintf(lbl, sizeof(lbl), "PAGE %u/%u", (unsigned)curPage, (unsigned)totalPages);
    int lw = (int)strlen(lbl) * 8 + 10;
    for (int y = 4; y < 20; y++)
      for (int x = 4; x < 4 + lw && x < (int)vw; x++)
        _viewPixels[(size_t)y * vw + x] = 0xFF20252Fu; // label background
    stampText(_viewPixels, vw, 9, 6, lbl, 0xFFEDEFF2u, 1);
  }

  // Roll is full: draw the "save & clear" prompt over the printout. The VM is
  // frozen by the main loop while halted; S saves, C clears/resumes (both work
  // regardless of window focus while halted).
  if (halted) {
    if (!haltShown) { raiseWindow(); haltShown = true; }
    const int bw = 720, bh = 152, bx = ((int)vw - bw) / 2, by = (HEIGHT - bh) / 2;
    const uint32_t fill = 0xFF181C24u, edge = 0xFFE0A020u, white = 0xFFFFFFFFu, amber = 0xFFE8B04Au;
    for (int y = by - 3; y < by + bh + 3; y++)
      for (int x = bx - 3; x < bx + bw + 3; x++) {
        if (x < 0 || x >= (int)vw || y < 0 || y >= HEIGHT) continue;
        bool border = (y < by || y >= by + bh || x < bx || x >= bx + bw);
        _viewPixels[(size_t)y * vw + x] = border ? edge : fill;
      }
    char t[48];
    snprintf(t, sizeof(t), "PRINTER FULL  %d PAGES", MAX_PAGES);
    stampText(_viewPixels, vw, bx + 28, by + 22,  t, white, 2);
    stampText(_viewPixels, vw, bx + 28, by + 56,  "VM PAUSED", amber, 2);
    stampText(_viewPixels, vw, bx + 28, by + 92,  "S   SAVE PAGES AS PNG", white, 2);
    stampText(_viewPixels, vw, bx + 28, by + 120, "C   CLEAR AND RESUME", white, 2);
  }

  // Brief "saved" confirmation over the (now cleared) roll. Kept alive by forcing
  // isDirty so update() keeps running until the frame counter expires.
  if (saveToastFrames > 0) {
    const int bw = 560, bh = 104, bx = ((int)vw - bw) / 2, by = (HEIGHT - bh) / 2;
    const uint32_t fill = 0xFF15221Au, edge = 0xFF37B26Fu, white = 0xFFFFFFFFu, green = 0xFF6FD89Bu;
    for (int y = by - 3; y < by + bh + 3; y++)
      for (int x = bx - 3; x < bx + bw + 3; x++) {
        if (x < 0 || x >= (int)vw || y < 0 || y >= HEIGHT) continue;
        bool border = (y < by || y >= by + bh || x < bx || x >= bx + bw);
        _viewPixels[(size_t)y * vw + x] = border ? edge : fill;
      }
    char hd[48];
    snprintf(hd, sizeof(hd), "SAVED %u PAGE%s",
             (unsigned)saveToastPages, saveToastPages == 1 ? "" : "S");
    stampText(_viewPixels, vw, bx + 26, by + 26, hd, green, 2);
    stampText(_viewPixels, vw, bx + 26, by + 66, saveToastMsg, white, 1);
    saveToastFrames--;
    isDirty = true;   // keep redrawing until the confirmation expires
  }

  SDL_UpdateTexture(texture, NULL, _viewPixels, (int)vw * (int)sizeof(uint32_t));

  SDL_UnlockMutex(printerMutex);

  SDL_RenderClear(renderer);
  SDL_RenderCopy(renderer, texture, NULL, NULL);
  SDL_RenderPresent(renderer);
}

// Draw 'rows' rows of 960 dots onto the roll at the print head, each one
// 'tall' roll rows high
void SDLPrinter::drawRows(const uint8_t *rowOfBits, int rows, int tall, uint8_t ink)
{
  SDL_LockMutex(printerMutex);
  ensureRows(ypos + rows * tall);

  for (int yoff = 0; yoff < rows * tall; yoff++) {
    uint32_t row = ypos + yoff;
    if (row >= allocRows)
      break; // out of memory: stop rather than overrun
    // 960 pixels == 120 bytes -- FIXME
    for (int i = 0; i < (NATIVEWIDTH / 8); i++) {
      uint8_t bv = rowOfBits[(yoff / tall) * 120 + i];
      for (int xoff = 0; xoff < 8; xoff++) {
        // scale X from "actual FX80" coordinates to "real printer" coordinates
        uint16_t actualX = (uint16_t)(((float)(i * 8 + xoff) * (float)WIDTH) / (float)NATIVEWIDTH);
        uint8_t pixelColor = (bv & (1 << (7 - xoff))) ? ink : 0x00;
        // OR so we preserve pixels already drawn (scaling & overstrike).
        _bitmap[actualX + (size_t)row * WIDTH] |= pixelColor;
      }
    }
  }

  if (ink != INK_BLACK)
    hasColor = true;
  if (ypos + rows * tall > contentRows)
    contentRows = ypos + rows * tall;
  if (!halted && contentRows >= LIMIT_ROWS)
    halted = true;

  isDirty = true;
  SDL_UnlockMutex(printerMutex);
}

void SDLPrinter::addLine(uint8_t *rowOfBits)
{
  drawRows(rowOfBits, 9, 2, INK_BLACK);
}

void SDLPrinter::addLine144(uint8_t *rows18)
{
  drawRows(rows18, 18, 1, INK_BLACK);
}

void SDLPrinter::addLine144Ink(uint8_t *rows18, uint8_t ink)
{
  drawRows(rows18, 18, 1, ink);
}

void SDLPrinter::moveDownPixels(uint8_t p)
{
  moveDown144((uint16_t)p * 2);
}

void SDLPrinter::moveDown144(uint16_t n)
{
  SDL_LockMutex(printerMutex);
  // Advance down the roll. Form feeds simply move the head further, leaving the
  // blank gap between pages -- the roll grows instead of being cleared.
  ypos += n;
  ensureRows(ypos + 18);
  if (ypos > contentRows)
    contentRows = ypos;
  if (!halted && contentRows >= LIMIT_ROWS)
    halted = true;
  isDirty = true;
  SDL_UnlockMutex(printerMutex);
}

void SDLPrinter::moveUp144(uint16_t n)
{
  SDL_LockMutex(printerMutex);
  ypos = (ypos > n) ? ypos - n : 0;
  isDirty = true;
  SDL_UnlockMutex(printerMutex);
}

void SDLPrinter::clear()
{
  SDL_LockMutex(printerMutex);
  if (_bitmap && allocRows)
    memset(_bitmap, 0, (size_t)WIDTH * allocRows);
  hasColor = false;
  ypos = 0;
  contentRows = 0;
  scrollY = 0;
  follow = true;
  halted = false;   // roll emptied: the VM can run again
  haltShown = false;
  isDirty = true;
  SDL_UnlockMutex(printerMutex);
}

void SDLPrinter::scrollByRows(int deltaRows)
{
  SDL_LockMutex(printerMutex);
  uint32_t maxScroll = (contentRows > HEIGHT) ? (contentRows - HEIGHT) : 0;
  long ns = (long)scrollY + deltaRows;
  if (ns < 0) ns = 0;
  if ((uint32_t)ns > maxScroll) ns = maxScroll;
  scrollY = (uint32_t)ns;
  // Resume auto-follow once the user scrolls back to the bottom.
  follow = (scrollY >= maxScroll);
  isDirty = true;
  SDL_UnlockMutex(printerMutex);
}

uint32_t SDLPrinter::windowID()
{
  return window ? SDL_GetWindowID(window) : 0;
}

bool SDLPrinter::isFocused()
{
  return window && SDL_GetKeyboardFocus() == window;
}

void SDLPrinter::raiseWindow()
{
  if (window)
    SDL_RaiseWindow(window);
}

// Take keyboard focus explicitly. macOS doesn't reliably make a secondary window
// of an already-active app the key window on a click, so SDL_GetKeyboardFocus()
// keeps pointing at the main window; SDL_SetWindowInputFocus forces it over.
void SDLPrinter::focusWindow()
{
  if (window) {
    SDL_RaiseWindow(window);
    SDL_SetWindowInputFocus(window);
  }
}

// --- minimal PNG writer (8-bit grayscale, zlib-deflated) --------------------
static void pngPut32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static void pngChunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
  uint8_t h[8];
  pngPut32(h, len); memcpy(h + 4, type, 4);
  fwrite(h, 1, 8, f);
  if (len) fwrite(data, 1, len, f);
  uLong crc = crc32(crc32(0, Z_NULL, 0), (const Bytef *)type, 4);
  if (len) crc = crc32(crc, (const Bytef *)data, len);
  uint8_t c[4]; pngPut32(c, (uint32_t)crc);
  fwrite(c, 1, 4, f);
}

// Write one page image: `nrows` rows of the roll starting at `startRow`. Plain
// paper is an 8-bit grayscale PNG; greenbar is 8-bit RGB with the sprocket
// strips included, so the file looks like the window. Rows past the printed
// content (the tail of the last page) are blank paper, so every page comes out
// a full, uniform sheet.
void SDLPrinter::writePngPage(const char *path, uint32_t startRow, uint32_t nrows)
{
  const uint32_t vw = viewWidth();
  const bool rgb = greenbar || hasColor;
  const int bpp = rgb ? 3 : 1;
  const size_t stride = (size_t)vw * bpp + 1;   // filter byte + row
  const size_t rawLen = stride * nrows;
  uint8_t *raw = (uint8_t *)malloc(rawLen);
  uint32_t *line = (uint32_t *)malloc((size_t)vw * sizeof(uint32_t));
  if (!raw || !line) { free(raw); free(line); printf("PNG: out of memory\n"); return; }

  SDL_LockMutex(printerMutex);
  for (uint32_t y = 0; y < nrows; y++) {
    uint8_t *r = raw + (size_t)y * stride;
    r[0] = 0; // filter: none
    renderRow(startRow + y, line);
    if (rgb) {
      for (uint32_t x = 0; x < vw; x++) {
        r[1 + x * 3] = (uint8_t)(line[x] >> 16);
        r[2 + x * 3] = (uint8_t)(line[x] >> 8);
        r[3 + x * 3] = (uint8_t)line[x];
      }
    } else {
      for (uint32_t x = 0; x < vw; x++)
        r[1 + x] = (uint8_t)line[x];   // black dot (0x00) vs white paper (0xFF)
    }
  }
  SDL_UnlockMutex(printerMutex);   // the rest touches only our private copy
  free(line);

  uLongf compLen = compressBound(rawLen);
  uint8_t *comp = (uint8_t *)malloc(compLen);
  if (!comp) { free(raw); printf("PNG: out of memory\n"); return; }
  if (compress(comp, &compLen, raw, rawLen) != Z_OK) {
    free(raw); free(comp); printf("PNG: compression failed\n"); return;
  }
  free(raw);

  FILE *f = fopen(path, "wb");
  if (!f) { free(comp); perror(path); return; }
  static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
  fwrite(sig, 1, 8, f);
  uint8_t ihdr[13];
  pngPut32(ihdr + 0, vw);
  pngPut32(ihdr + 4, nrows);
  ihdr[8] = 8;  // bit depth
  ihdr[9] = rgb ? 2 : 0;  // color type: RGB for greenbar or color ink, grayscale for plain
  ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0; // deflate / filter / no interlace
  pngChunk(f, "IHDR", ihdr, 13);
  pngChunk(f, "IDAT", comp, (uint32_t)compLen);
  pngChunk(f, "IEND", NULL, 0);
  fclose(f);
  free(comp);
}

static bool pngExists(uint32_t n)
{
  char path[255];
  snprintf(path, sizeof(path), "page-%u.png", n);
  FILE *f = fopen(path, "rb");
  if (f) { fclose(f); return true; }
  return false;
}

// Lowest base such that page-{base}.png .. page-{base+count-1}.png are all free,
// so a save never clobbers earlier output and the numbering keeps growing on disk.
static uint32_t nextFreeBase(uint32_t count)
{
  for (uint32_t base = 0; ; base++) {
    uint32_t i = 0;
    while (i < count && !pngExists(base + i)) i++;
    if (i == count) return base;   // whole block is free
    base += i;                     // jump past the clash (loop's base++ steps once more)
  }
}

// Save the roll as discrete, page-sized PNGs (one file per PAGE_ROWS-tall page)
// into the next free page-N.png slots, so re-saving never overwrites earlier
// output. A printout is mostly white paper, so each deflated grayscale page is tiny.
void SDLPrinter::savePng()
{
  uint32_t pages = (contentRows + PAGE_ROWS - 1) / PAGE_ROWS;
  if (pages < 1) pages = 1;   // always emit at least one (possibly blank) page

  uint32_t base = nextFreeBase(pages);
  char path[255];
  for (uint32_t p = 0; p < pages; p++) {
    snprintf(path, sizeof(path), "page-%u.png", base + p);
    writePngPage(path, p * PAGE_ROWS, PAGE_ROWS);
  }
  printf("Saved printer roll: %u page%s (page-%u.png .. page-%u.png)\n",
         pages, pages == 1 ? "" : "s", base, base + pages - 1);

  // Show an on-screen "saved" confirmation, then clear the roll so the next job
  // starts on fresh paper. clear() leaves these toast fields alone so the
  // confirmation survives into the now-blank display.
  saveToastPages = pages;
  if (pages == 1)
    snprintf(saveToastMsg, sizeof(saveToastMsg), "page-%u.png", base);
  else
    snprintf(saveToastMsg, sizeof(saveToastMsg), "page-%u.png .. page-%u.png",
             base, base + pages - 1);
  saveToastFrames = 90;   // about 3 seconds at the display refresh
  clear();
}
