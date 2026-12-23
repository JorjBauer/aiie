#ifndef __PHYSICALPRINTER_H
#define __PHYSICALPRINTER_H

#include <stdint.h>

class PhysicalPrinter {
 public:
  virtual ~PhysicalPrinter() {}
  // must be 960 pixels wide (120 bytes)
  virtual void addLine(uint8_t *rowOfBits) = 0;
  virtual void update() = 0;
  virtual void moveDownPixels(uint8_t p) = 0;

  // The ImageWriter feeds the paper in 1/144" steps, and its line is
  // 18 rows of 960 dots (the FX-80 and the calls above are 9 rows at
  // 1/72"). A printer that only does 1/72" gets each pair of rows
  // ORed into one, and an odd 1/144" is carried to the line below.
  // addLine144 may modify data.
  virtual void addLine144(uint8_t *rows18) {
    for (uint8_t r = 0; r < 9; r++)
      for (uint8_t i = 0; i < 120; i++)
        rows18[r * 120 + i] = rows18[2 * r * 120 + i] | rows18[(2 * r + 1) * 120 + i];
    addLine(rows18);
  }

  enum { INK_BLACK = 1, INK_YELLOW = 2, INK_MAGENTA = 4, INK_CYAN = 8 };
  virtual bool printsColor() { return false; }
  virtual void addLine144Ink(uint8_t *rows18, uint8_t ink) { addLine144(rows18); }
  virtual void moveDown144(uint16_t n) {
    uint16_t owed = (n < back144) ? n : back144;
    back144 -= owed;
    n -= owed;
    uint32_t halves = (uint32_t)n + half144;
    half144 = halves & 1;
    for (uint32_t dots = halves / 2; dots;) {
      uint8_t step = dots > 255 ? 255 : (uint8_t)dots;
      moveDownPixels(step);
      dots -= step;
    }
  }

  virtual void moveUp144(uint16_t n) {
    back144 = (back144 + n > 0xFFFF) ? 0xFFFF : back144 + n;
  }

 private:
  uint8_t half144 = 0;
  uint16_t back144 = 0;
};

#endif
