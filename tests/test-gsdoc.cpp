// test-gsdoc: the Ensoniq DOC and the sound GLU
//
// Most of this runs a DOC5503 by itself, so we can step it exactly one
// pass at a time. The rest goes through GSMMU's sound GLU ($C03C-$C03F)
// and its IRQ line. The rules are from the Apple IIgs Hardware
// Reference, chapter 5, and Ensoniq's 5503 data sheet. Runs ROM-less.

#include <stdio.h>
#include <string.h>

#include "cpu816.h"
#include "iigs/gsmmu.h"
#include "iigs/doc5503.h"

static int failures = 0;

static void expect(const char *what, int got, int want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: %d ($%X), wanted %d ($%X)\n", what, got, got, want, want);
    failures++;
  }
}

static void expectNear(const char *what, double got, double want, double slop)
{
  if (got >= want - slop && got <= want + slop) {
    printf("ok   %s (%.2f)\n", what, got);
  } else {
    printf("FAIL %s: %.2f, wanted %.2f +/- %.2f\n", what, got, want, slop);
    failures++;
  }
}

// One pass with the oscillator count at E1 = 2n - 2 is n + 2 slots of
// 16 ticks
static int64_t passTicks(int n) { return (n + 2) * 16; }

static void setOsc(DOC5503 *d, int i, uint16_t freq, uint8_t vol,
                   uint8_t page, uint8_t sizeReg, uint8_t ctl)
{
  d->write(0x00 + i, freq & 0xFF);
  d->write(0x20 + i, freq >> 8);
  d->write(0x40 + i, vol);
  d->write(0x80 + i, page);
  d->write(0xC0 + i, sizeReg);
  d->write(0xA0 + i, ctl);
}

// A table at $1000 where every byte is its offset with bit 0 set, so
// there's no 0 to stop on
static void rampTable(DOC5503 *d)
{
  for (int j = 0; j < 256; j++)
    d->ram[0x1000 + j] = j | 1;
}

static void testOneShot()
{
  DOC5503 d;
  rampTable(&d);
  int64_t p = passTicks(1);
  // F = $1000 steps a 256-byte table at resolution 0 in 2^17 / $1000 =
  // 32 passes, 8 bytes a pass
  setOsc(&d, 0, 0x1000, 0x80, 0x10, 0x00, 0x02 | 0x08);   // one shot, IE
  d.run(5 * p);
  expect("one shot: data after 5 passes", d.read(0x60), 41);
  d.run(31 * p);
  expect("one shot: running after 31 passes", d.read(0xA0) & 1, 0);
  expect("one shot: no IRQ yet", d.irq(), 0);
  d.run(32 * p);
  expect("one shot: halted after 32", d.read(0xA0) & 1, 1);
  expect("one shot: IRQ", d.irq(), 1);
  expect("$E0: oscillator 0", d.read(0xE0), 0x41);
  expect("reading $E0 clears the IRQ", d.irq(), 0);
  expect("$E0 with nothing pending", d.read(0xE0) & 0x80, 0x80);
}

static void testFreeRun()
{
  DOC5503 d;
  rampTable(&d);
  int64_t p = passTicks(1);
  // F = $1800: 2^17 / $1800 is 21.3, so it wraps on pass 22 with $1000
  // left over, which is byte 8
  setOsc(&d, 0, 0x1800, 0x80, 0x10, 0x00, 0x00 | 0x08);
  d.run(21 * p);
  expect("free run: no IRQ before the end", d.irq(), 0);
  d.run(22 * p);
  expect("free run: IRQ at the end", d.irq(), 1);
  expect("free run: still running", d.read(0xA0) & 1, 0);
  expect("free run: wraps with the remainder", d.read(0x60), 9);
  d.run(100 * p);
  expect("free run: $E0 once", d.read(0xE0), 0x41);
  expect("free run: then nothing", d.read(0xE0) & 0x80, 0x80);
}

static void testZeroStops()
{
  DOC5503 d;
  rampTable(&d);
  d.ram[0x1000 + 80] = 0;   // pass 10 lands on byte 80
  int64_t p = passTicks(1);
  setOsc(&d, 0, 0x1000, 0x80, 0x10, 0x00, 0x00 | 0x08);
  d.run(9 * p);
  expect("a 0 byte: running before it", d.read(0xA0) & 1, 0);
  d.run(10 * p);
  expect("a 0 byte: halted on it", d.read(0xA0) & 1, 1);
  expect("a 0 byte: IRQ", d.irq(), 1);
}

static void testSwap()
{
  DOC5503 d;
  rampTable(&d);
  d.write(0xE1, 2);   // two oscillators
  int64_t p = passTicks(2);
  setOsc(&d, 0, 0x1000, 0x80, 0x10, 0x00, 0x06);
  setOsc(&d, 1, 0x1000, 0x80, 0x10, 0x00, 0x06 | 0x01);
  d.run(32 * p);
  expect("swap: the even one halts", d.read(0xA0) & 1, 1);
  expect("swap: the odd one starts", d.read(0xA1) & 1, 0);
  d.run(64 * p);
  expect("swap: and back", d.read(0xA0) & 1, 0);
  expect("swap: the odd one halts", d.read(0xA1) & 1, 1);
}

static void testLateIE()
{
  DOC5503 d;
  rampTable(&d);
  int64_t p = passTicks(1);
  setOsc(&d, 0, 0x1000, 0x80, 0x10, 0x00, 0x02);   // one shot, no IE
  d.run(40 * p);
  expect("IE off: no IRQ", d.irq(), 0);
  expect("IE off: nothing in $E0", d.read(0xE0) & 0x80, 0x80);
  d.write(0xA0, 0x02 | 0x08 | 0x01);
  expect("IE turned on: the stored IRQ", d.irq(), 1);
  expect("IE turned on: $E0", d.read(0xE0), 0x41);
}

static void testCountAndReset()
{
  DOC5503 d;
  rampTable(&d);
  d.write(0xE1, 0x3E);   // all 32
  expect("$E1 reads back with its unused bits set", d.read(0xE1), 0xFF);
  int64_t p = passTicks(32);   // 544 ticks, 26.3kHz
  setOsc(&d, 0, 0x1000, 0x80, 0x10, 0x00, 0x02 | 0x08);
  d.run(31 * p);
  expect("32 oscillators: running after 31 passes", d.read(0xA0) & 1, 0);
  d.run(32 * p);
  expect("32 oscillators: halted after 32", d.read(0xA0) & 1, 1);

  // Setting the halt bit with M1 set resets the accumulator, so it
  // starts over from the top of the table
  setOsc(&d, 1, 0x1000, 0x80, 0x10, 0x00, 0x00);
  d.run(42 * p);
  d.write(0xA1, 0x02 | 0x01);
  d.write(0xA1, 0x02);
  d.run(43 * p);
  expect("halt with M1 resets the accumulator", d.read(0x61), 9);

  expect("data registers are read-only", (d.write(0x61, 0x55), d.read(0x61)), 9);

  d.Reset();
  expect("Reset: one oscillator", d.read(0xE1), 0xC1);
  expect("Reset: oscillators halted", d.read(0xA5) & 1, 1);
}

// A square wave: the first half of the table high, the rest low
static void testPitch()
{
  DOC5503 d;
  d.write(0xE1, 0x3E);
  d.setVolume(15);
  for (int j = 0; j < 256; j++)
    d.ram[0x2000 + j] = j < 128 ? 0xC0 : 0x40;
  // SR = 894886 / 34, and the output is SR * F / 2^17 (p. 113)
  uint16_t f = 0x0200;
  double want = 894886.0 / 34 * f / 131072;
  setOsc(&d, 0, f, 0xFF, 0x20, 0x00, 0x00);

  int16_t buf[2048];
  int crossings = 0, n = 0, peak = 0;
  int16_t prev = 0;
  int64_t t = 0;
  for (int block = 0; block < 40; block++) {
    t += (int64_t)(2048 * 14318180.0 / 44100);
    d.run(t);
    d.renderToBuffer(buf, 2048);
    if (block < 4)
      continue;   // priming
    for (int i = 0; i < 2048; i++) {
      if (prev < 0 && buf[i] >= 0)
        crossings++;
      if (buf[i] > peak)
        peak = buf[i];
      prev = buf[i];
      n++;
    }
  }
  expectNear("square wave: frequency", crossings * 44100.0 / n, want, 1.0);
  // ($C0 - $80) * 255 / 34 slots, times the gain of 8
  expectNear("square wave: level", peak, 0x40 * 255 / 34 * 8, 8);
}

// Through the bus
static GSMMU mmu;
static uint8_t rd(uint16_t a) { return mmu.read(a, B816_DATA); }
static void wr(uint16_t a, uint8_t v) { mmu.write(a, v, B816_DATA); }
static void gluAddr(uint16_t a) { wr(0xC03E, a & 0xFF); wr(0xC03F, a >> 8); }

static void testGlu()
{
  mmu.Reset();

  // Sound RAM, with the address incrementing
  wr(0xC03C, 0x60);
  gluAddr(0x3000);
  for (int j = 0; j < 4; j++)
    wr(0xC03D, 0xA0 + j);
  expect("auto-increment moved the address", rd(0xC03E) | (rd(0xC03F) << 8), 0x3004);
  gluAddr(0x3000);
  rd(0xC03D);   // the dummy read
  int ok = 1;
  for (int j = 0; j < 4; j++)
    ok &= rd(0xC03D) == 0xA0 + j;
  expect("sound RAM reads back, one read behind", ok, 1);

  // A register, without auto-increment
  wr(0xC03C, 0x00);
  gluAddr(0x20);
  wr(0xC03D, 0x12);
  rd(0xC03D);
  expect("a DOC register reads back, one read behind", rd(0xC03D), 0x12);

  // An interrupt on the IRQ line. Oscillator 0 runs out a 256-byte
  // table of $80s at F = $FFFF in a few passes.
  wr(0xC03C, 0x60);
  gluAddr(0x0000);
  for (int j = 0; j < 256; j++)
    wr(0xC03D, 0x80);
  wr(0xC03C, 0x00);
  const uint8_t setup[][2] = {
    { 0x00, 0xFF }, { 0x20, 0xFF }, { 0x40, 0x00 }, { 0x80, 0x00 },
    { 0xC0, 0x00 }, { 0xA0, 0x02 | 0x08 },
  };
  for (unsigned k = 0; k < sizeof(setup) / sizeof(setup[0]); k++) {
    gluAddr(setup[k][0]);
    wr(0xC03D, setup[k][1]);
  }
  expect("no DOC IRQ yet", (mmu.irqSources() & GSIRQ_DOC) != 0, 0);
  mmu.ticks += 14318180 / 100;
  rd(0xC03C);
  expect("the DOC holds the IRQ line", (mmu.irqSources() & GSIRQ_DOC) != 0, 1);
  gluAddr(0xE0);
  rd(0xC03D);
  expect("$E0 through the GLU", rd(0xC03D), 0x41);
  expect("and the IRQ line is free", (mmu.irqSources() & GSIRQ_DOC) != 0, 0);

  wr(0xC03C, 0x0A);
  expect("$C03C keeps the volume", rd(0xC03C), 0x0A);
}

int main()
{
  testOneShot();
  testFreeRun();
  testZeroStops();
  testSwap();
  testLateIE();
  testCountAndReset();
  testPitch();
  testGlu();

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
