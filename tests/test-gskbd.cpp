// test-gskbd: the IIgs keyboard registers, the paddles on the game
// I/O port, and the speaker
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
#include "globals.h"
#include "physicalspeaker.h"

static GSMMU mmu;
static int failures = 0;

static uint8_t rd(uint16_t a) { return mmu.read(a, B816_DATA); }
static void wr(uint16_t a, uint8_t v) { mmu.write(a, v, B816_DATA); }

static int toggles = 0;
static int64_t toggledAt = -1;
class TestSpeaker : public PhysicalSpeaker {
 public:
  void begin() {}
  void reset() {}
  void toggle(int64_t c) { toggles++; toggledAt = c; }
  void maintainSpeaker(int64_t c, uint64_t microseconds) {}
  void beginMixing() {}
  void mixOutput(uint8_t v) {}
};
static TestSpeaker testSpeaker;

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

  // The paddles (pp. 165-168). The switches: $C060 is switch 3, and
  // $C061-$C063 are 0-2, with Command and Option still on 0 and 1.
  mmu.adb.setModifiers(0);
  mmu.adb.keyUp();
  expect("no switches: $C060-$C063",
         (rd(0xC060) | rd(0xC061) | rd(0xC062) | rd(0xC063)) & 0x80, 0);
  const uint16_t switchAt[4] = { 0xC061, 0xC062, 0xC063, 0xC060 };
  char what[64];
  for (int i = 0; i < 4; i++) {
    mmu.button[i] = true;
    for (int j = 0; j < 4; j++) {
      snprintf(what, sizeof(what), "switch %d down: $%04X", i, switchAt[j]);
      expect(what, rd(switchAt[j]) & 0x80, i == j ? 0x80 : 0);
    }
    mmu.button[i] = false;
  }
  mmu.adb.setModifiers(ADBMOD_COMMAND);
  expect("Command is still switch 0", rd(0xC061) & 0x80, 0x80);
  mmu.adb.setModifiers(0);

  // The paddles: $C070 starts the timers, and paddle n's runs for
  // 11n + 5 slow cycles, so PREAD's count lands on n. Check either side
  // of the end, a cycle in from it.
  const int16_t settings[] = { 0, 1, 100, 127, 255 };
  for (unsigned k = 0; k < sizeof(settings) / sizeof(settings[0]); k++) {
    int16_t n = settings[k];
    for (int p = 0; p < 4; p++)
      mmu.paddle[p] = n;
    for (int p = 0; p < 4; p++) {
      rd(0xC070);
      int64_t start = mmu.ticks;
      mmu.ticks = start + (11 * n + 4) * 14 - 14;
      bool before = rd(0xC064 + p) & 0x80;
      mmu.ticks = start + (11 * n + 6) * 14 - 14;
      bool after = rd(0xC064 + p) & 0x80;
      snprintf(what, sizeof(what), "paddle %d at %d: running, then done", p, n);
      expect(what, (before ? 2 : 0) | (after ? 1 : 0), 2);
    }
  }

  // A write to $C070 starts them too
  mmu.paddle[0] = 50;
  wr(0xC070, 0);
  expect("a write to $C070 starts the timers", rd(0xC064) & 0x80, 0x80);

  // With nothing connected, the timer never stops (p. 167)
  mmu.paddle[1] = GSMMU::NO_PADDLE;
  mmu.button[2] = true;
  mmu.Reset();
  rd(0xC070);
  mmu.ticks += 14318180 / 10;
  expect("no paddle: still running after 100ms", rd(0xC065) & 0x80, 0x80);
  expect("Reset leaves a paddle alone", rd(0xC064) & 0x80, 0);
  expect("Reset leaves a switch alone", rd(0xC063) & 0x80, 0x80);
  mmu.button[2] = false;

  // The speaker: a read or a write of $C030 toggles it (p. 103), and
  // nothing else does
  g_speaker = &testSpeaker;
  toggles = 0;
  rd(0xC031);
  wr(0xC031, 0);
  rd(0xC020);
  expect("other switches don't toggle the speaker", toggles, 0);
  rd(0xC030);
  expect("reading $C030 toggles the speaker", toggles, 1);
  expect("at the cycle it happened", toggledAt == mmu.megaCycles(), 1);
  wr(0xC030, 0);
  expect("so does writing it", toggles, 2);
  g_speaker = NULL;
  rd(0xC030);
  expect("no speaker, no crash", toggles, 2);

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
