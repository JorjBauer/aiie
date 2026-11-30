#ifndef __IWM_H
#define __IWM_H

#include <stdint.h>

// The IWM (Integrated Woz Machine), at $C0E0-$C0EF, from the Apple IIgs
// Hardware Reference, chapter 7, pp. 154-158. Nothing is plugged into
// it yet: this is just the IWM's own registers, so the ROM can set the
// mode and see it in the status register, and then find no disks.
//
// FIXME: This is a stub. no drives, no data, no handshake timing, and
// the mode can be written at any time (p. 155 says only after the
// one-second timer has run out). Probably missed other stuff.

class IWM {
 public:
  IWM();
  void Reset();

  // Every access to $C0E0-$C0EF sets a switch (Table 7-3, p. 154); a
  // write to an odd address also writes the selected register
  uint8_t access(uint8_t reg, bool isWrite, uint8_t v);

 protected:
  uint8_t readRegister();

  bool q6, q7;
  bool motorOn;       // $C0E9 drive enabled, $C0E8 disabled
  bool drive2;        // $C0EB drive 1 select, $C0EA drive 0
  uint8_t phases;     // the stepper motor phases, a bit each
  uint8_t mode;       // the Mode register, bits 4-0
  bool written;       // a data byte went out since the last handshake read
};

#endif
