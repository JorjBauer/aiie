#ifndef __IMAGEWRITER_H
#define __IMAGEWRITER_H

#include <stdint.h>

#include "serialdevice.h"

// The line is 960 dots across 8 inches (120 per inch), 9 dots tall,
// at the ImageWriter's 1/72" between wires.
// We keep it as 18 rows 1/144" apart so NLQ, half height, and the
// scripts can print between the wires.
//
// The commands are from Apple's "ImageWriter II Technical Reference
// Manual" (Appendix A, the command summary, and chapter 8 for graphics).
//
// The fonts are in iw-font.h (draft), iw-corr-font.h (correspondence),
// and iw-nlq-font.h (near letter quality).
//
// We emulate always having a color ribbon (chapter 8).

#define IW_MAXWIDTH 960

class ImageWriter : public SerialDevice {
 public:
  ImageWriter();
  virtual ~ImageWriter();

  void Reset();

  void input(uint8_t c);

  virtual void receive(uint8_t b) { input(b); }
  virtual int send();

 private:
  void softReset();
  void lineFeed();
  void formFeed();
  void feed(uint16_t n144);
  void clearLine();
  void carriageReturn();

  struct Glyph {
    const uint8_t *bits;    // the rows, top first
    uint8_t rows;           // 9, or 18 for NLQ (1/144" apart)
    uint8_t rowBytes;       // 1 to 3
    uint8_t columns;        // how many columns to draw
    float columnWidth;      // our dots between columns
    float advance;          // our dots to the next character
    uint8_t font;           // a Quality
  };

  uint8_t printable(uint8_t c);
  uint16_t glyphIndex(uint8_t c, uint16_t mouseText, uint16_t lang);
  uint8_t font();
  void selectGlyph(uint8_t c, Glyph *g);
  void addCharacter(uint8_t c);
  void printByte(uint8_t c);
  void printGlyph(const Glyph &g);
  bool customGlyph(uint8_t c, Glyph *g);
  int16_t customSlot(uint8_t key);
  void customByte(uint8_t c);
  void eraseCustom(uint8_t maxWidth);
  float cellWidth();
  float columnWidthOfSelectedPitch();
  void moveCarriage(float dots);

  void handleEscape(uint8_t c);
  void handleActiveEscapeMode(uint8_t c);
  void dataByte(uint8_t c);
  void finishEscape();
  void graphicsColumn(uint8_t bits);
  void setSwitches(uint8_t a, uint8_t b, bool closed);
  void emitLine();
  void plotDot(uint16_t x, uint8_t row, uint8_t width);
  void plotWire(uint16_t x, uint8_t wire, uint8_t width);

 protected:
  bool escapeMode;
  uint8_t escapeModeActive;   // the command letter whose parameters we're reading
  uint8_t digitsLeft;         // ASCII digits still to come
  uint16_t number;            // the digits so far
  int32_t dataLeft;           // graphics bytes still to come
  uint8_t paramBytes[2];      // ESC D and ESC Z's two bytes
  uint8_t paramCount;
  bool tabClearing;           // ESC ) (or ESC ( to set)

  enum Pitch {
    P_Extended,        // ESC n: 9 cpi, 72 dpi
    P_Pica,            // ESC N: 10 cpi, 80 dpi
    P_Elite,           // ESC E: 12 cpi, 96 dpi
    P_Semicondensed,   // ESC e: 13.4 cpi, 107 dpi
    P_Condensed,       // ESC q: 15 cpi, 120 dpi
    P_Ultracondensed,  // ESC Q: 17 cpi, 136 dpi
    P_PropPica,        // ESC p: proportional, 144 dpi
    P_PropElite        // ESC P: proportional, 160 dpi
  };
  Pitch pitch;

  uint16_t carriageDot;   // what dot column (of our 960) we're at
  float carriageFrac;     // a fraction of a dot left over from graphics
                          //   columns or proportional characters, carried
  uint16_t leftMarginDot;

  // Line spacing and page length are in 144ths of an inch, the
  // ImageWriter's unit
  uint16_t lineSpacing144;
  uint16_t pageLength144;
  uint16_t pagePos144;    // how far down the page we are

  // ESC a: 0 correspondence, 1 draft, 2 NLQ (Table 4-1)
  enum Quality { Q_Correspondence, Q_Draft, Q_NLQ };
  uint8_t quality;

  bool boldMode;
  bool underlineMode;
  bool doubleWidth;
  uint8_t scriptMode;     // 0 off, 1 superscript, 2 subscript
  bool halfHeight;        // ESC w
  bool mouseTextLow;      // ESC &: $40 to $5F print MouseText
  uint8_t inkMask;        // ESC K: the ribbon colors for a dot (INK_ bits)
  bool reverseFeed;       // ESC r: line feeds move the paper back
  uint8_t propExtraDots;  // ESC s n

  // The software switches (ESC D and ESC Z)
  bool autoLFAfterCR;     // A-8
  bool lfWhenFull;        // A-6
  bool include8thBit;     // B-6 open
  uint8_t language;       // A-1 to A-3 (see iw-font.h)
  bool crBeforeLF;        // ESC l 0 (the default) or ESC l 1

  uint16_t tabStops[32];  // in dots (set in the pitch's columns)
  uint8_t numTabStops;

  // Custom characters (chapter 7)
  enum { IW_CUSTOM_SLOTS = 175, IW_CUSTOM_BYTES = 1520 };
  uint8_t customMax;      // ESC - is 8, ESC + is 16
  uint8_t customWidth[IW_CUSTOM_SLOTS];
  uint8_t customCols[IW_CUSTOM_BYTES];
  uint8_t customMode;     // 0 the standard font, 1 ESC ', 2 ESC *
  // Loading (ESC I): 0 waiting for a key (or CTRL-D), 1 a width code, 2 data
  uint8_t customState;
  int16_t customLoadSlot; // -1 when the key can't be stored: its data is skipped
  uint8_t customLoadWidth;
  uint8_t customLoadCol;
  uint8_t customRows[9 * 3];   // the character being printed, as font rows

  // ESC ? answers with this, a byte at a time
  const char *idString;

  // 18 rows of (IW_MAXWIDTH) bits, 1/144" apart, for each of the
  // ribbon's four CMYK colors. A color printed over another (after a
  // carriage return) is in both.
  uint8_t rowOfBits[4][(IW_MAXWIDTH/8)*18];
};

#endif
