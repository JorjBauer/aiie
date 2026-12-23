#ifndef __SCC8530_H
#define __SCC8530_H

#include <stdint.h>

class SerialDevice;

// Zilog 8530 SCC serial ports. Channel A is port 1 (the printer port)
// and channel B is port 2 (the modem port). The registers are at
// $C038 (B's command), $C039 (A's command), $C03A (B's data), and
// $C03B (A's data).
//
// A write to a command register with the pointer at 0 is WR0, whose
// low bits set the register for the next access (with its "point
// high" command adding 8); any other access goes to the register the
// pointer previously picked (say that three times fast) and puts the
// pointer back to 0.
//
// This is enough for the firmware's polled printing (PR#1). A byte
// goes to the attached device the moment it's written, so the
// transmit buffer is always empty. There are no interrupts and no
// timing; the baud rate registers are kept but don't do anything.
class SCC8530 {
 public:
  SCC8530();

  void Reset();

  uint8_t read(uint8_t reg);   // reg is $38 to $3B
  void write(uint8_t reg, uint8_t v);

  // channel 0 is A (port 1), 1 is B (port 2); NULL disconnects it
  void attach(uint8_t channel, SerialDevice *dev);

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

 private:
  struct Channel {
    uint8_t wr[16];
    uint8_t ptr;          // the register the next command access gets
    int rx;               // a received byte, or -1
    SerialDevice *dev;
  };
  Channel ch[2];
  uint8_t wr2, wr9;       // the interrupt vector and master control (shared)

  void resetChannel(Channel &c);
  uint8_t readReg(Channel &c, int n, uint8_t r);
  void writeReg(Channel &c, uint8_t r, uint8_t v);
  void receive(Channel &c);
};

#endif
