#include "iwm.h"

IWM::IWM()
{
  Reset();
}

void IWM::Reset()
{
  q6 = q7 = false;
  motorOn = false;
  drive2 = false;
  phases = 0;
  mode = 0;
  written = false;
}

uint8_t IWM::access(uint8_t reg, bool isWrite, uint8_t v)
{
  reg &= 0x0F;
  bool on = reg & 1;
  switch (reg >> 1) {
  case 0: case 1: case 2: case 3:
    if (on) phases |= (1 << (reg >> 1));
    else phases &= ~(1 << (reg >> 1));
    break;
  case 4: motorOn = on; break;
  case 5: drive2 = on; break;
  case 6: q6 = on; break;
  case 7: q7 = on; break;
  }

  // "Writing to any odd IWM address ($C0E0 through $C0EF) will write to
  // this register" (p. 155). With the motor off that's the Mode
  // register; with it on it's the Data register, and with no drive the
  // data goes nowhere.
  if (isWrite) {
    if (on && q6 && q7) {
      if (motorOn) written = true;
      else mode = v & 0x1F;
    }
    return 0;
  }

  // "Reading from any even IWM address ... will read from this
  // register" (p. 157)
  // FIXME: what does an odd address read as? This returns the same register.
  return readRegister();
}

// Table 7-4, p. 155
uint8_t IWM::readRegister()
{
  if (q6 && !q7) {
    // Status, Table 7-7 (p. 157): bit 7 is the drive's sense line, bit
    // 5 is a drive selected with its motor on, and bits 4-0 are the
    // Mode register.
    //
    // The book leaves the sense line to the drive. With no drive, ROM
    // 3 waits for it to read 1 (the loop at FF/581C), so we return 1
    // when nothing is connected. But that's an assumption of how it
    // worked for real.
    return 0x80 | (motorOn ? 0x20 : 0) | mode;
  }
  if (q7 && !q6) {
    // Handshake, Table 7-8 (p. 158): always ready for data, and the
    // reserved bits read as 1. Each byte written goes out at once, so
    // the first read after a write reports no underrun, and the next
    // one reports an underrun (the IWM ran out of bytes to send). ROM 3
    // waits for that underrun after the last byte of a SmartPort
    // command (FF/57B7).
    //
    // FIXME: the real timing is 32 or 16 microseconds per byte (p. 156)
    uint8_t v = written ? 0xFF : 0xBF;
    written = false;
    return v;
  }
  // The Data register: with no disk, bit 7 is never set, so there's no
  // byte to read
  return 0;
}
