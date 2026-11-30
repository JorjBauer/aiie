#ifndef __ADB_H
#define __ADB_H

#include <stdint.h>

// The ADB GLU and its microcontroller, as the 65816 sees them
// through $C026 (Command/Data) and $C027 (Status). We don't run the
// microcontroller's own program (it's an M50740 with 3K of ROM); this
// answers its commands the way the Apple IIgs Firmware Reference
// describes them in chapter 9, which is enough for the ROM to sync
// with it at power-up.
//
// The GLU's registers are in the Apple IIgs Hardware Reference, chapter
// 6, pp. 127-133. The commands are in the Firmware Reference, chapter 9,
// pp. 188-196, with the errata in the Apple II Technical Notes (March
// 1993 Developer CD).
//
// FIXME: no ADB devices yet (no keyboard, no mouse), no interrupts, and
// the microcontroller answers immediately.

// ADB Status register ($C027), Hardware Reference p. 132, Table 6-7
#define ADBST_MOUSEFULL  0x80   // the Mouse Data register is full
#define ADBST_MOUSEINT   0x40   // mouse interrupt enable (read/write)
#define ADBST_DATAFULL   0x20   // the Command/Data register is full
#define ADBST_DATAINT    0x10   // data interrupt enable (read/write)
#define ADBST_KEYFULL    0x08   // the Keyboard Data register is full
#define ADBST_KEYINT     0x04   // keyboard interrupt enable (read/write)
#define ADBST_MOUSEX     0x02   // the mouse register holds X, not Y
#define ADBST_CMDFULL    0x01   // the Command register is full
#define ADBST_WRITABLE   (ADBST_MOUSEINT | ADBST_DATAINT | ADBST_KEYINT)

class ADB {
 public:
  ADB();

  // Back to power-up state, as the Sync command also does
  void Reset();

  uint8_t readData();             // $C026
  void writeCommand(uint8_t v);   // $C026
  uint8_t readStatus();           // $C027
  void writeStatus(uint8_t v);    // $C027

  // Gets each complete command we don't answer yet: the command byte
  // and how many bytes it was in all, data included
  void (*unhandledCommand)(uint8_t cmd, uint8_t len);

  // The microcontroller's version number, which the ROM asks for with
  // Get Version Number ($0D). ROM 3 needs 6 or more (see adb.cpp).
  uint8_t version;

 public:
  // What the Set Modes, Clear Modes and Set Configuration Bytes commands
  // (and Sync) leave behind
  uint8_t modes;
  uint8_t config[3];
  uint8_t syncExtra[4];    // ROM 3's $12 and $13 data (see adb.cpp)

 protected:
  uint8_t commandLength(uint8_t cmd);
  void runCommand();
  void respond(uint8_t v);

  uint8_t status;          // just the writable bits are kept here

  // The command being written, a byte at a time
  uint8_t cmd[10];
  uint8_t cmdLen;          // bytes so far
  uint8_t cmdNeed;         // bytes the command takes in total

  // Bytes waiting for the 65816 to read them from $C026
  uint8_t reply[16];
  uint8_t replyHead, replyCount;
};

#endif
