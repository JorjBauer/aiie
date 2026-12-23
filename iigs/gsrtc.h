#ifndef __GSRTC_H
#define __GSRTC_H

#include <stdint.h>

// The IIgs's clock chip and its 256 bytes of battery RAM, via
// CLOCKDATA ($C033) and the top four bits of CLOCKCTL ($C034). The
// border color is in the bottom four per GSMMU.
//
// The Hardware Reference (pp. 169-170) describes the two registers
// but not the chip's commands. Those come from watching ROM 3 talk to
// it. Looks like the ROM sends one transaction for each byte it reads
// or writes:
//
//   - CLOCKCTL $A0 with each byte it writes: the command, then (for
//     battery RAM) the address, then the data for a write
//   - CLOCKCTL $E0 to read the data byte back into CLOCKDATA
//   - CLOCKCTL with bit 5 clear ($00 or $40) to end the transaction
//
// So bit 5 being set means the chip is selected. The book says the
// program sets bit 5 after the last byte, but ROM 3 clears it, and
// this follows the emperical evidence. The book must be wrong.
//
// The command byte, where bit 7 is set for a read. ROM 3 used all of
// these at boot and in the Control Panel:
//
//   z0000001  seconds, bits 0-7 (byte 0)
//   z0000101  seconds, byte 1
//   z0001001  seconds, byte 2
//   z0001101  seconds, byte 3
//   z0111aaa  battery RAM: aaa is the top 3 bits of the address, and
//             the next byte is 0bbbbb00 with the low 5
//   00110001  the test register (the ROM writes $00)
//   00110111  the write-protect register (the ROM writes $55)
//
// What the write-protect register does is a guess, since the ROM only
// ever turns it off: bit 7 set probably protects the seconds and
// battery RAM, and we take $35 to be the same register as $37?  This
// ignores the test register.
//
// The seconds count from midnight on January 1, 1904, in local time.
// We keep them as an offset from the host's clock, so the clock runs
// with the host's time even when the emulator is paused, and a time set
// from the Control Panel stays set until the emulator quits.
//
// FIXME: any other command goes to unhandledCommand, including the
// short battery RAM forms other machines with this chip use, which
// ROM 3 doesn't. Every transfer finishes immediately, where the real
// chip obviously takes some time...

// CLOCKCTL ($C034), Hardware Reference p. 170, Table 7-16
#define RTC_START    0x80   // starts a transfer; reads 0 when it's done
#define RTC_READ     0x40   // the transfer is a read from the chip
#define RTC_SELECT   0x20   // the chip is selected (see above)
#define RTC_CTLBITS  0x70   // what we keep (bit 4 is reserved)

// Seconds from midnight, January 1, 1904 to midnight, January 1, 1970
#define RTC_EPOCH_1970 2082844800LL

class GSRTC {
 public:
  GSRTC();

  // RESET ends any transaction. The time and battery RAM are left alone,
  // since the battery keeps them.
  void Reset();

  uint8_t readData() { return data; }
  void writeData(uint8_t v) { data = v; }
  uint8_t readControl() { return control; }
  void writeControl(uint8_t v);   // just bits 7-4

  // The chip's seconds count
  uint32_t seconds();
  void setSeconds(uint32_t s);

  // The host's local time. When testNow is 0 or more, we use it in
  // place of the host's clock.
  int64_t hostSeconds();
  int64_t testNow;

  uint8_t bram[256];
  bool writeProtect;

  void (*unhandledCommand)(uint8_t cmd);

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

 protected:
  void transfer(bool isRead);
  void command(uint8_t cmd);

  enum { IDLE, ADDRESS, DATA, DONE } state;
  enum { SECONDS, TEST, PROTECT, BRAM } target;
  bool cmdRead;
  uint8_t index;      // the seconds byte, or the battery RAM address
  uint8_t data;
  uint8_t control;
  int64_t offset;     // the chip's seconds minus hostSeconds()
};

#endif
