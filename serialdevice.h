#ifndef __SERIALDEVICE_H
#define __SERIALDEVICE_H

#include <stdint.h>

// Something on the other end of a serial port (the IIgs's SCC, see
// iigs/scc8530.h): a printer, for now
class SerialDevice {
 public:
  virtual ~SerialDevice() {}

  virtual void receive(uint8_t b) = 0;
  virtual int send() { return -1; }
  virtual bool ready() { return true; }
};

#endif
