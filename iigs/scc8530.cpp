#include <stdio.h>
#include <string.h>

#include "scc8530.h"
#include "serialdevice.h"
#include "globals.h"
#include "serialize.h"

#define SCCMAGIC 0x85

#ifdef TEENSYDUINO
#include <Arduino.h>   // FLASHMEM: polled only while printing
#else
#define FLASHMEM
#endif

// The register bits, from Zilog's Z8530 SCC documentation
#define RR0_RX_AVAIL   0x01
#define RR0_TX_EMPTY   0x04
#define RR0_DCD        0x08
#define RR0_CTS        0x20
#define RR0_TX_UNDERRUN 0x40
#define RR1_ALL_SENT   0x01
#define WR3_RX_ENABLE  0x01
#define WR0_POINT_HIGH 0x08   // command 1 in bits 3-5

FLASHMEM SCC8530::SCC8530()
{
  ch[0].dev = ch[1].dev = NULL;
  Reset();
}

FLASHMEM void SCC8530::Reset()
{
  resetChannel(ch[0]);
  resetChannel(ch[1]);
  wr2 = 0;
  wr9 = 0;
}

FLASHMEM void SCC8530::resetChannel(Channel &c)
{
  memset(c.wr, 0, sizeof(c.wr));
  c.ptr = 0;
  c.rx = -1;
}

FLASHMEM void SCC8530::attach(uint8_t channel, SerialDevice *dev)
{
  if (channel < 2)
    ch[channel].dev = dev;
}

FLASHMEM void SCC8530::receive(Channel &c)
{
  if (c.rx < 0 && c.dev && (c.wr[3] & WR3_RX_ENABLE))
    c.rx = c.dev->send();
}

FLASHMEM uint8_t SCC8530::readReg(Channel &c, int n, uint8_t r)
{
  switch (r) {
  case 0: case 4: {   // RR4 is an image of RR0 on the 8530
    receive(c);
    uint8_t v = RR0_TX_EMPTY | RR0_TX_UNDERRUN;
    if (c.rx >= 0) v |= RR0_RX_AVAIL;
    if (c.dev && c.dev->ready()) v |= RR0_DCD | RR0_CTS;
    return v;
  }
  case 1: case 5:
    return RR1_ALL_SENT;
  case 2: case 6:
    return wr2;
  case 3: case 7:
    return 0;   // no interrupts pending (and B's always reads 0)
  case 8: {
    receive(c);
    uint8_t v = c.rx >= 0 ? (uint8_t)c.rx : 0;
    c.rx = -1;
    return v;
  }
  case 12:
    return c.wr[12];
  case 13: case 9:
    return c.wr[13];
  case 15: case 11:
    return c.wr[15];
  }
  return 0;   // RR10 and RR14
}

FLASHMEM void SCC8530::writeReg(Channel &c, uint8_t r, uint8_t v)
{
  switch (r) {
  case 2:
    wr2 = v;
    return;
  case 8:   // the transmit buffer: straight to the device
    if (c.dev)
      c.dev->receive(v);
    return;
  case 9:
    wr9 = v;
    switch (v & 0xC0) {
    case 0x40: resetChannel(ch[1]); break;
    case 0x80: resetChannel(ch[0]); break;
    case 0xC0: Reset(); wr9 = v & 0x3F; break;
    }
    return;
  }
  c.wr[r] = v;
}

FLASHMEM uint8_t SCC8530::read(uint8_t reg)
{
  int n = (reg & 1) ? 0 : 1;   // the odd addresses are channel A
  Channel &c = ch[n];
  if (reg & 2)
    return readReg(c, n, 8);   // a data register
  uint8_t v = readReg(c, n, c.ptr);
  c.ptr = 0;
  return v;
}

FLASHMEM void SCC8530::write(uint8_t reg, uint8_t v)
{
  int n = (reg & 1) ? 0 : 1;
  Channel &c = ch[n];
  if (reg & 2) {
    writeReg(c, 8, v);
    return;
  }
  if (c.ptr == 0) {
    c.ptr = v & 7;
    if ((v & 0x38) == WR0_POINT_HIGH)
      c.ptr |= 8;
    return;
  }
  writeReg(c, c.ptr, v);
  c.ptr = 0;
}

FLASHMEM bool SCC8530::Serialize(int8_t fd)
{
  serializeMagic(SCCMAGIC);
  serialize8(wr2);
  serialize8(wr9);
  for (int c = 0; c < 2; c++) {
    for (int i = 0; i < 16; i++)
      serialize8(ch[c].wr[i]);
    serialize8(ch[c].ptr);
    serialize16(ch[c].rx);   // -1 is $FFFF
  }
  serializeMagic(SCCMAGIC);
  return true;

 err:
  return false;
}

FLASHMEM bool SCC8530::Deserialize(int8_t fd)
{
  deserializeMagic(SCCMAGIC);
  deserialize8(wr2);
  deserialize8(wr9);
  for (int c = 0; c < 2; c++) {
    for (int i = 0; i < 16; i++)
      deserialize8(ch[c].wr[i]);
    deserialize8(ch[c].ptr);
    ch[c].ptr &= 0x0F;
    uint16_t rx;
    deserialize16(rx);
    ch[c].rx = (int16_t)rx;
  }
  deserializeMagic(SCCMAGIC);
  return true;

 err:
  return false;
}
