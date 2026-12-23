#include <string.h>
#include <stdint.h>

#include "imagewriter.h"
#include "physicalprinter.h"
#include "globals.h"

#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#define FLASHMEM
#endif

#include "iw-font.h"
#include "iw-corr-font.h"
#include "iw-nlq-font.h"

// Characters per inch (the proportional pitches are spaced like pica
// and elite), and graphics dots per inch, for each pitch (Table 8-2)
static const float pitchCpi[8] = { 9, 10, 12, 13.4f, 15, 17, 10, 12 };
static const float pitchDpi[8] = { 72, 80, 96, 107, 120, 136, 144, 160 };

FLASHMEM ImageWriter::ImageWriter()
{
  Reset();
}

FLASHMEM ImageWriter::~ImageWriter()
{
}

// The power-on defaults (Table A-1), with the DIP switches in the
//factory default positions: American characters, 11" pages, pica,
//and no line feed after a carriage return
FLASHMEM void ImageWriter::Reset()
{
  pagePos144 = 0;
  softReset();
  autoLFAfterCR = false;
  lfWhenFull = false;
  include8thBit = false;
  language = 0;   // Default: American
  eraseCustom(8);   // custom characters are lost at power off
  pageLength144 = 11 * 144;
  pitch = P_Pica;
  idString = NULL;
}

// ESC c (Table A-2): most things reset, but not the top of form or
// the page length, and the DIP switches still decide the pitch
FLASHMEM void ImageWriter::softReset()
{
  escapeMode = false;
  escapeModeActive = 0;
  digitsLeft = 0;
  number = 0;
  dataLeft = 0;
  paramCount = 0;
  tabClearing = false;

  pitch = P_Pica;
  quality = Q_Draft;   // FIXME: and the Print Quality button's setting
  carriageDot = 0;
  carriageFrac = 0;
  leftMarginDot = 0;
  lineSpacing144 = 24;   // 6 lines to the inch
  boldMode = false;
  underlineMode = false;
  doubleWidth = false;
  scriptMode = 0;
  halfHeight = false;
  mouseTextLow = false;
  inkMask = PhysicalPrinter::INK_BLACK;
  reverseFeed = false;
  customMode = 0;   // the custom characters stay loaded
  customState = 0;
  propExtraDots = 0;
  crBeforeLF = true;
  numTabStops = 0;
  clearLine();
}

FLASHMEM int ImageWriter::send()
{
  if (!idString || !*idString)
    return -1;
  return (uint8_t)*idString++;
}

FLASHMEM void ImageWriter::input(uint8_t c)
{
  // Graphics data is all 8 bits (bit 7 is the bottom dot) no matter
  // what the 8th-bit setting says about characters
  if (dataLeft > 0) {
    dataByte(c);
    return;
  }

  // Characters and commands ignore the 8th bit unless switch B-6 says
  // otherwise. Applesoft sets it on everything it prints, so CHR$(27)
  // arrives as $9B...
  uint8_t c7 = c & 0x7F;

  if (escapeMode) {
    escapeMode = false;
    handleEscape(c7);
    return;
  }

  if (escapeModeActive) {
    // ESC D and ESC Z's switch bytes are raw bit patterns, and so are
    // the custom characters ESC I loads
    handleActiveEscapeMode((escapeModeActive == 'D' || escapeModeActive == 'Z' ||
                            escapeModeActive == 'I') ? c : c7);
    return;
  }

  if (!include8thBit)
    c = c7;

  switch (c) {
  case 0x1B:
    escapeMode = true;
    return;
  case 8: {   // backspace one character
    uint16_t w = (uint16_t)(cellWidth() + 0.5f);
    carriageDot = (carriageDot >= leftMarginDot + w) ? carriageDot - w : leftMarginDot;
    carriageFrac = 0;
    return;
  }
  case 9: {   // the next tab stop
    for (uint8_t i = 0; i < numTabStops; i++) {
      if (tabStops[i] > carriageDot) {
        carriageDot = tabStops[i];
        return;
      }
    }
    return;
  }
  case 10:
    if (crBeforeLF) {
      carriageDot = leftMarginDot;
      carriageFrac = 0;
    }
    lineFeed();
    return;
  case 12:
    if (crBeforeLF)
      carriageDot = leftMarginDot;
    formFeed();
    return;
  case 13:
    carriageReturn();
    return;
  case 14:   // SO: double width
    doubleWidth = true;
    return;
  case 15:   // SI: double width off
    doubleWidth = false;
    return;
  case 17:   // DC1 and DC3: select and deselect, which we don't need
  case 19:
    return;
  case 24:   // CAN: erase the line from the print buffer
    clearLine();
    carriageDot = leftMarginDot;
    return;
  case 31:   // US n: feed 1 to 15 lines ('1' to '?')
    escapeModeActive = 31;
    return;
  }
  if (c < 32 || c == 127)
    return;   // the rest of the control characters do nothing

  printByte(c);
}

FLASHMEM void ImageWriter::printByte(uint8_t c)
{
  Glyph g;
  if (customMode && customGlyph(c, &g)) {
    printGlyph(g);
    return;
  }
  addCharacter(printable(c));
}

// $20 to $7E; $C0 to $DF for MouseText
FLASHMEM uint8_t ImageWriter::printable(uint8_t c)
{
  uint8_t lo = c & 0x7F;
  if (lo >= 0x40 && lo <= 0x5F && ((c & 0x80) || mouseTextLow))
    return 0xC0 | (lo & 0x1F);
  return lo;
}

// font table lookup. ASCII from 0, then MouseText, then the languages' 
// ten replacements (Tables C-3, C-6, and C-8)
FLASHMEM uint16_t ImageWriter::glyphIndex(uint8_t c, uint16_t mouseText, uint16_t lang)
{
  if (c >= 0xC0)
    return mouseText + (c & 0x1F);
  if (language) {
    static const char special[] = "#@[\\]`{|}~";
    for (uint8_t i = 0; i < 10; i++)
      if (special[i] == c)
        return lang + (language - 1) * 10 + i;
  }
  return c - 0x20;
}

// What font does a character print in? The Draft font doesn't do bold, 
// double width, half height, superscripts and subscripts, or
// proportional pitch; NLQ doesn't do half height, the scripts, or
// custom characters. The printer uses the correspondence font for those
// (Table 4-1 and the sections after it). From ESC ' or ESC * to ESC $,
// even a key with no custom character prints in correspondence (chapter 7).
FLASHMEM uint8_t ImageWriter::font()
{
  if (halfHeight || scriptMode || customMode)
    return Q_Correspondence;
  if (quality == Q_Draft && (boldMode || doubleWidth ||
                             pitch == P_PropPica || pitch == P_PropElite))
    return Q_Correspondence;
  return quality;
}

FLASHMEM void ImageWriter::selectGlyph(uint8_t c, Glyph *g)
{
  float scale = doubleWidth ? 2.0f : 1.0f;
  bool prop = (pitch == P_PropPica || pitch == P_PropElite);
  bool nlq;
  g->font = font();
  nlq = (g->font == Q_NLQ);
  g->rows = nlq ? 18 : 9;
  if (g->font == Q_Draft) {
    // 12 half-dot columns (the 12th is always empty), 120 per inch at pica
    g->bits = &IwDraftFont[glyphIndex(c, IW_DRAFT_MOUSETEXT, IW_DRAFT_LANG) * IW_GLYPH_BYTES];
    g->rowBytes = 2;
    g->columns = 11;
    g->columnWidth = 10.0f / pitchCpi[pitch];
    g->advance = 120.0f / pitchCpi[pitch];
  } else if (prop && c < 0xC0) {
    // Columns are 144 or 160 per inch and NLQ is the same
    uint16_t i = glyphIndex(c, 0, IW_PROP_LANG);
    g->bits = nlq ? &IwNlqPropFont[i * IW_NLQ_PROP_GLYPH_BYTES] : &IwPropFont[i * IW_PROP_GLYPH_BYTES];
    g->rowBytes = 3;
    g->columns = IwPropWidth[i];
    g->columnWidth = columnWidthOfSelectedPitch();
    g->advance = (g->columns + propExtraDots) * g->columnWidth;
  } else {
    // 8 columns at the pitch's DPI, or NLQ's 16. There's no proportional 
    // MouseText, so I'm guessing it prints fixed width? at pica for
    // ESC p and elite for ESC P
    Pitch p = prop ? (pitch == P_PropPica ? P_Pica : P_Elite) : pitch;
    if (nlq) {
      g->bits = &IwNlqFont[glyphIndex(c, IW_NLQ_MOUSETEXT, IW_NLQ_LANG) * IW_NLQ_GLYPH_BYTES];
      g->rowBytes = 2;
      g->columns = 16;
      g->columnWidth = 60.0f / pitchDpi[p];
    } else {
      g->bits = &IwCorrFont[glyphIndex(c, IW_CORR_MOUSETEXT, IW_CORR_LANG) * IW_CORR_GLYPH_BYTES];
      g->rowBytes = 1;
      g->columns = 8;
      g->columnWidth = 120.0f / pitchDpi[p];
    }
    g->advance = 120.0f / pitchCpi[p];
  }
  g->columnWidth *= scale;
  g->advance *= scale;
}

// The command after ESC
FLASHMEM void ImageWriter::handleEscape(uint8_t c)
{
  switch (c) {
  // Pitch (Table A-10)
  case 'n': pitch = P_Extended; return;
  case 'N': pitch = P_Pica; return;
  case 'E': pitch = P_Elite; return;
  case 'e': pitch = P_Semicondensed; return;
  case 'q': pitch = P_Condensed; return;
  case 'Q': pitch = P_Ultracondensed; return;
  case 'p': pitch = P_PropPica; return;
  case 'P': pitch = P_PropElite; return;

  // Character attributes (Table A-12)
  case 'X': underlineMode = true; return;
  case 'Y': underlineMode = false; return;
  case '!': boldMode = true; return;
  case '"': boldMode = false; return;
  case 'x': scriptMode = 1; return;
  case 'y': scriptMode = 2; return;
  case 'z': scriptMode = 0; return;
  case 'w': halfHeight = true; return;
  case 'W': halfHeight = false; return;

  // Line spacing (Table A-15)
  case 'A': lineSpacing144 = 24; return;
  case 'B': lineSpacing144 = 18; return;
  case 'v': pagePos144 = 0; return;   // here is the top of form
  case 'f':   // line feeds go forward (the default)
    reverseFeed = false;
    return;
  case 'r':   // reverse line feed
    reverseFeed = true;
    return;

  // Things we don't model, but whose commands are this one byte
  case '<': case '>':   // bidirectional or not
  case 'O': case 'o':   // the paper-out sensor
    return;

  // Custom characters (chapter 7): ESC - and ESC + clear them and set
  // the widest a character can be; ESC ' and ESC * print them, and ESC $
  // resets to the standard characters
  case '-':
    eraseCustom(8);
    return;
  case '+':
    eraseCustom(16);
    return;
  case '\'':
    customMode = 1;
    mouseTextLow = false;
    return;
  case '*':
    customMode = 2;
    mouseTextLow = false;
    return;

  case '0':   // clear all the tab stops
    numTabStops = 0;
    return;
  case '1': case '2': case '3': case '4': case '5': case '6': {
    // insert 1 to 6 dot spaces (in the pitch's dots)
    carriageDot += (uint16_t)((c - '0') * columnWidthOfSelectedPitch() + 0.5f);
    if (carriageDot > IW_MAXWIDTH)
      carriageDot = IW_MAXWIDTH;
    return;
  }

  case 'm':   // the same as ESC a 0 and ESC a 2 (Table 4-1)
    quality = Q_Correspondence;
    return;
  case 'M':
    quality = Q_NLQ;
    return;

  case '&':   // MouseText at $40 to $5F
    mouseTextLow = true;
    customMode = 0;
    return;
  case '$':   // back to ASCII
    mouseTextLow = false;
    customMode = 0;
    return;

  case 'c':
    softReset();
    return;
  case '?':               // send the ID: an ImageWriter with a 10" carriage
    idString = "IW10C";   // and a color ribbon (chapter 6)
    return;

  // The commands with parameters: how many ASCII digits follow (or other
  // bytes, handled in handleActiveEscapeMode())
  case 'T': digitsLeft = 2; break;   // line spacing in 144ths
  case 'L': digitsLeft = 3; break;   // left margin, in columns
  case 'H': digitsLeft = 4; break;   // page length in 144ths
  case 'F': digitsLeft = 4; break;   // print head to a dot column
  case 'u': digitsLeft = 3; break;   // one more tab stop
  case 'G': case 'S': digitsLeft = 4; break;   // graphics: nnnn bytes
  case 'g': digitsLeft = 3; break;   // graphics: nnn x 8 bytes
  case 'V': digitsLeft = 4; break;   // nnnn copies of a dot column
  case 'R': digitsLeft = 3; break;   // nnn copies of a character
  case 'K': case 'a': case 'l': case 's': digitsLeft = 0; break;   // one byte
  case 'D': case 'Z': digitsLeft = 0; paramCount = 0; break;      // two bytes
  case '(': case ')':   // tab stops: nnn,nnn,...,nnn.
    tabClearing = (c == ')');
    digitsLeft = 0;
    break;
  case 'I':   // load custom characters, up to a CTRL-D
    customState = 0;
    break;
  default:
    return;
  }
  escapeModeActive = c;
  number = 0;
}

FLASHMEM void ImageWriter::handleActiveEscapeMode(uint8_t c)
{
  uint8_t cmd = escapeModeActive;

  if (digitsLeft) {
    if (c >= '0' && c <= '9')
      number = number * 10 + (c - '0');
    if (--digitsLeft)
      return;
    // The last digit: now the command
    switch (cmd) {
    case 'T':
      if (number)
        lineSpacing144 = number;
      break;
    case 'L':
      leftMarginDot = (uint16_t)(number * cellWidth() + 0.5f);
      if (leftMarginDot >= IW_MAXWIDTH)
        leftMarginDot = IW_MAXWIDTH - 1;
      if (carriageDot < leftMarginDot)
        carriageDot = leftMarginDot;
      break;
    case 'H':
      if (number)
        pageLength144 = number;
      break;
    case 'F':
      carriageDot = leftMarginDot + (uint16_t)(number * columnWidthOfSelectedPitch() + 0.5f);
      if (carriageDot > IW_MAXWIDTH)
        carriageDot = IW_MAXWIDTH;
      break;
    case 'u':
      if (numTabStops < 32)
        tabStops[numTabStops++] = (uint16_t)(number * cellWidth() + 0.5f);
      break;
    case 'G': case 'S':
      dataLeft = number;
      if (!dataLeft)
        finishEscape();
      return;
    case 'g':
      dataLeft = (int32_t)number * 8;
      if (!dataLeft)
        finishEscape();
      return;
    case 'V': case 'R':
      dataLeft = 1;   // the one byte to repeat
      return;
    }
    finishEscape();
    return;
  }

  switch (cmd) {
  case 31:   // US: '1' to '?' is 1 to 15 lines
    if (c >= '1' && c <= '?')
      for (uint8_t i = 0; i < c - '0'; i++)
        lineFeed();
    break;
  case 'K': {   // the ribbon color (Table 8-6): orange, green, and
                // purple are two colors printed on top of each other
    static const uint8_t inks[7] = {
      PhysicalPrinter::INK_BLACK, PhysicalPrinter::INK_YELLOW,
      PhysicalPrinter::INK_MAGENTA, PhysicalPrinter::INK_CYAN,
      PhysicalPrinter::INK_YELLOW | PhysicalPrinter::INK_MAGENTA,
      PhysicalPrinter::INK_YELLOW | PhysicalPrinter::INK_CYAN,
      PhysicalPrinter::INK_MAGENTA | PhysicalPrinter::INK_CYAN };
    if (c >= '0' && c <= '6')
      inkMask = inks[c - '0'];
    break;
  }
  case 'a':   // 0 correspondence, 1 draft, 2 NLQ
    if (c >= '0' && c <= '2')
      quality = c - '0';
    break;
  case 'l':
    crBeforeLF = (c == '0');
    break;
  case 's':   // extra dots between proportional characters
    if (c >= '0' && c <= '9')
      propExtraDots = c - '0';
    break;
  case 'D': case 'Z':
    paramBytes[paramCount++] = c;
    if (paramCount < 2)
      return;
    setSwitches(paramBytes[0], paramBytes[1], cmd == 'D');
    break;
  case '(': case ')':
    // Three-digit columns separated by commas, ending with a period
    if (c >= '0' && c <= '9') {
      number = number * 10 + (c - '0');
      return;
    }
    if (c == ',' || c == '.') {
      uint16_t at = (uint16_t)(number * cellWidth() + 0.5f);
      if (!tabClearing && numTabStops < 32) {
        tabStops[numTabStops++] = at;
      } else if (tabClearing) {
        for (uint8_t i = 0; i < numTabStops; i++) {
          if (tabStops[i] == at) {
            tabStops[i] = tabStops[--numTabStops];
            break;
          }
        }
      }
      number = 0;
      if (c == ',')
        return;
      // The stops have to be in order for the tab key
      for (uint8_t i = 1; i < numTabStops; i++)
        for (uint8_t j = i; j > 0 && tabStops[j] < tabStops[j - 1]; j--) {
          uint16_t t = tabStops[j];
          tabStops[j] = tabStops[j - 1];
          tabStops[j - 1] = t;
        }
    }
    break;
  case 'I':
    customByte(c);
    if (escapeModeActive)
      return;
    break;
  }
  finishEscape();
}

// A byte after the digits of ESC G, S, g, V, or R
FLASHMEM void ImageWriter::dataByte(uint8_t c)
{
  switch (escapeModeActive) {
  case 'V':   // nnnn copies of this dot column
    for (uint16_t i = 0; i < number; i++)
      graphicsColumn(c);
    dataLeft = 0;
    break;
  case 'R':   // nnn copies of this character
    for (uint16_t i = 0; i < number; i++)
      printByte(include8thBit ? c : (c & 0x7F));
    dataLeft = 0;
    break;
  default:
    graphicsColumn(c);
    dataLeft--;
    break;
  }
  if (dataLeft == 0)
    finishEscape();
}

FLASHMEM void ImageWriter::finishEscape()
{
  escapeModeActive = 0;
  digitsLeft = 0;
  dataLeft = 0;
  number = 0;
}

// The software switches (Tables A-4 and A-5): bit n-1 of a is switch A-n,
// and of b is B-n. ESC D closes the ones set; ESC Z opens them.
FLASHMEM void ImageWriter::setSwitches(uint8_t a, uint8_t b, bool closed)
{
  if (a & 0x80) autoLFAfterCR = closed;   // A-8: closed adds a line feed
  if (a & 0x20) lfWhenFull = closed;      // A-6: closed adds a line feed
  if (b & 0x20) include8thBit = !closed;  // B-6: closed is 7 bits
  // A-1 to A-3: the language (Table 4-3), closed switches are 1s
  if (closed)
    language |= a & 7;
  else
    language &= ~a & 7;
  // FIXME: slashed zeros (B-1), perforation skip (B-3), and "only CR
  // prints" (A-7)
}

FLASHMEM void ImageWriter::carriageReturn()
{
  carriageDot = leftMarginDot;
  carriageFrac = 0;
  if (autoLFAfterCR)
    lineFeed();
}

FLASHMEM void ImageWriter::lineFeed()
{
  emitLine();
  clearLine();
  if (!reverseFeed) {
    feed(lineSpacing144);
    return;
  }
  // ESC r: reverse linefeed (Table 5-11)
  if (g_printer)
    g_printer->moveUp144(lineSpacing144);
  pagePos144 = (uint16_t)((pagePos144 + pageLength144 - lineSpacing144 % pageLength144) % pageLength144);
}

FLASHMEM void ImageWriter::formFeed()
{
  emitLine();
  clearLine();
  if (pagePos144)
    feed(pageLength144 - pagePos144);
}

FLASHMEM void ImageWriter::feed(uint16_t n144)
{
  if (g_printer)
    g_printer->moveDown144(n144);
  pagePos144 = (uint16_t)((pagePos144 + n144) % pageLength144);
}

FLASHMEM void ImageWriter::clearLine()
{
  memset(rowOfBits, 0, sizeof(rowOfBits));
}

FLASHMEM void ImageWriter::emitLine()
{
  if (!g_printer)
    return;
  if (g_printer->printsColor()) {
    for (uint8_t i = 0; i < 4; i++) {
      bool any = false;
      for (uint16_t j = 0; j < sizeof(rowOfBits[i]) && !any; j++)
        any = rowOfBits[i][j];
      if (any || i == 0)
        g_printer->addLine144Ink(rowOfBits[i], 1 << i);
    }
    return;
  }
  for (uint8_t i = 1; i < 4; i++)
    for (uint16_t j = 0; j < sizeof(rowOfBits[i]); j++)
      rowOfBits[0][j] |= rowOfBits[i][j];
  g_printer->addLine144(rowOfBits[0]);
}

// One dot: 'width' of our columns starting at x, on row 'row' (in
// 1/144")
FLASHMEM void ImageWriter::plotDot(uint16_t x, uint8_t row, uint8_t width)
{
  if (row >= 18)
    return;
  for (uint8_t d = 0; d < width; d++) {
    uint16_t px = x + d;
    if (px >= IW_MAXWIDTH)
      return;
    for (uint8_t i = 0; i < 4; i++)
      if (inkMask & (1 << i))
        rowOfBits[i][px / 8 + (IW_MAXWIDTH/8) * row] |= (1 << (7 - (px % 8)));
  }
}

// A wire is 1/72" tall, so it covers two of our 1/144" rows
FLASHMEM void ImageWriter::plotWire(uint16_t x, uint8_t wire, uint8_t width)
{
  plotDot(x, wire * 2, width);
  plotDot(x, wire * 2 + 1, width);
}

// A column of the pitch (ESC L margins, tab stops, and backspace), in
// our dots. The proportional pitches use pica's and elite's columns.
FLASHMEM float ImageWriter::cellWidth()
{
  return 120.0f / pitchCpi[pitch] * (doubleWidth ? 2.0f : 1.0f);
}

FLASHMEM float ImageWriter::columnWidthOfSelectedPitch()
{
  return 120.0f / pitchDpi[pitch];
}

// Move the carriage right, keeping the fraction of a dot, so a line of
// 72 dpi graphics columns or proportional characters comes out the
// right length
FLASHMEM void ImageWriter::moveCarriage(float dots)
{
  carriageFrac += dots;
  uint16_t step = (uint16_t)carriageFrac;
  carriageFrac -= step;
  carriageDot = (carriageDot + step > IW_MAXWIDTH) ? IW_MAXWIDTH : carriageDot + step;
}

FLASHMEM void ImageWriter::addCharacter(uint8_t c)
{
  // With the high bit set, $80 to $9F and $FF come here as control
  // codes (and ESC R might repeat).
  if (c < 0x20 || c == 0x7F)
    return;

  Glyph g;
  selectGlyph(c, &g);
  printGlyph(g);
}

FLASHMEM void ImageWriter::printGlyph(const Glyph &g)
{
  // A full line: the printer returns to the left margin, and with
  // switch A-6 closed, feeds a line
  if (carriageDot + carriageFrac + g.advance > IW_MAXWIDTH + 0.01f) {
    if (lfWhenFull)
      lineFeed();
    carriageDot = leftMarginDot;
    carriageFrac = 0;
  }

  // A pin makes the same size dot at every pitch. About 1/72", or 2
  // of our dots. At the narrow pitches the dots overlap.  In double
  // width each dot prints twice, a column apart.
  uint8_t dotW;
  if (g.font == Q_Draft)
    dotW = (g.columnWidth * 2.0f > 2.0f) ? (uint8_t)(g.columnWidth * 2.0f + 0.99f) : 2;
  else
    dotW = doubleWidth ? (uint8_t)(g.columnWidth / 2.0f + 0.99f) + 2 : 2;

  // Half height, superscripts, and subscripts print the font's 9 rows
  // 1/144" apart, in two passes. Superscripts use wires 1 to 5 and
  // subscripts 5 to 9. The manual says half height uses wires 4 to 7: we
  // put the 7 rows above the descenders there, so the last descender row
  // lands on wire 8. A wire's dot is 1/72" tall, so on paper the rows
  // overlap; we print each one 1/144" tall so the letters stay legible.
  // (NLQ's 18 rows are already 1/144" apart and print the same way.)
  bool fine = scriptMode || halfHeight || g.rows == 18;
  uint8_t top144 = (g.rows == 18 || scriptMode == 1) ? 0 : (scriptMode == 2) ? 8 : 6;

  float x0 = carriageDot + carriageFrac;
  for (uint8_t fontRow = 0; fontRow < g.rows; fontRow++) {
    const uint8_t *r = &g.bits[fontRow * g.rowBytes];
    uint32_t rowData = r[0] << 16;
    if (g.rowBytes > 1) rowData |= r[1] << 8;
    if (g.rowBytes > 2) rowData |= r[2];
    for (uint8_t col = 0; col < g.columns; col++) {
      if (!(rowData & (0x800000UL >> col)))
        continue;
      uint16_t dotX = (uint16_t)(x0 + g.columnWidth * col + 0.5f);
      for (uint8_t b = 0; b <= (boldMode ? 1 : 0); b++) {   // bold prints it again a little to the right
        if (fine)
          plotDot(dotX + b, top144 + fontRow, dotW);
        else
          plotWire(dotX + b, fontRow, dotW);
      }
    }
  }

  // The ImageWriter underlines with the bottom wire (wire 7 for half
  // height, unless it's a superscript or subscript)
  if (underlineMode) {
    uint8_t row = (halfHeight && !scriptMode) ? 6 : 8;
    uint16_t end = (uint16_t)(x0 + g.advance + 0.5f);
    for (uint16_t d = carriageDot; d < end; d++)
      plotWire(d, row, 1);
  }

  moveCarriage(g.advance);
}

// One column of graphics: bit 0 is the top wire and bit 7 the bottom
// (chapter 8), at the pitch's dots per inch
FLASHMEM void ImageWriter::graphicsColumn(uint8_t bits)
{
  float cw = columnWidthOfSelectedPitch();
  uint8_t copies = doubleWidth ? 2 : 1;
  for (uint8_t n = 0; n < copies; n++) {
    if (carriageDot >= IW_MAXWIDTH)
      return;
    uint8_t w = (uint8_t)(cw + 0.5f);
    if (w < 1)
      w = 1;
    for (uint8_t row = 0; row < 8; row++) {
      if (bits & (1 << row)) {
        plotWire(carriageDot, row, w);
        if (boldMode)
          plotWire(carriageDot + 1, row, w);
      }
    }
    moveCarriage(cw);
  }
}

// ESC - or ESC +: erase the custom characters, and set the max width
// (8 or 16 columns)
FLASHMEM void ImageWriter::eraseCustom(uint8_t maxWidth)
{
  customMax = maxWidth;
  memset(customWidth, 0, sizeof(customWidth));
}

// The slot for a custom character's key, or -1: $20 to $7E, and $A0 to
// $EF. The characters are 8 columns at most.
FLASHMEM int16_t ImageWriter::customSlot(uint8_t key)
{
  if (key >= 0x20 && key <= 0x7E)
    return key - 0x20;
  if (customMax == 8 && key >= 0xA0 && key <= 0xEF)
    return 95 + (key - 0xA0);
  return -1;
}

// ESC I: a key with width code (A to P for wires 1 to 8, a to p for
// wires 2 to 9), and a byte for each column with bit 0 at the top
// (Tables 7-1 and 7-2) for each character, then a CTRL-D. Applesoft
// sets the high bits which we ignore in the CTRL-D and the width
// code.
FLASHMEM void ImageWriter::customByte(uint8_t c)
{
  switch (customState) {
  case 0:
    if ((c & 0x7F) == 4) {
      finishEscape();
      return;
    }
    customLoadSlot = customSlot(c);
    customState = 1;
    return;
  case 1: {
    uint8_t w = c & 0x7F;
    bool bottom = (w >= 'a');
    w = (w & 0x1F);   // 'A' and 'a' are 1
    if (w < 1 || w > 16) {
      // not a width code: must be out of sync somewhere
      finishEscape();
      return;
    }
    if (w > customMax)
      customLoadSlot = -1;   // too wide for ESC -
    customLoadWidth = w | (bottom ? 0x80 : 0);
    customLoadCol = 0;
    if (customLoadSlot >= 0)
      customWidth[customLoadSlot] = 0;
    customState = 2;
    return;
  }
  case 2: {
    uint8_t w = customLoadWidth & 0x1F;
    if (customLoadSlot >= 0)
      customCols[customLoadSlot * customMax + customLoadCol] = c;
    if (++customLoadCol < w)
      return;
    if (customLoadSlot >= 0)
      customWidth[customLoadSlot] = customLoadWidth;
    customState = 0;
    return;
  }
  }
}

// The custom character for c after ESC ' (c itself, which is $A0 to
// $EF) or ESC * ($20 to $6F fetch the high keys). A key with no
// character loaded isn't described in the manual, so this is a guess
// (printing the standard one here). Custom characters are always
// correspondence, with the pitch's columns, and their own width.
FLASHMEM bool ImageWriter::customGlyph(uint8_t c, Glyph *g)
{
  int16_t slot;
  if (customMode == 2)
    slot = (c >= 0x20 && c <= 0x6F) ? customSlot(c + 0x80) : -1;
  else
    slot = customSlot(c);
  if (slot < 0 || !customWidth[slot])
    return false;

  uint8_t w = customWidth[slot] & 0x1F;
  uint8_t top = (customWidth[slot] & 0x80) ? 1 : 0;
  memset(customRows, 0, sizeof(customRows));
  for (uint8_t col = 0; col < w; col++) {
    uint8_t bits = customCols[slot * customMax + col];
    uint32_t mask = 0x800000UL >> col;
    for (uint8_t b = 0; b < 8; b++)
      if (bits & (1 << b)) {
        uint8_t *r = &customRows[(top + b) * 3];
        r[0] |= mask >> 16;
        r[1] |= mask >> 8;
        r[2] |= mask;
      }
  }
  float scale = doubleWidth ? 2.0f : 1.0f;
  g->bits = customRows;
  g->rows = 9;
  g->rowBytes = 3;
  g->columns = w;
  g->columnWidth = 120.0f / pitchDpi[pitch] * scale;
  g->advance = w * g->columnWidth;
  g->font = Q_Correspondence;
  return true;
}
