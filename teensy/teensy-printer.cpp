#include <Arduino.h>
#include "teensy-printer.h"

#define WIDTH (384)       // width of printer, in dots
#define NATIVEWIDTH 960 // 

// The printer header, J1-PRTR: pin 1 is Teensy pin 18 (we send), pin 2 is
// pin 19 (unused), pin 3 is ground
#define TXPIN 18

// Use FlexIO to send using hardware, so we're not disabling IRQs to use
// SoftwareSerial. The ESP-01 would overflow if we did.
FLASHMEM TeensyPrinter::TeensyPrinter()
{
  ser = new FlexSerial(-1, TXPIN);
  ser->begin(19200);
  char buf[5] = { 27, '@',
		  27, '3', 8
  };
  ser->write((uint8_t *)buf, sizeof(buf));
}

FLASHMEM TeensyPrinter::~TeensyPrinter()
{
}

FLASHMEM void TeensyPrinter::update()
{
}

FLASHMEM void TeensyPrinter::addLine(uint8_t *rowOfBits)
{
  if (!ser)
    return;

  static uint8_t linebuf[WIDTH/8]; // output data for one line of pixels
  
  // The rowOfBits is a set of *rows* of bits. The printer needs *columns*.
  // Convert and send as necessary.

  // Send bitmap command, followed by bitmap data, followed by linefeed?
  //  ser->write(27); // set line spacing
  //  ser->write('3');
  //  ser->write((uint8_t)30);

#define DC2 18

  // FIXME: is this 0-6, or 1-7? One of them is empty..
  // FIXME: also read this off of the print head size/line feed size?
  for (int yoff=1; yoff<8; yoff++) {
    memset(linebuf, 0, sizeof(linebuf)); // start clear...
    for (int i=0; i<(NATIVEWIDTH/8); i++) {
      uint8_t bv = rowOfBits[yoff*120+i];
      // Process the 8 bits in this byte
      for (int xoff=0; xoff<8; xoff++) {
	// scale X from "actual FX80" coordinates to "real printer" coordinates
	uint16_t actualX = (uint16_t)(((float)(i*8+xoff) * (float)WIDTH) / (float)NATIVEWIDTH);

	if (bv & (1 << (7-xoff))) { // if it's on in the original
	  // then turn it on in our copy
	  uint8_t bitNum = actualX & 0x07;
	  linebuf[actualX>>3] |= (1<<(7-bitNum));
	}
      }
    }

    ser->write(DC2);
    ser->write('*');
    ser->write((uint8_t)1);
    ser->write((uint8_t)(WIDTH/8));
    ser->write(linebuf, WIDTH/8);
  }

  //  ser->write(10); // linefeed @ the end
}

FLASHMEM void TeensyPrinter::moveDownPixels(uint8_t p)
{
  if (!ser)
    return;

  ser->write(27);
  ser->write('J');
  ser->write(p);
}
