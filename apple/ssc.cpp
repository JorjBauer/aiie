#include "ssc.h"
#include <string.h>

#include "cpu.h"
#include "globals.h"
#include "imagewriter.h"
#include "applemmu.h"

//* The 2K ROM, assembled from apple/sscrom.s and packaged by util/genrom.pl
#include "sscrom-rom.h"

// FLASHMEM: the card runs from flash on the Teensy, to keep RAM1's code
// under its 32K bank boundary
#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#define FLASHMEM
#define PROGMEM
#endif

// The //e's CPU clock (14.31818MHz / 14, with the long cycle every
// line), for turning a baud rate into cycles
#define SSC_CPU_HZ 1020484

// The 6551's status bits
#define ST_PARITY  0x01
#define ST_FRAMING 0x02
#define ST_OVERRUN 0x04
#define ST_RDRF    0x08   // receive register full
#define ST_TDRE    0x10   // transmit register empty
#define ST_DCD     0x20   // 0 when Data Carrier Detect is asserted
#define ST_DSR     0x40   // 0 when Data Set Ready is asserted
#define ST_IRQ     0x80

// The command register
#define CMD_DTR    0x01   // 1 enables the receiver and all interrupts
#define CMD_IRD    0x02   // 1 turns off the receive interrupt (the data
                          // sheet; the SSC manual's Table A-7 has it backward)
#define CMD_TIC    0x0C   // transmitter control (below)
#define CMD_PME    0x20   // parity on

// Transmitter control, bits 2 and 3: 00 is RTS off; 01 is RTS on with
// the transmit interrupt; 10 is RTS on without it; 11 is RTS on and
// sending a break. Only a break stops the data.
#define TIC_OFF    0x00
#define TIC_IRQ    0x04
#define TIC_ON     0x08
#define TIC_BREAK  0x0C

// The rates for control bits 0-3, in hundredths of a baud (Table 2-2).
// 0 is the 16x external clock, which the SSC doesn't have; we use the
// crystal's rate (1.8432MHz / 16).
static const uint32_t baud100[16] = {
  11520000, 5000, 7500, 10992, 13458, 15000, 30000, 60000,
  120000, 180000, 240000, 360000, 480000, 720000, 960000, 1920000
};

// The switches for an ImageWriter II's expectations (Tables 2-1 to
// 2-3 and A-7). A closed (ON) switch reads as 0, and the bits that
// have no switch read as 1 through the data bus pullups.
//
// SW1: 9600 baud (1-4 OFF OFF OFF ON), printer mode (1-5 OFF, 1-6 ON).
// Bits 7-4 are SW1-1 to SW1-4, bit 1 is SW1-5, and bit 0 is SW1-6.
#define SSC_SW1_DEFAULT 0xEE
// SW2: one stop bit (2-1 ON), no delay after a return (2-2 OFF), 80
// columns with the video off (2-3 OFF, 2-4 ON), and a line feed after
// each return (2-5 ON), since the ImageWriter doesn't add any. Bit 7 is
// SW2-1, bit 5 SW2-2, bits 3-1 are SW2-3 to SW2-5, and bit 0 is CTS.
#define SSC_SW2_DEFAULT 0x78

FLASHMEM SSC::SSC(SerialDevice *dev)
{
  device = dev ? dev : new ImageWriter();
  sw1 = SSC_SW1_DEFAULT;
  sw2 = SSC_SW2_DEFAULT;
  shiftFreeAt = 0;
  rxNextAt = 0;
  acia_reset();
}

FLASHMEM SSC::~SSC()
{
  delete device;
}

FLASHMEM bool SSC::Serialize(int8_t fd)
{
  return true;
}

FLASHMEM bool SSC::Deserialize(int8_t fd)
{
  return true;
}

FLASHMEM void SSC::Reset()
{
  acia_reset();
}

// The 6551's RES pin is on the bus's RESET line, so a Ctrl-Reset resets
// it
FLASHMEM void SSC::busReset()
{
  acia_reset();
}

// The 6551 details are from the MOS data sheet, Figures 6-8:
// https://6502.org/documents/datasheets/mos/mos_6551_acia.pdf
// FIXME: echo mode (command bit 4) isn't done; nothing on a printer
// needs it
//
// The hardware reset: the control and command registers are cleared,
// and the transmit register is empty. (The MOS data sheet's Figure 7
// has command bit 1 set after a reset, but Apple's SSC firmware only
// sets the card up when command bits 4-0 read 0, so the 6551 Apple used
// must clear them all?)
FLASHMEM void SSC::acia_reset()
{
  command = 0;
  control = 0;
  status = ST_TDRE;
  rxData = 0;
  txData = 0;
  txFull = false;
  txWrittenAt = 0;
  // The CPU's cycle count starts over at a reset too
  shiftFreeAt = 0;
  rxNextAt = 0;
  irqAsserted = false;
  if (g_cpu) g_cpu->deassertIrq(IRQSRC_SSC);
}

// Start bit, data bits, parity, and stop bits, as cycles
FLASHMEM uint32_t SSC::characterCycles()
{
  uint8_t dataBits = 8 - ((control >> 5) & 3);
  bool parity = (command & CMD_PME) != 0;
  uint8_t halfBits = 2 * (1 + dataBits + (parity ? 1 : 0));
  if (control & 0x80) {
    // Two stop bits, except 1.5 for 5 bits without parity, and 1 for 8
    // bits with parity
    if (dataBits == 5 && !parity) halfBits += 3;
    else if (dataBits == 8 && parity) halfBits += 2;
    else halfBits += 4;
  } else {
    halfBits += 2;
  }
  return (uint32_t)(((uint64_t)halfBits * SSC_CPU_HZ * 100) /
                    (2 * (uint64_t)baud100[control & 0x0F]));
}

// The transmitter only stops for CTS, and nothing drives our CTS: the
// ImageWriter doesn't, and the card's pullup holds it asserted
// (manual, p. 48). So it runs unless it's sending a break. DTR
// (command bit 0) gates the receiver and the interrupts, but not the
// transmitter (Table A-7).
FLASHMEM bool SSC::transmitterOn()
{
  return (command & CMD_TIC) != TIC_BREAK;
}

FLASHMEM void SSC::service(int64_t now)
{
  // The cycle count starts over at a reboot, and restoring a snapshot can
  // set it back, so a time further ahead than the slowest character
  // (12 bits at 50 baud is about 245,000 cycles) is left over from before
  const int64_t slowest = 300000;
  if (shiftFreeAt > now + slowest) shiftFreeAt = now;
  if (rxNextAt > now + slowest) rxNextAt = now;
  if (txWrittenAt > now) txWrittenAt = now;

  // A byte moves from the transmit register to the shift register when
  // the shift register is free, and that's when the transmit register
  // is empty again. We hand it to the printer at the same time.
  if (txFull && transmitterOn()) {
    int64_t start = (shiftFreeAt > txWrittenAt) ? shiftFreeAt : txWrittenAt;
    if (now >= start) {
      txFull = false;
      shiftFreeAt = start + characterCycles();
      status |= ST_TDRE;
      if ((command & CMD_DTR) && (command & CMD_TIC) == TIC_IRQ)
        status |= ST_IRQ;
      device->receive(txData);
    }
  }

  // We only take a byte from the printer when the receive register is
  // empty, and no faster than the baud rate, so nothing is overrun.
  // (The printer's own ID string is the only thing it sends us.)
  if ((command & CMD_DTR) && !(status & ST_RDRF) && now >= rxNextAt) {
    int c = device->send();
    if (c >= 0) {
      rxData = (uint8_t)c;
      status |= ST_RDRF;
      rxNextAt = now + characterCycles();
      if (!(command & CMD_IRD))
        status |= ST_IRQ;
    }
  }

  updateIrq();
}

// The 6551's IRQ reaches the //e only when SW2-6 is ON. That switch
// can't be read, and it's OFF on an ImageWriter setup, so for now the
// line is never connected.
// FIXME: a BIOS setting for SW2-6, when something needs interrupts?
FLASHMEM void SSC::updateIrq()
{
  bool sw2_6 = false;
  bool want = sw2_6 && (status & ST_IRQ) && (command & CMD_DTR);
  if (want == irqAsserted) return;
  irqAsserted = want;
  if (want) g_cpu->assertIrq(IRQSRC_SSC);
  else g_cpu->deassertIrq(IRQSRC_SSC);
}

FLASHMEM void SSC::maintain(int64_t cycles)
{
  service(cycles);
}

FLASHMEM uint8_t SSC::readSwitches(uint8_t s)
{
  int64_t now = g_cpu->busCycle();

  switch (s) {
  case 0x01:
    return sw1;
  case 0x02:
    // Bit 0 is CTS, 0 when it's asserted, which it always is
    return sw2 & 0xFE;
  case 0x08:
    {
      service(now);
      uint8_t v = rxData;
      status &= ~(ST_RDRF | ST_OVERRUN);
      service(now);
      return v;
    }
  case 0x09:
    {
      service(now);
      // The printer's DTR comes in on our DSR (the jumper block swaps
      // them), and nothing drives DCD, which the card's pullups hold
      // asserted (manual, p. 48).
      uint8_t v = status & ~(ST_DCD | ST_DSR);
      if (!device->ready()) v |= ST_DSR;
      // Reading the status clears the interrupt
      status &= ~ST_IRQ;
      updateIrq();
      return v;
    }
  case 0x0A:
    return command;
  case 0x0B:
    return control;
  }

  return appleFloatingBus();
}

FLASHMEM void SSC::writeSwitches(uint8_t s, uint8_t v)
{
  int64_t now = g_cpu->busCycle();

  switch (s) {
  case 0x08:
    service(now);
    // A byte written while the transmit register is full replaces it
    txData = v;
    txFull = true;
    txWrittenAt = now;
    status &= ~ST_TDRE;
    service(now);
    break;
  case 0x09:
    // Programmed reset: command bits 4-0 are cleared, the overrun
    // clears, and the control register persists. (The MOS data
    // sheet's Figure 7 has bit 1 set, but the manual's Appendix B
    // says the SSC reinitializes after its R command, and Apple's
    // firmware only does that when bits 4-0 read 0. See acia_reset.)
    command &= 0xE0;
    status &= ~ST_OVERRUN;
    updateIrq();
    break;
  case 0x0A:
    {
      service(now);
      bool wasTxIrq = (command & CMD_TIC) == TIC_IRQ;
      command = v;
      if (!wasTxIrq && (command & CMD_TIC) == TIC_IRQ && (status & ST_TDRE))
        status |= ST_IRQ;
      service(now);
    }
    break;
  case 0x0B:
    service(now);
    control = v;
    break;
  }
}

FLASHMEM void SSC::loadROM(uint8_t *toWhere)
{
  loadExtendedRom(toWhere, 0x700);
}

FLASHMEM void SSC::loadExtendedRom(uint8_t *toWhere, uint16_t byteOffset)
{
#ifdef TEENSYDUINO
  for (uint16_t i = 0; i < 256; i++)
    toWhere[i] = pgm_read_byte(&romData[byteOffset + i]);
#else
  memcpy(toWhere, &romData[byteOffset], 256);
#endif
}
