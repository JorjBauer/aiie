#ifndef __IMAGEWRITER_H
#define __IMAGEWRITER_H

#include <stdint.h>

#include "serialdevice.h"

// The line is 960 dots across 8 inches (120 per inch), 9 dots tall,
// at the ImageWriter's 1/72" between wires.
//
// The commands are from Apple's "ImageWriter II Technical Reference
// Manual" (Appendix A, the command summary, and chapter 8 for graphics).
//
// What's not here yet: the ImageWriter's own fonts (we borrow the FX-80's
// draft font), NLQ and correspondence quality, half-height text, color,
// MouseText and custom characters, reverse line feeds, and the other
// languages' character sets.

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

  void addCharacter(uint8_t c);
  float pixelWidthOfSelectedFont();
  uint8_t characterWidthOfSelectedFont(uint8_t c);
  float columnWidthOfSelectedPitch();

  void handleEscape(uint8_t c);
  void handleActiveEscapeMode(uint8_t c);
  void dataByte(uint8_t c);
  void finishEscape();
  void graphicsColumn(uint8_t bits);
  void setSwitches(uint8_t a, uint8_t b, bool closed);
  void emitLine();
  void plotDot(uint16_t x, uint8_t row, uint8_t width);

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
  float graphicsFrac;     // a graphics column's fraction of a dot, carried
  uint16_t leftMarginDot;

  // Line spacing and page length are in 144ths of an inch, the
  // ImageWriter's unit; our dots are 1/72", so a half-dot left over is
  // carried to the next line feed
  uint16_t lineSpacing144;
  uint16_t pageLength144;
  uint16_t pagePos144;    // how far down the page we are
  uint8_t halfDot;

  bool boldMode;
  bool underlineMode;
  bool doubleWidth;
  uint8_t scriptMode;     // 0 off, 1 superscript, 2 subscript
  uint8_t propExtraDots;  // ESC s n

  // The software switches (ESC D and ESC Z)
  bool autoLFAfterCR;     // A-8
  bool lfWhenFull;        // A-6
  bool include8thBit;     // B-6 open
  bool crBeforeLF;        // ESC l 0 (the default) or ESC l 1

  uint16_t tabStops[32];  // in dots (set in the pitch's columns)
  uint8_t numTabStops;

  // ESC ? answers with this, a byte at a time
  const char *idString;

  // 9 pixel-rows of (IW_MAXWIDTH) bits, as the FX-80's
  uint8_t rowOfBits[(IW_MAXWIDTH/8)*9];
};

#endif
