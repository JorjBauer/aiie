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

// For now we print with the FX-80's draft font (fx80-font.h): 9 rows
// of 12 half-dot columns a character, with a proportional width first
extern const uint8_t Fx80Font[4864];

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
  halfDot = 0;
  softReset();
  autoLFAfterCR = false;
  lfWhenFull = false;
  include8thBit = false;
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
  carriageDot = 0;
  graphicsFrac = 0;
  leftMarginDot = 0;
  lineSpacing144 = 24;   // 6 lines to the inch
  boldMode = false;
  underlineMode = false;
  doubleWidth = false;
  scriptMode = 0;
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
    // ESC D and ESC Z's switch bytes are raw bit patterns
    handleActiveEscapeMode((escapeModeActive == 'D' || escapeModeActive == 'Z') ? c : c7);
    return;
  }

  if (!include8thBit)
    c = c7;

  switch (c) {
  case 0x1B:
    escapeMode = true;
    return;
  case 8: {   // backspace one character
    uint8_t w = characterWidthOfSelectedFont(' ');
    carriageDot = (carriageDot >= leftMarginDot + w) ? carriageDot - w : leftMarginDot;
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
      graphicsFrac = 0;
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
    return;   /* the rest of the control characters do nothing

  addCharacter(c & 0x7F);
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
  case 'w': case 'W':   // FIXME: half-height text prints at full height
    return;

  // Line spacing (Table A-15)
  case 'A': lineSpacing144 = 24; return;
  case 'B': lineSpacing144 = 18; return;
  case 'v': pagePos144 = 0; return;   // here is the top of form
  case 'f': case 'r':   // FIXME: reverse line feeds go forward (a roll can't back up)
    return;

  // Things we don't model, but whose commands are this one byte
  case '<': case '>':   // bidirectional or not
  case 'O': case 'o':   // the paper-out sensor
  case 'm': case 'M':   // print quality (the same as ESC a)
  case '&': case '$':   // MouseText, or back to the normal font
  case '\'': case '*':  // FIXME: the custom character font
  case '-': case '+':   // custom characters' widths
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

  case 'c':
    softReset();
    return;
  case '?':   // send the ID: an ImageWriter with a 10" carriage
    idString = "IW10";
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
  case 'I':   // FIXME: custom characters aren't kept; skipped to the CTRL-D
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
      leftMarginDot = (uint16_t)(number * characterWidthOfSelectedFont(' '));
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
        tabStops[numTabStops++] = (uint16_t)(number * characterWidthOfSelectedFont(' '));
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
  case 'K':   // FIXME: color; everything prints black
  case 'a':   // FIXME: print quality; everything prints in draft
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
      uint16_t at = (uint16_t)(number * characterWidthOfSelectedFont(' '));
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
    if (c != 4)   // CTRL-D ends the definitions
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
      addCharacter(c & 0x7F);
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
  // FIXME: the languages (A-1 to A-3), slashed zeros (B-1), perforation
  // skip (B-3), and "only CR prints" (A-7)
}

FLASHMEM void ImageWriter::carriageReturn()
{
  carriageDot = leftMarginDot;
  graphicsFrac = 0;
  if (autoLFAfterCR)
    lineFeed();
}

FLASHMEM void ImageWriter::lineFeed()
{
  emitLine();
  clearLine();
  feed(lineSpacing144);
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
  uint16_t halves = n144 + halfDot;
  halfDot = halves & 1;
  for (uint16_t dots = halves / 2; dots;) {
    uint8_t step = dots > 255 ? 255 : (uint8_t)dots;
    if (g_printer)
      g_printer->moveDownPixels(step);
    dots -= step;
  }
  pagePos144 = (uint16_t)((pagePos144 + n144) % pageLength144);
}

FLASHMEM void ImageWriter::clearLine()
{
  memset(rowOfBits, 0, sizeof(rowOfBits));
}

FLASHMEM void ImageWriter::emitLine()
{
  if (g_printer)
    g_printer->addLine(rowOfBits);
}

// One dot: 'width' of our columns starting at x, on row 'row'
FLASHMEM void ImageWriter::plotDot(uint16_t x, uint8_t row, uint8_t width)
{
  for (uint8_t d = 0; d < width; d++) {
    uint16_t px = x + d;
    if (px >= IW_MAXWIDTH)
      return;
    rowOfBits[px / 8 + (IW_MAXWIDTH/8) * row] |= (1 << (7 - (px % 8)));
  }
}

// How wide one of the font's half-dot columns is, in our dots
FLASHMEM float ImageWriter::pixelWidthOfSelectedFont()
{
  // The font is 12 columns a character, drawn for 10 cpi at 120 per inch
  return 10.0f / pitchCpi[pitch];
}

FLASHMEM uint8_t ImageWriter::characterWidthOfSelectedFont(uint8_t c)
{
  float w;
  if (pitch == P_PropPica || pitch == P_PropElite) {
    w = Fx80Font[c * 19];   // the FX-80's proportional width, at pica
    if (w == 0)
      w = 12;
    if (pitch == P_PropElite)
      w = w * 10.0f / 12.0f;
    w += propExtraDots * columnWidthOfSelectedPitch();
  } else {
    w = 120.0f / pitchCpi[pitch];
  }
  if (doubleWidth)
    w *= 2;
  return (uint8_t)(w + 0.5f);
}

FLASHMEM float ImageWriter::columnWidthOfSelectedPitch()
{
  return 120.0f / pitchDpi[pitch];
}

FLASHMEM void ImageWriter::addCharacter(uint8_t c)
{
  uint8_t charWidth = characterWidthOfSelectedFont(c);

  // A full line: the printer returns to the left margin, and with
  // switch A-6 closed, feeds a line
  if (carriageDot + charWidth > IW_MAXWIDTH) {
    if (lfWhenFull)
      lineFeed();
    carriageDot = leftMarginDot;
  }

  const uint8_t *glyph = &Fx80Font[c * 19 + 1];
  float pw = pixelWidthOfSelectedFont() * (doubleWidth ? 2.0f : 1.0f);
  uint8_t dotW = (uint8_t)(pw * 2.0f + 0.5f);
  if (dotW < 1)
    dotW = 1;

  for (uint8_t fontRow = 0; fontRow < 9; fontRow++) {
    uint8_t outRow = fontRow;
    if (scriptMode) {   // half size: every other row, high or low
      if (fontRow & 1)
        continue;
      outRow = (scriptMode == 1 ? 0 : 4) + fontRow / 2;
    }
    uint16_t rowData = (glyph[2 * fontRow] << 1) | (glyph[2 * fontRow + 1] >> 7);
    for (uint8_t xoff = 0; xoff <= 8; xoff++) {
      if (!(rowData & (1 << (8 - xoff))))
        continue;
      uint16_t dotX = carriageDot + (uint16_t)(pw * (xoff + 1));
      plotDot(dotX, outRow, dotW);
      if (boldMode)   // printed again a little to the right
        plotDot(dotX + 1, outRow, dotW);
    }
  }

  // The ImageWriter underlines with the bottom wire
  if (underlineMode)
    for (uint16_t d = 0; d < charWidth; d++)
      plotDot(carriageDot + d, 8, 1);

  carriageDot += charWidth;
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
        plotDot(carriageDot, row, w);
        if (boldMode)
          plotDot(carriageDot + 1, row, w);
      }
    }
    // Keep the fraction, so a line of 72 dpi columns comes out 8" long
    graphicsFrac += cw;
    uint16_t step = (uint16_t)graphicsFrac;
    graphicsFrac -= step;
    carriageDot += step;
  }
}
