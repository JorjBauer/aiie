#ifndef __IWM_H
#define __IWM_H

#include <stdint.h>

#include "disk35.h"
#include "disk525.h"

// The IWM (Integrated Woz Machine), at $C0E0-$C0EF, from the Apple IIgs
// Hardware Reference, chapter 7, pp. 154-158, and the IWM Specification
// (rev 19, September 1982). It has two 3.5" drives and two 5.25" drives
// on it. $C031 bit 6 picks the 3.5" drives over the 5.25" ones, and bit
// 7 is the 3.5" drives' SEL line (see disk35.h).
//
// The disk runs on the master clock. Every access first catches the
// IWM up to now, one bit cell at a time: a bit from the disk goes into
// the read shift register, or a bit from the write shift register goes
// onto the disk. A cell is 2us in fast mode, for 3.5" drives, and 4us
// in slow mode, for 5.25" drives. In ticks of the master clock that's
// 28 and 56 (14 FCLK periods, or 8 of Q3), so a 5.25" cell is exactly
// four slow CPU cycles, as it was on a Disk II.
//
// Reading: a byte is done when its top bit is set. In asynchronous mode
// (3.5" drives), the byte goes into the data register, which holds it
// until the next one with latch mode on, and a read that sees the top
// bit clears it. In synchronous mode (5.25" drives), a read sees the
// shift register as it fills, except that a finished byte stays on the
// bus for two cells and a bit after it's done (spec p. 3).
//
// Writing, asynchronous: the first byte goes straight into the shift
// register, and the next waits in the data register until the shift
// register is empty. If the shift register runs out with nothing
// waiting, that's an underrun and writing stops until the next byte.
//
// Writing, synchronous: a byte written goes into the shift register at
// the start of the next cell, and if nothing's written by the time
// it's shifted out, zeros go out until something is (spec p. 2). So the
// software's timing decides the bits, as with a Disk II: a byte written
// every 32 cycles is 8 bits, and every 40 cycles is 10.
//
// FIXME: the 8MHz mode is ignored, and with latch mode off in
// asynchronous mode a byte should only be there for about 7us (Table
// 7-6, p. 156) where we hold it until the next one. Reading an odd
// address should leave the bus floating (spec p. 5); it reads the same
// register as an even one.

class IWM {
 public:
  IWM();
  void Reset();

  // Every access to $C0E0-$C0EF sets a switch (Table 7-3, p. 154); a
  // write to an odd address also writes the selected register
  uint8_t access(uint8_t reg, bool isWrite, uint8_t v);

  // $C031 (p. 152): bit 7 is SEL (the book's head select line), and
  // bit 6 picks the 3.5" drives
  void setDiskReg(uint8_t v);

  // Any changed disks out to their image files. False if one couldn't
  // be written.
  bool flush();

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  // The enabled drive is in write mode so a sector may be half written.
  // It's best to wait to save a state until this is false...
  bool writeMode() { return q7 && enabled(); }

  // Called every so often (each VBL) to write out a 5.25" disk a second
  // after its drive stops or another drive is selected
  void maintenance();
  // The drive that's enabled (0 or 1 for 3.5", 2 or 3 for 5.25", or -1 for none)
  int8_t activeDrive();

  // A 5.25" drive's disk is waiting to be written out, for tests
  bool flushPending(int i) { return flushAt[i] != 0; }

  // The 14.31818MHz master clock (GSMMU's ticks)
  const int64_t *clock;

  Disk35 drive35[2];
  Disk525 drive525[2];

 protected:
  uint8_t readRegister();
  void catchUp();
  void cell(int64_t unit);
  void shiftIn(uint8_t bit, int64_t unit);
  void read525(Disk525 *d5, int64_t unit);
  void write525(Disk525 *d5, uint8_t bit, int64_t unit);
  bool enabled();
  uint8_t address();
  Disk35 *drive();
  Disk525 *drive5();
  void lines();
  void queueFlush(int i);
  bool sync() { return !(mode & 0x02); }

  bool q6, q7;
  bool motorOn;       // $C0E9 drive enabled, $C0E8 disabled
  int64_t offAt;      // with the timer on, the drive stays enabled until this
  bool drive2;        // $C0EB drive 1 select, $C0EA drive 0
  uint8_t phases;     // the stepper motor phases, a bit each
  uint8_t mode;       // the Mode register, bits 4-0
  bool sel35;         // $C031 bit 6
  bool sel;           // $C031 bit 7

  int64_t lastUnit;   // the last 28-tick unit we've caught up to
  uint8_t shift;      // the read shift register
  uint8_t data;       // the data register
  int64_t holdUntil;  // synchronous: a finished byte shows until this tick

  bool writing;       // the write shift register has bits in it
  uint8_t writeShift;
  uint8_t writeBits;  // bits shifted out of it so far
  bool bufferFull;    // a byte is waiting in the data register
  bool underrun;

  int64_t flushAt[2]; // 5.25" drives: write the disk out at this tick, or 0
};

#endif
