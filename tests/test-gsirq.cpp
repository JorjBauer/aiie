// test-gsirq: the IIgs's interrupt sources and the ADB mouse.
//
// Runs ROM-less. We tick GSMMU's clock a line at a time and check each
// source's status bit, its enable, how it's cleared, and the IRQ line:
//
//   VBL and the quarter-second interrupt: INTEN ($C041), INTFLAG
//     ($C046), and $C047 (Firmware Reference pp. 286-288)
//   the scan-line and one-second interrupts: VGCINT ($C023) and $C032
//     (Hardware Reference pp. 58-61)
//   the ADB GLU's keyboard, data, and mouse interrupts, the Mouse Data
//     register ($C024), and the Desk Manager keys (Hardware Reference
//     pp. 130-133, Firmware Reference pp. 196 and 280)
//
// Then a 65816 runs a WAI loop, to check that the IRQ is handled and
// that the clock keeps moving while it waits.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <vector>

#include "cpu816.h"
#include "iigs/gsmmu.h"

static GSMMU mmu;
static Cpu816 cpu;
static int failures = 0;

#define LINE_TICKS (65 * 14)
#define FRAME_TICKS (262 * LINE_TICKS)

static void check(const char *what, bool ok)
{
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static void checkByte(const char *what, uint8_t got, uint8_t want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: $%02X, wanted $%02X\n", what, got, want);
    failures++;
  }
}

// The I/O page, through bank $E0
static uint8_t io(uint8_t reg)
{
  return mmu.read(0xE0C000 | reg, B816_DATA);
}

static void setIO(uint8_t reg, uint8_t v)
{
  mmu.write(0xE0C000 | reg, v, B816_DATA);
}

// Moves the clock to tick t with no CPU
static void runTo(int64_t t)
{
  while (mmu.ticks < t)
    mmu.idle(t);
}

// The tick where line l of this frame starts
static int64_t thisFrameLine(int l)
{
  return (mmu.ticks / FRAME_TICKS) * FRAME_TICKS + (int64_t)l * LINE_TICKS;
}

// The tick where line l of the frame after this one starts
static int64_t nextFrameLine(int l)
{
  int64_t frame = mmu.ticks / FRAME_TICKS + 1;
  return frame * FRAME_TICKS + (int64_t)l * LINE_TICKS;
}

static void testVBL()
{
  setIO(0x41, 0);
  runTo(nextFrameLine(193));
  check("VBL: nothing with INTEN off", !(io(0x46) & INT_VBL));

  setIO(0x41, INT_VBL);
  runTo(nextFrameLine(191) + LINE_TICKS - 20);
  check("VBL: not yet at the end of line 191", !(io(0x46) & INT_VBL));
  check("VBL: the IRQ line is clear", !(mmu.irqSources() & GSIRQ_VBL));
  runTo(mmu.ticks + 20);
  uint8_t f = io(0x46);
  check("VBL: INTFLAG bit 3 set as line 192 starts", f & INT_VBL);
  check("VBL: $C019 agrees it's the blank", io(0x19) & 0x80);
  check("VBL: the IRQ line is held", mmu.irqSources() & GSIRQ_VBL);

  runTo(mmu.ticks + 5 * LINE_TICKS);
  check("VBL: INTFLAG stays set until cleared", io(0x46) & INT_VBL);
  setIO(0x47, 0);
  check("VBL: a write to $C047 clears it", !(io(0x46) & INT_VBL));
  check("VBL: and lets go of the IRQ line", !mmu.irqSources());

  runTo(nextFrameLine(193));
  check("VBL: set again the next frame", io(0x46) & INT_VBL);
  io(0x47);
  check("VBL: a read of $C047 clears it too", !(io(0x46) & INT_VBL));

  // System 6's loader: a VBL that lands just before INTEN goes off
  // stays in INTFLAG, but stops holding the IRQ line
  runTo(nextFrameLine(193));
  setIO(0x41, 0);
  check("VBL: INTEN off leaves the flag set", io(0x46) & INT_VBL);
  check("VBL: but lets go of the IRQ line", !mmu.irqSources());

  setIO(0x41, 0);
  io(0x47);
}

// Every 16th VBL (0.26667 seconds, Firmware Reference p. 180)
static void testQuarterSecond()
{
  setIO(0x41, INT_QSEC);
  int got = 0;
  int firstGap = -1, gap = 0, lastAt = -1;
  for (int frame = 0; frame < 64; frame++) {
    runTo(nextFrameLine(193));
    if (io(0x46) & INT_QSEC) {
      got++;
      if (lastAt >= 0 && firstGap < 0) firstGap = frame - lastAt;
      if (lastAt >= 0) gap = frame - lastAt;
      lastAt = frame;
      check("quarter-second: holds the IRQ line",
            mmu.irqSources() == GSIRQ_QSEC);
      setIO(0x47, 0);
    }
  }
  if (got == 4)
    printf("ok   quarter-second: 4 in 64 frames\n");
  else {
    printf("FAIL quarter-second: %d in 64 frames, wanted 4\n", got);
    failures++;
  }
  check("quarter-second: 16 frames apart", firstGap == 16 && gap == 16);
  check("quarter-second: $C047 cleared it", !(io(0x46) & INT_QSEC));
  setIO(0x41, 0);
}

// VGCINT without the one-second status, which can come due at any time
static uint8_t vgc()
{
  return io(0x23) & ~VGC_SECOND;
}

static void testScanLine()
{
  uint8_t *scb = mmu.slowRam + 0x19D00;
  memset(scb, 0, 200);
  scb[10] = 0x40;
  setIO(0x29, 0xC1);   // super hires on
  setIO(0x23, VGC_SCANEN);
  setIO(0x32, 0x9F);   // and nothing pending

  runTo(nextFrameLine(10) + LINE_TICKS - 20);
  check("scan line: nothing during line 10's picture",
        !(vgc() & VGC_SCAN));
  runTo(mmu.ticks + 20);
  uint8_t v = vgc();
  checkByte("scan line: status, VGC bit, and enable once line 10 ends", v,
            VGC_INT | VGC_SCAN | VGC_SCANEN);
  check("scan line: holds the IRQ line", mmu.irqSources() & GSIRQ_SCAN);

  setIO(0x23, 0);
  checkByte("scan line: with the enable off, the status stays but bit 7 "
            "goes", vgc(), VGC_SCAN);
  check("scan line: and the IRQ line goes", !mmu.irqSources());
  setIO(0x23, VGC_SCANEN | 0x19);   // and the reserved bits
  checkByte("scan line: writes change only the enables", vgc(),
            VGC_INT | VGC_SCAN | VGC_SCANEN);

  setIO(0x32, 0xFF);
  check("scan line: writing 1 to $C032 bit 5 changes nothing",
        vgc() & VGC_SCAN);
  setIO(0x32, 0xDF);
  checkByte("scan line: writing 0 to $C032 bit 5 clears it", vgc(),
            VGC_SCANEN);

  // We're early in the same frame still: the rest of it has no SCBs
  // with bit 6
  runTo(thisFrameLine(201));
  check("scan line: just the line whose SCB has bit 6",
        !(vgc() & VGC_SCAN));

  scb[10] = 0;
  scb[199] = 0x40;
  runTo(nextFrameLine(200) - 20);
  check("scan line: line 199 not before it ends", !(vgc() & VGC_SCAN));
  runTo(mmu.ticks + 20);
  check("scan line: line 199", vgc() & VGC_SCAN);
  setIO(0x32, 0xDF);

  scb[10] = 0x40;
  setIO(0x29, 0x41);   // super hires off
  runTo(nextFrameLine(12));
  check("scan line: none without super hires", !(vgc() & VGC_SCAN));

  scb[10] = scb[199] = 0;
  setIO(0x23, 0);
  setIO(0x29, 0x01);
}

static void testOneSecond()
{
  setIO(0x32, 0xBF);
  int64_t start = mmu.ticks;
  int got = 0;
  while (mmu.ticks < start + 3 * 14318180LL) {
    runTo(mmu.ticks + LINE_TICKS);
    if (io(0x23) & VGC_SECOND) {
      got++;
      setIO(0x32, 0xBF);
    }
  }
  if (got == 3)
    printf("ok   one second: 3 in 3 seconds\n");
  else {
    printf("FAIL one second: %d in 3 seconds\n", got);
    failures++;
  }

  // Wait for the next one with it enabled
  setIO(0x23, VGC_SECONDEN);
  while (!(io(0x23) & VGC_SECOND))
    runTo(mmu.ticks + LINE_TICKS);
  checkByte("one second: status, VGC bit, and enable", io(0x23),
            VGC_INT | VGC_SECOND | VGC_SECONDEN);
  check("one second: holds the IRQ line", mmu.irqSources() & GSIRQ_SECOND);
  setIO(0x32, 0xBF);
  checkByte("one second: writing 0 to $C032 bit 6 clears it", io(0x23),
            VGC_SECONDEN);
  setIO(0x23, 0);
}

static void testADB()
{
  // Keyboard
  setIO(0x27, ADBST_KEYINT);
  check("ADB keyboard: no key, no IRQ", !mmu.irqSources());
  mmu.adb.keyDown('A', false);
  check("ADB keyboard: a key holds the IRQ line",
        mmu.irqSources() == GSIRQ_ADBKEY);
  io(0x00);
  check("ADB keyboard: reading $C000 lets go", !mmu.irqSources());
  mmu.adb.keyUp();
  io(0x10);
  mmu.adb.keyDown('B', false);
  io(0x27);
  check("ADB keyboard: so does reading $C027", !mmu.irqSources());
  mmu.adb.keyUp();
  io(0x10);
  setIO(0x27, 0);

  // A reply to a command
  setIO(0x27, ADBST_DATAINT);
  setIO(0x26, 0x0D);   // Get Version Number
  check("ADB data: a reply holds the IRQ line",
        mmu.irqSources() == GSIRQ_ADBDATA);
  io(0x26);
  check("ADB data: reading $C026 lets go", !mmu.irqSources());

  // Control-Command-Escape is a status byte, not a keypress
  mmu.adb.setModifiers(ADBMOD_CONTROL | ADBMOD_COMMAND);
  mmu.adb.keyDown(0x1B, false);
  mmu.adb.keyUp();
  mmu.adb.setModifiers(0);
  check("Desk Manager keys: hold the IRQ line",
        mmu.irqSources() == GSIRQ_ADBDATA);
  checkByte("Desk Manager keys: the status byte", io(0x26), 0x20);
  check("Desk Manager keys: no key in $C000", !(io(0x00) & 0x80));

  // Held down, the host repeats the keys; that's still one press
  mmu.adb.setModifiers(ADBMOD_CONTROL | ADBMOD_COMMAND);
  mmu.adb.keyDown(0x1B, false);
  mmu.adb.keyDown(0x1B, false);
  mmu.adb.keyDown(0x1B, false);
  io(0x26);
  check("Desk Manager keys: one status byte while they're held",
        !mmu.irqSources());
  mmu.adb.keyUp();
  mmu.adb.keyDown(0x1B, false);
  check("Desk Manager keys: another once they're let go",
        mmu.irqSources() == GSIRQ_ADBDATA);
  io(0x26);
  mmu.adb.keyUp();
  mmu.adb.setModifiers(0);
  setIO(0x27, 0);
}

// One poll of the mouse, at the next VBL
static void poll()
{
  runTo(nextFrameLine(193));
}

static void testMouse()
{
  poll();
  check("mouse: nothing to say, nothing in $C024", !(io(0x27) & 0x80));

  mmu.adb.mouseMove(5, -3);
  mmu.adb.mouseButton(true);
  check("mouse: nothing until the microcontroller polls",
        !(io(0x27) & 0x80));
  poll();
  check("mouse: no IRQ with its enable off", !mmu.irqSources());
  checkByte("mouse: $C027 says full, X next", io(0x27) & 0x82, 0x80);
  checkByte("mouse: X first, button bit up", io(0x24), 0x85);
  checkByte("mouse: $C027 says Y next", io(0x27) & 0x82, 0x82);
  checkByte("mouse: then Y, with the button down", io(0x24), 0x7D);
  checkByte("mouse: $C027 says empty", io(0x27) & 0x82, 0x00);

  poll();
  check("mouse: no change, nothing new", !(io(0x27) & 0x80));
  mmu.adb.mouseButton(false);
  poll();
  io(0x24);
  checkByte("mouse: a button change alone is sent", io(0x24), 0x80);

  mmu.adb.mouseMove(100, -64);
  poll();
  checkByte("mouse: X is held to 63", io(0x24), 0xBF);
  checkByte("mouse: Y is held to -63, not -64", io(0x24), 0xC1);
  poll();
  checkByte("mouse: the rest of X comes next", io(0x24), 0x80 | 37);
  checkByte("mouse: the rest of Y comes next", io(0x24), 0xFF);

  mmu.adb.mouseMove(1, 0);
  poll();
  mmu.adb.mouseMove(2, 0);
  poll();
  checkByte("mouse: a full register waits to be read", io(0x24), 0x81);
  io(0x24);
  poll();
  checkByte("mouse: then the motion since", io(0x24), 0x82);
  io(0x24);

  setIO(0x27, ADBST_MOUSEINT);
  mmu.adb.mouseMove(0, 1);
  poll();
  check("mouse: with its enable, holds the IRQ line",
        mmu.irqSources() == GSIRQ_ADBMOUSE);
  io(0x24);
  check("mouse: still held after the X read",
        mmu.irqSources() == GSIRQ_ADBMOUSE);
  io(0x24);
  check("mouse: lets go after the Y read", !mmu.irqSources());
  setIO(0x27, 0);
}

static void testINTFLAG()
{
  setIO(0x5E, 0);
  check("INTFLAG: AN3 clear with double hires on", !(io(0x46) & INTFLAG_AN3));
  setIO(0x5F, 0);
  check("INTFLAG: AN3 set with it off", io(0x46) & INTFLAG_AN3);

  // DOC register $E0 reads with bit 7 set: no oscillator has interrupted
  // (Hardware Reference p. 109)
  setIO(0x3C, 0x00);
  setIO(0x3E, 0xE0);
  io(0x3D);   // the first read is the last byte latched
  checkByte("DOC: the Oscillator Interrupt register", io(0x3D) & 0x80, 0x80);
}

// The 65816 in emulation mode: CLI, then WAI in a loop, counting wakes
// at $3002. The IRQ handler counts at $3000 and clears VBL.
static void testCPU()
{
  std::vector<uint8_t> rom(4 * 0x10000, 0);
  uint8_t *ff = &rom[0x30000];
  ff[0xFFFC] = 0x00; ff[0xFFFD] = 0x10;   // RESET: $1000
  ff[0xFFFE] = 0x00; ff[0xFFFF] = 0x20;   // IRQ/BRK: $2000
  mmu.loadROM(&rom[0], rom.size());

  static const uint8_t prog[] = {
    0x58,               // CLI
    0xCB,               // WAI
    0xEE, 0x02, 0x30,   // INC $3002
    0x80, 0xFA,         // BRA the WAI
  };
  static const uint8_t handler[] = {
    0xEE, 0x00, 0x30,   // INC $3000
    0xAD, 0x46, 0xC0,   // LDA $C046
    0x8D, 0x01, 0x30,   // STA $3001
    0xAD, 0x47, 0xC0,   // LDA $C047
    0x40,               // RTI
  };
  memcpy(mmu.fastRam + 0x1000, prog, sizeof(prog));
  memcpy(mmu.fastRam + 0x2000, handler, sizeof(handler));
  mmu.fastRam[0x3000] = mmu.fastRam[0x3001] = mmu.fastRam[0x3002] = 0;

  cpu.SetBus(&mmu);
  mmu.setCpu(&cpu);
  cpu.Reset();
  setIO(0x41, INT_VBL);

  int64_t end = mmu.ticks + 10 * FRAME_TICKS;
  long steps = 0;
  while (mmu.ticks < end && steps < 10000000) {
    if (cpu.stopped || (cpu.waiting && !cpu.irqPending && !cpu.nmiPending))
      mmu.idle(end);
    else
      cpu.step();
    steps++;
  }
  uint8_t irqs = mmu.fastRam[0x3000];
  if (irqs == 10)
    printf("ok   CPU: 10 VBL IRQs in 10 frames\n");
  else {
    printf("FAIL CPU: %d VBL IRQs in 10 frames\n", irqs);
    failures++;
  }
  checkByte("CPU: each one woke the WAI", mmu.fastRam[0x3002], irqs);
  check("CPU: INTFLAG in the handler shows VBL and the IRQ line",
        (mmu.fastRam[0x3001] & (INT_VBL | INTFLAG_IRQ)) ==
        (INT_VBL | INTFLAG_IRQ));
  check("CPU: the line is clear after the handler", !cpu.irqPending);
  setIO(0x41, 0);
}

int main()
{
  testVBL();
  testQuarterSecond();
  testScanLine();
  testOneSecond();
  testADB();
  testMouse();
  testINTFLAG();
  testCPU();

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
