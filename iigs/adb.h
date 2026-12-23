#ifndef __ADB_H
#define __ADB_H

#include <stdint.h>

// The ADB GLU and its microcontroller, as the 65816 sees them through
// $C026 (Command/Data) and $C027 (Status). We don't run the
// microcontroller's own program (it's an M50740 with 3K of ROM); this
// answers its commands the way the Apple IIgs Firmware Reference
// describes them in chapter 9, which is enough for the ROM to sync
// with it at power-up.
//
// The GLU's registers are in the Apple IIgs Hardware Reference,
// chapter 6, pp. 127-133. The commands are in the Firmware Reference,
// chapter 9, pp. 188-196, with the errata in the Apple II Technical
// Notes (March 1993 Developer CD).
//
// The keyboard is here too, since the microcontroller is what turns
// ADB key codes into ASCII and writes them to the GLU's Keyboard Data
// register ($C000) and Modifier Key register ($C025). The front end
// does the translating, and hands us ASCII and the modifier keys.
//
// Mouse: the microcontroller polls it and writes what it moved to the
// Mouse Data register ($C024). The front end sends us the motion and
// the button info.
//
// FIXME: the microcontroller answers immediately, it sends no SRQ,
// abort, or flush status bytes, and we have no ADB microcontroller
// repeat so the front-end is still driving key repeat rates.

// ADB Status register ($C027), Hardware Reference p. 132, Table 6-7
#define ADBST_MOUSEFULL  0x80   // the Mouse Data register is full
#define ADBST_MOUSEINT   0x40   // mouse interrupt enable (read/write)
#define ADBST_DATAFULL   0x20   // the Command/Data register is full
#define ADBST_DATAINT    0x10   // data interrupt enable (read/write)
#define ADBST_KEYFULL    0x08   // the Keyboard Data register is full
#define ADBST_KEYINT     0x04   // keyboard interrupt enable (read/write)
#define ADBST_MOUSEX     0x02   // the Y byte is next (see adb.cpp)
#define ADBST_CMDFULL    0x01   // the Command register is full
#define ADBST_WRITABLE   (ADBST_MOUSEINT | ADBST_DATAINT | ADBST_KEYINT)

// Modifier Key register ($C025), Hardware Reference p. 130, Table 6-5
#define ADBMOD_COMMAND   0x80
#define ADBMOD_OPTION    0x40
#define ADBMOD_UPDATED   0x20   // the latch changed with no key pressed
#define ADBMOD_KEYPAD    0x10   // the last key was on the keypad
#define ADBMOD_KEYDOWN   0x08   // a key is being held down
#define ADBMOD_CAPSLOCK  0x04
#define ADBMOD_CONTROL   0x02
#define ADBMOD_SHIFT     0x01
// Front end capabilities via setModifiers()
#define ADBMOD_KEYS      (ADBMOD_COMMAND | ADBMOD_OPTION | ADBMOD_CAPSLOCK | \
                          ADBMOD_CONTROL | ADBMOD_SHIFT)

class ADB {
 public:
  ADB();

  // Back to power-up state, as the Sync command also does
  void Reset();

  uint8_t readData();             // $C026
  void writeCommand(uint8_t v);   // $C026
  uint8_t readStatus();           // $C027
  void writeStatus(uint8_t v);    // $C027

  // The keyboard, from the 65816's view
  uint8_t readKeyData();          // $C000
  uint8_t clearStrobe();          // $C010, read or write
  uint8_t keyCode() { return keyData & 0x7F; }   // $C011-$C01F's low bits
  uint8_t readModifiers() { return modifiers; }  // $C025

  // The keyboard, as used from the front end. keyDown() takes the
  // ASCII the key makes, with the modifiers already applied
  // (Control-A is $01).  Calling it again while the key is held is a
  // repeat.
  void keyDown(uint8_t ascii, bool keypad);
  void keyUp();
  void setModifiers(uint8_t m);   // the ADBMOD_KEYS bits
  bool keyWaiting() { return keyData & 0x80; }   // the strobe is set

  // The mouse, used from the 65816: X, then Y (see adb.cpp)
  uint8_t readMouse();            // $C024

  // The mouse, as used from the front end. Motion adds up until the
  // microcontroller next passes it on.
  void mouseMove(int dx, int dy);
  void mouseButton(bool down);

  // The microcontroller's mouse poll. We do it once a frame at VBL.
  void vbl();

  // The registers that are full with their interrupt enabled: the
  // ADBST_MOUSEFULL, ADBST_DATAFULL, and ADBST_KEYFULL bits
  uint8_t irq();

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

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

  // The GLU's keyboard registers. They track the keys the user has
  // depressed, so Reset() and Sync leave them alone.
  uint8_t keyData;         // bit 7 is the strobe
  bool keyFull;            // ADBST_KEYFULL
  uint8_t modifiers;
  bool deskKeysSent;       // Control-Command-Escape, until keyUp()

  // The command being written, a byte at a time
  uint8_t cmd[10];
  uint8_t cmdLen;          // bytes so far
  uint8_t cmdNeed;         // bytes the command takes in total

  // Bytes waiting for the 65816 to read them from $C026
  uint8_t reply[16];
  uint8_t replyHead, replyCount;

  // The Mouse Data register: an X byte and a Y byte, and which one is
  // next. The motion and button the microcontroller hasn't passed on
  // yet are kept across Reset() and Sync, like the keys.
  uint8_t mouseY, mouseX;
  bool mouseFull;          // ADBST_MOUSEFULL
  bool mouseYNext;         // ADBST_MOUSEX (see adb.cpp)
  int pendingX, pendingY;
  bool buttonDown;         // what the user is doing now
  bool buttonSent;         // what the 65816 has been told
};

#endif
