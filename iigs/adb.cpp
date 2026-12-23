#include <stdio.h>
#include <string.h>

#include "adb.h"
#include "globals.h"
#include "serialize.h"

#define ADBMAGIC 0xAD

ADB::ADB()
{
  unhandledCommand = 0;
  // Experimentally found: neither the Firmware Reference nor the
  // Toolbox Reference (pp. 3-17, ReadKeyMicroData) gives the version,
  // but ROM 3 stops with fatal error $0911 for anything below 6 and
  // boots with 6 or more.
  version = 0x06;
  keyData = 0;
  keyFull = false;
  modifiers = 0;
  pendingX = pendingY = 0;
  buttonDown = buttonSent = false;
  deskKeysSent = false;
  Reset();
}

// Sync, $07: "the microcontroller resets itself to its internal
// power-up state and then resets all ADB devices" (Firmware Reference
// p. 191)
void ADB::Reset()
{
  modes = 0;
  memset(config, 0, sizeof(config));
  memset(syncExtra, 0, sizeof(syncExtra));
  status = 0;
  cmdLen = cmdNeed = 0;
  replyHead = replyCount = 0;
  mouseY = mouseX = 0x80;
  mouseFull = mouseYNext = false;
}

// How many bytes each command is, the command byte included, from the
// Firmware Reference pp. 188-195.
uint8_t ADB::commandLength(uint8_t c)
{
  if (c >= 0xC0) return 1;   // Poll Device (Talk)
  // Transmit Two Bytes: p. 195 calls it "a 1-byte command", but the ADB
  // Listen it sends carries two bytes, and ROM 3 writes them right after
  // it ($B3 $03 $01 at power-up, then Clear Modes)
  if (c >= 0x80) return 3;
  if (c >= 0x50) return 1;   // Enable SRQ, Flush Device, Disable SRQ
  // Transmit num Bytes, $49-$4F: the command, an ADB command, and num+1
  // data bytes (p. 194, which calls this "a 3- to 9-byte command", though
  // num+1 is 2 to 8)
  if (c >= 0x49 && c <= 0x4F) return 2 + ((c & 7) + 1);
  switch (c) {
  case 0x01: return 1;   // Abort
  case 0x02: return 1;   // Reset Keyboard Microcontroller
  case 0x03: return 1;   // Flush Keyboard Buffer
  case 0x04: return 2;   // Set Modes
  case 0x05: return 2;   // Clear Modes
  case 0x06: return 4;   // Set Configuration Bytes
  // Sync is the modes byte and the three configuration bytes on p. 191.
  // ROM 3 sends four more: right after Sync it sends $12 $20 $26 and $13
  // $2D $2D, and those are the same four bytes. So on ROM 3, Sync also
  // carries the data for $12 and $13.
  case 0x07: return 9;
  case 0x08: return 3;   // Write Microcontroller Memory
  case 0x09: return 3;   // Read Microcontroller Memory
  case 0x0A: return 1;   // Read Modes Byte
  case 0x0B: return 1;   // Read Configuration Bytes
  case 0x0C: return 1;   // Read and Clear Error Byte
  case 0x0D: return 1;   // Get Version Number
  case 0x0E: return 1;   // Read Available Character Sets
  case 0x0F: return 1;   // Read Available Keyboard Layouts
  case 0x10: return 1;   // Reset the System
  case 0x11: return 2;   // Send ADB Keycode
  // Not in the book: ROM 3 sends each with two data bytes; we don't know
  // what they set. The 1MB IIgs's microcontroller has settings the first
  // one doesn't, e.g. the finer mouse tracking and the keyboard mouse in
  // the ROM 3 Control Panel (Tech Note #26, ROM Revision Summary), so
  // they're probably those.
  case 0x12: return 3;
  case 0x13: return 3;
  case 0x40: return 1;   // Reset ADB
  case 0x48: return 2;   // Receive Bytes
  }
  return 0;
}

// The Command/Data register: "To send a command to a device on the bus,
// write the command byte to this register" (Hardware Reference p. 128).
void ADB::writeCommand(uint8_t v)
{
  if (cmdLen == 0) {
    cmdNeed = commandLength(v);
    if (cmdNeed == 0) {
      if (unhandledCommand) unhandledCommand(v, 1);
      return;
    }
  }
  cmd[cmdLen++] = v;
  if (cmdLen == cmdNeed) {
    runCommand();
    cmdLen = 0;
  }
}

void ADB::respond(uint8_t v)
{
  if (replyCount == sizeof(reply)) return;
  reply[(replyHead + replyCount) % sizeof(reply)] = v;
  replyCount++;
}

void ADB::runCommand()
{
  uint8_t c = cmd[0];
  switch (c) {
  case 0x01:   // Abort: anything we owed the 65816 is dropped
    replyHead = replyCount = 0;
    return;
  case 0x02:   // Reset Keyboard Microcontroller
  case 0x03:   // Flush Keyboard Buffer (we have none)
    return;
  case 0x04:
    modes |= cmd[1];
    return;
  case 0x05:
    modes &= ~cmd[1];
    return;
  case 0x06:
    memcpy(config, &cmd[1], 3);
    return;
  case 0x07:
    Reset();
    modes = cmd[1];
    memcpy(config, &cmd[2], 3);
    memcpy(syncExtra, &cmd[5], 4);
    return;
  case 0x12:
    memcpy(&syncExtra[0], &cmd[1], 2);
    return;
  case 0x13:
    memcpy(&syncExtra[2], &cmd[1], 2);
    return;
  case 0x0A:
    respond(modes);
    return;
  case 0x0B:
    // FIXME: p. 192 lists these as addresses, then layout, then repeat.
    // The Toolbox Reference's ReadKeyMicroData (p. 3-17) lists them the
    // other way round. We follow the Firmware Reference until the ROM
    // says otherwise.
    respond(config[0]);
    respond(config[1]);
    respond(config[2]);
    return;
  case 0x0C:   // Read and Clear Error Byte: we never have one
    respond(0);
    return;
  case 0x0D:
    respond(version);
    return;
  }
  // FIXME: Disable SRQ ($70-$7F), Transmit Two Bytes ($80-$BF) and
  // the like are for ADB devices, which we don't have, so there's
  // nothing to do for them yet. Anything that returns bytes (Read
  // Microcontroller Memory, the character set and layout lists, Poll
  // Device) we don't answer at all, so the harness can show us when
  // the ROM wants one.
  if (c >= 0x50 && c < 0xC0)
    return;
  if (unhandledCommand) unhandledCommand(c, cmdLen);
}

// "All registers except the status registers have a status flag that is
// set to 1 when the register is written to, and cleared to 0 when the
// register is read" (Hardware Reference p. 127). Here the
// microcontroller is what writes the Command/Data register, a byte at a
// time from the reply queue.
uint8_t ADB::readData()
{
  if (replyCount == 0)
    return 0;   // FIXME: what does an empty register read as?
  uint8_t v = reply[replyHead];
  replyHead = (replyHead + 1) % sizeof(reply);
  replyCount--;
  return v;
}

// Hardware Reference p. 132, Table 6-7. The Command register is never
// full, since we take each byte as it's written; the data-full bit is
// set while there's a reply to read. Reading the status also clears the
// keyboard-full bit (p. 133).
uint8_t ADB::readStatus()
{
  uint8_t v = status | (replyCount ? ADBST_DATAFULL : 0) |
    (keyFull ? ADBST_KEYFULL : 0) | (mouseFull ? ADBST_MOUSEFULL : 0) |
    (mouseYNext ? ADBST_MOUSEX : 0);
  keyFull = false;
  return v;
}

void ADB::writeStatus(uint8_t v)
{
  status = v & ADBST_WRITABLE;
}

// Each of the three interrupt enables goes with one full bit (p. 132)
uint8_t ADB::irq()
{
  uint8_t v = 0;
  if (mouseFull && (status & ADBST_MOUSEINT)) v |= ADBST_MOUSEFULL;
  if (replyCount && (status & ADBST_DATAINT)) v |= ADBST_DATAFULL;
  if (keyFull && (status & ADBST_KEYINT)) v |= ADBST_KEYFULL;
  return v;
}

// "Read this register only twice in succession" (p. 130). The
// Hardware Reference says the first read is Y and the second is X,
// but that's wrong. With A2DeskTop on ROM 3, motion in the first byte
// moves the pointer horizontally, and in the second it moves it
// vertically. The Firmware Reference is correct, though (p. 280):
// ADBST_MOUSEX is clear when X is next and set for Y, the opposite of
// the Hardware Reference's Table 6-7, and ROM 3's mouse read
// (FE/B1E1) confirms.
uint8_t ADB::readMouse()
{
  if (!mouseYNext) {
    mouseYNext = true;
    return mouseX;
  }
  mouseYNext = false;
  mouseFull = false;
  return mouseY;
}

void ADB::mouseMove(int dx, int dy)
{
  pendingX += dx;
  pendingY += dy;
}

void ADB::mouseButton(bool down)
{
  buttonDown = down;
}

// Each byte has a button in bit 7 (1 is up) and the motion in bits 6-0,
// in two's complement (p. 131, Table 6-6). The Y byte has the button:
// ROM 3 (FE/B14E) takes "button down" from the second byte's bit 7, and
// a second button from the X byte's, which our mouse doesn't have.
//
// We keep the motion to +/-63: ROM 3 counts a byte with bits 5-0 clear
// as no motion (FE/B116), so it would ignore -64. Motion that doesn't
// fit is caught in the next poll cycle.
static int clampDelta(int *pending)
{
  int d = *pending;
  if (d < -63) d = -63;
  if (d > 63) d = 63;
  *pending -= d;
  return d;
}

void ADB::vbl()
{
  if (mouseFull)
    return;
  if (!pendingX && !pendingY && buttonDown == buttonSent)
    return;
  buttonSent = buttonDown;
  mouseX = 0x80 | (clampDelta(&pendingX) & 0x7F);
  mouseY = (buttonSent ? 0 : 0x80) | (clampDelta(&pendingY) & 0x7F);
  mouseFull = true;
  mouseYNext = false;
}

// "The low-order seven bits of the byte at the keyboard data location
// contain the character code; the high-order bit of this byte is the
// strobe bit" (Hardware Reference p. 125). Reading it clears the
// keyboard-full status bit (p. 133), not the strobe.
uint8_t ADB::readKeyData()
{
  keyFull = false;
  return keyData;
}

// "It remains high until you reset it by reading or writing at
// location $C010. This location is a combination flag and soft
// switch; the flag tells whether any key is down" (Hardware Reference
// p. 126). Table 6-4 (p. 129) says reading or writing anything from
// $C010 to $C01F will clear it. The GSMMU follows p. 126 and the //e
// instead: a read clears it only at $C010, and a write clears it
// anywhere in $C010-$C01F.
uint8_t ADB::clearStrobe()
{
  keyData &= 0x7F;
  return ((modifiers & ADBMOD_KEYDOWN) ? 0x80 : 0) | keyData;
}

void ADB::keyDown(uint8_t ascii, bool keypad)
{
  // Control-Command-Escape isn't a key: the microcontroller sends the
  // 65816 a status byte with bit 5 set ("Desktop Manager key sequence
  // pressed", Firmware Reference p. 196, Table 9-3) through the
  // Command/Data register, and the interrupt invokes the Desk Manager.
  //
  // FIXME: the other status bytes (abort, the Control-Command-Delete
  // flush, and SRQ)
  if (ascii == 0x1B && (modifiers & ADBMOD_CONTROL) &&
      (modifiers & ADBMOD_COMMAND)) {
    // Only one press, no repeats
    if (!deskKeysSent)
      respond(0x20);
    deskKeysSent = true;
    return;
  }

  keyData = 0x80 | (ascii & 0x7F);
  keyFull = true;
  modifiers |= ADBMOD_KEYDOWN;
  if (keypad)
    modifiers |= ADBMOD_KEYPAD;
  else
    modifiers &= ~ADBMOD_KEYPAD;
  modifiers &= ~ADBMOD_UPDATED;
}

// The any-key-down flag doesn't count the modifier keys (p. 126), so
// the front end calls this only for the keys that emit a character
void ADB::keyUp()
{
  modifiers &= ~ADBMOD_KEYDOWN;
  deskKeysSent = false;
}

// FIXME: when a modifier changes with no other key down, the
// microcontroller sets ADBMOD_UPDATED (p. 130) and, with the keyboard
// interrupt enabled, interrupts. This does neither yet.
void ADB::setModifiers(uint8_t m)
{
  modifiers = (modifiers & ~ADBMOD_KEYS) | (m & ADBMOD_KEYS);
}

bool ADB::Serialize(int8_t fd)
{
  serializeMagic(ADBMAGIC);
  serialize8(modes);
  serialize8(status);
  serialize8(keyData);
  serialize8(keyFull);
  serialize8(modifiers);
  serialize8(deskKeysSent);
  serialize8(cmdLen);
  serialize8(cmdNeed);
  serialize8(replyHead);
  serialize8(replyCount);
  serialize8(mouseY);
  serialize8(mouseX);
  serialize8(mouseFull);
  serialize8(mouseYNext);
  serialize8(buttonDown);
  serialize8(buttonSent);
  serialize32(pendingX);
  serialize32(pendingY);
  for (int i = 0; i < (int)sizeof(config); i++)
    serialize8(config[i]);
  for (int i = 0; i < (int)sizeof(syncExtra); i++)
    serialize8(syncExtra[i]);
  for (int i = 0; i < (int)sizeof(cmd); i++)
    serialize8(cmd[i]);
  for (int i = 0; i < (int)sizeof(reply); i++)
    serialize8(reply[i]);
  serializeMagic(ADBMAGIC);
  return true;

 err:
  return false;
}

bool ADB::Deserialize(int8_t fd)
{
  deserializeMagic(ADBMAGIC);
  deserialize8(modes);
  deserialize8(status);
  deserialize8(keyData);
  deserialize8(keyFull);
  deserialize8(modifiers);
  deserialize8(deskKeysSent);
  deserialize8(cmdLen);
  deserialize8(cmdNeed);
  deserialize8(replyHead);
  deserialize8(replyCount);
  deserialize8(mouseY);
  deserialize8(mouseX);
  deserialize8(mouseFull);
  deserialize8(mouseYNext);
  deserialize8(buttonDown);
  deserialize8(buttonSent);
  deserialize32(pendingX);
  deserialize32(pendingY);
  for (int i = 0; i < (int)sizeof(config); i++)
    deserialize8(config[i]);
  for (int i = 0; i < (int)sizeof(syncExtra); i++)
    deserialize8(syncExtra[i]);
  for (int i = 0; i < (int)sizeof(cmd); i++)
    deserialize8(cmd[i]);
  for (int i = 0; i < (int)sizeof(reply); i++)
    deserialize8(reply[i]);
  if (cmdLen > sizeof(cmd) || cmdNeed > sizeof(cmd) ||
      replyHead > sizeof(reply) || replyCount > sizeof(reply))
    goto err;
  deserializeMagic(ADBMAGIC);
  return true;

 err:
  return false;
}
