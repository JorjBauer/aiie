#ifndef __SSC_H
#define __SSC_H

#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#include <stdint.h>
#include <stdio.h>
#endif

#include "slot.h"

class SerialDevice;

// Apple's Super Serial Card specifically to run an ImageWriter II.
//
// The hardware is from Apple's "Super Serial Card Installation and
// Operating Manual" (1981), chapter 4 and Table A-7. The card has a
// 6551 ACIA, two banks of DIP switches we can read, and a 2K ROM. Its
// first $700 bytes show at $C800-$CEFF once the card is selected, and
// its last 256 ($0700-$07FF) are the $Cn00 page (Table 4-4).
//
// FIXME: on the card, any access to $CFxx deselects the ROM (manual,
// p. 46). The MMU only does that on $CFFF, as it does for every card.
//
// The 6551 is from the MOS data sheet's register figures (Figures 6-8).

class SSC : public Slot {
 public:
  // If no device is specified this will assume it's an ImageWriter II
  SSC(SerialDevice *dev = NULL);
  virtual ~SSC();

  virtual bool Serialize(int8_t fd);
  virtual bool Deserialize(int8_t fd);

  virtual void Reset();
  virtual void busReset();

  virtual uint8_t readSwitches(uint8_t s);
  virtual void writeSwitches(uint8_t s, uint8_t v);

  virtual void loadROM(uint8_t *toWhere);
  virtual bool hasExtendedRom() { return true; }
  virtual void loadExtendedRom(uint8_t *toWhere, uint16_t byteOffset);

  // Called from the VM's maintenance loop, so a byte can arrive and an
  // interrupt can be raised without the 6502 reading the card
  void maintain(int64_t cycles);

  // The DIP switches, as Table A-7 reads them (a closed switch is a 0)
  uint8_t sw1;
  uint8_t sw2;

 private:
  void acia_reset();
  void service(int64_t now);
  uint32_t characterCycles();
  bool transmitterOn();
  void updateIrq();

  SerialDevice *device;

  // The 6551's registers
  uint8_t command;
  uint8_t control;
  uint8_t status;      // the stored bits: errors, RDRF, TDRE, and IRQ
  uint8_t rxData;
  uint8_t txData;
  bool txFull;         // a byte is waiting in the transmit register
  int64_t txWrittenAt;
  int64_t shiftFreeAt; // when the shift register finishes its byte
  int64_t rxNextAt;    // the earliest the next received byte can finish
  bool irqAsserted;
};

#endif
