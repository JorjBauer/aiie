// test-gskbd: the IIgs keyboard registers
//
// This presses and releases keys like the front-end (ADB::keyDown(),
// keyUp(), and setModifiers()) and read the registers through the
// bus. The rules are from the Apple IIgs Hardware Reference, chapter
// 6, pp. 125-133. Runs ROM-less.
//
// tests/test-gsrom covers the same keys with ROM 3's code.

#include <stdio.h>

#include "cpu816.h"
#include "iigs/gsmmu.h"

static GSMMU mmu;
static int failures = 0;

static uint8_t rd(uint16_t a) { return mmu.read(a, B816_DATA); }
static void wr(uint16_t a, uint8_t v) { mmu.write(a, v, B816_DATA); }

static void expect(const char *what, uint8_t got, uint8_t want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: $%02X, wanted $%02X\n", what, got, want);
    failures++;
  }
}

int main()
{
  mmu.Reset();
  expect("no key yet: $C000", rd(0xC000), 0x00);
  expect("no key yet: $C027 keyboard full", rd(0xC027) & ADBST_KEYFULL, 0);

  // A key sets the strobe and the keyboard-full bit (pp. 125, 133)
  mmu.adb.keyDown('A', false);
  expect("key down: $C027 keyboard full", rd(0xC027) & ADBST_KEYFULL, ADBST_KEYFULL);
  expect("reading $C027 clears keyboard full", rd(0xC027) & ADBST_KEYFULL, 0);
  mmu.adb.keyDown('A', false);
  expect("key down: $C000 has the strobe", rd(0xC000), 0xC1);
  expect("reading $C000 clears keyboard full", rd(0xC027) & ADBST_KEYFULL, 0);
  expect("reading $C000 leaves the strobe", rd(0xC00F), 0xC1);
  expect("$C025 key held", rd(0xC025) & ADBMOD_KEYDOWN, ADBMOD_KEYDOWN);

  // $C010: any-key-down and the code, and the strobe clears (p. 126)
  expect("$C010 with the key held", rd(0xC010), 0xC1);
  expect("strobe cleared, code kept", rd(0xC000), 0x41);
  expect("$C01A has the code in its low bits", rd(0xC01A) & 0x7F, 0x41);
  mmu.adb.keyUp();
  expect("$C010 with the key up", rd(0xC010), 0x41);
  expect("$C025 key not held", rd(0xC025) & ADBMOD_KEYDOWN, 0);

  // A write anywhere in $C010-$C01F also clears the strobe
  mmu.adb.keyDown('b', false);
  mmu.adb.keyUp();
  wr(0xC01F, 0);
  expect("a write to $C01F clears the strobe", rd(0xC000), 0x62);

  // Modifiers (Table 6-5, p. 130), and Command and Option as the
  // Open Apple and Closed Apple buttons
  mmu.adb.setModifiers(ADBMOD_SHIFT | ADBMOD_CONTROL | ADBMOD_CAPSLOCK);
  expect("$C025 Shift, Control, Caps Lock", rd(0xC025), 0x07);
  expect("$C061 without Command", rd(0xC061) & 0x80, 0);
  expect("$C062 without Option", rd(0xC062) & 0x80, 0);
  mmu.adb.setModifiers(ADBMOD_COMMAND);
  expect("$C025 Command", rd(0xC025), 0x80);
  expect("$C061 with Command", rd(0xC061) & 0x80, 0x80);
  expect("$C062 with just Command", rd(0xC062) & 0x80, 0);
  mmu.adb.setModifiers(ADBMOD_OPTION);
  expect("$C025 Option", rd(0xC025), 0x40);
  expect("$C062 with Option", rd(0xC062) & 0x80, 0x80);
  mmu.adb.setModifiers(ADBMOD_KEYDOWN | ADBMOD_KEYPAD);   // not ours to set
  expect("setModifiers can't set key-held or keypad", rd(0xC025), 0x00);

  // The keypad bit follows the last key
  mmu.adb.keyDown('5', true);
  expect("$C025 keypad key", rd(0xC025) & ADBMOD_KEYPAD, ADBMOD_KEYPAD);
  mmu.adb.keyDown('5', false);
  expect("$C025 then a main key", rd(0xC025) & ADBMOD_KEYPAD, 0);
  mmu.adb.keyUp();
  rd(0xC010);

  // Held keys are the keyboard's state, not the microcontroller's, so
  // the RESET line and a Sync leave them alone. The ROM needs to see
  // Command held through Control-Reset for a cold start (Firmware
  // Reference p. 112).
  mmu.adb.setModifiers(ADBMOD_COMMAND | ADBMOD_CONTROL);
  mmu.adb.keyDown('Z', false);
  mmu.Reset();
  expect("after Reset: $C061 Command", rd(0xC061) & 0x80, 0x80);
  const uint8_t sync[] = { 0x07, 0, 0, 0, 0, 0, 0, 0, 0 };
  for (unsigned i = 0; i < sizeof(sync); i++)
    wr(0xC026, sync[i]);
  expect("after Sync: $C025", rd(0xC025), 0x8A);
  expect("after Sync: $C010", rd(0xC010), 0xDA);

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
