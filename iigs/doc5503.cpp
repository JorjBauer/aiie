#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doc5503.h"
#include "gsalloc.h"
#include "globals.h"
#include "serialize.h"

#define DOCMAGIC 0x55

// The register groups (Hardware Reference p. 110, Table 5-4)
#define R_FREQLO  0x00
#define R_FREQHI  0x20
#define R_VOLUME  0x40
#define R_DATA    0x60
#define R_POINTER 0x80
#define R_CONTROL 0xA0
#define R_SIZE    0xC0
#define R_OIR     0xE0
#define R_ENABLE  0xE1
#define R_AD      0xE2

// The Oscillator Control register (p. 112, Table 5-5)
#define CTL_HALT  0x01
#define CTL_M1    0x02
#define CTL_MODE  0x06
#define CTL_IE    0x08
#define MODE_FREE 0x00
#define MODE_ONESHOT 0x02
#define MODE_SYNC 0x04
#define MODE_SWAP 0x06

#define TICKS_PER_SLOT 16
#define MASTER_HZ 14318180.0
#ifdef TEENSYDUINO
#include <AudioStream.h>
// The Teensy's audio library plays at 44117.6Hz. At 44100 we'd fall
// behind it by 17 samples a second, and the ring would run dry and
// stop to prime again every few minutes.
#define SAMPLE_RATE AUDIO_SAMPLE_RATE_EXACT
#else
#define SAMPLE_RATE 44100
#endif
#define TICKS_PER_SAMPLE (MASTER_HZ / SAMPLE_RATE)

// How much to buffer before we start playing: twice a callback's worth
// of a 2048-sample SDL buffer, like the //e's speaker handler
#define PRIME (2 * 2048)

DOC5503::DOC5503()
{
  ram = (uint8_t *)gsCalloc(1, 0x10000);
#ifndef TEENSYDUINO
  pthread_mutex_init(&ringLock, NULL);
#endif
  head = tail = 0;
  playing = false;
  last = 0;
  passStart = 0;
  boxSum = boxTime = 0;
  Reset();
}

DOC5503::~DOC5503()
{
  gsFree(ram);
#ifndef TEENSYDUINO
  pthread_mutex_destroy(&ringLock);
#endif
}

void DOC5503::Reset()
{
  memset(regs, 0, sizeof(regs));
  memset(regs + R_CONTROL, CTL_HALT, 32);
  memset(acc, 0, sizeof(acc));
  memset(pending, 0, sizeof(pending));
  irqDirty = true;
  volume = 0;
}

static int enabledOscillators(uint8_t e1)
{
  // "to enable all oscillators, load register with a 62" (data sheet
  // p. 15), so the count is the 5-bit field plus 1? The register
  // holds 2 * count
  return ((e1 >> 1) & 0x1F) + 1;
}

void DOC5503::run(int64_t ticks)
{
  for (;;) {
    int64_t len = (enabledOscillators(regs[R_ENABLE]) + 2) * TICKS_PER_SLOT;
    if (passStart + len > ticks)
      return;
    runPass();
    output(passSum / (enabledOscillators(regs[R_ENABLE]) + 2), len);
    passStart += len;
  }
}

void DOC5503::runPass()
{
  passSum = 0;
  int n = enabledOscillators(regs[R_ENABLE]);
  for (int i = 0; i < n; i++)
    step(i);
}

// One oscillator's time slot: add the frequency to the accumulator,
// then fetch the byte it points at (Figure 5-8, p. 117)
void DOC5503::step(int i)
{
  uint8_t ctl = regs[R_CONTROL + i];
  if (ctl & CTL_HALT)
    return;

  uint8_t size = (regs[R_SIZE + i] >> 3) & 7;
  uint8_t res = regs[R_SIZE + i] & 7;
  uint16_t freq = regs[R_FREQLO + i] | (regs[R_FREQHI + i] << 8);

  // A table is 2^(17 + RES) accumulator counts long.  That's what
  // makes the output frequency SR * F / 2^(17 + RES) (p. 113). The
  // bigger tables take the accumulator's low bits as their address
  // (Figure 5-7, p. 116).
  acc[i] += freq;
  uint32_t end = 1UL << (17 + res);
  if (acc[i] >= end) {
    endOfTable(i);
    if (regs[R_CONTROL + i] & CTL_HALT)
      return;
  }

  uint16_t addr = ((regs[R_POINTER + i] << 8) & (0xFF00 << size)) |
                  ((acc[i] >> (9 + res - size)) & ((0x100 << size) - 1));
  uint8_t sample = ram[addr];
  regs[R_DATA + i] = sample;

  // A 0 in the table stops the oscillator (p. 110), the same way the
  // end of a one-shot table does.
  //
  // FIXME: neither document says whether a 0 interrupts, or starts
  // the swap partner. We treat it as the end of the table in every
  // mode, seems to work, just not sure if it fully matches the
  // hardware
  if (sample == 0) {
    uint8_t mode = regs[R_CONTROL + i] & CTL_MODE;
    regs[R_CONTROL + i] |= CTL_HALT;
    if (regs[R_CONTROL + i] & CTL_M1)
      acc[i] = 0;
    pending[i] = true;
    irqDirty = true;
    if (mode == MODE_SWAP)
      regs[R_CONTROL + (i ^ 1)] &= ~CTL_HALT;
    return;
  }

  // The data is unsigned around $80 (0 is the stop byte), multiplied 
  // by the volume (p. 111)
  passSum += ((int32_t)sample - 0x80) * regs[R_VOLUME + i];
}

// The modes (p. 110-111, and data sheet p. 9). Each puts the
// oscillator in the interrupt table; the IE bit decides whether it
// gets passed on to $E0 and the IRQ line (data sheet p. 8).
void DOC5503::endOfTable(int i)
{
  uint8_t res = regs[R_SIZE + i] & 7;
  uint32_t end = 1UL << (17 + res);
  uint8_t mode = regs[R_CONTROL + i] & CTL_MODE;

  pending[i] = true;
  irqDirty = true;
  switch (mode) {
  case MODE_FREE:
    acc[i] -= end;
    break;
  case MODE_SYNC:
    // An even oscillator restarts its odd mate at the same time
    if (i & 1) {
      acc[i] -= end;
    } else {
      acc[i] = 0;
      acc[i + 1] = 0;
    }
    break;
  case MODE_ONESHOT:
    regs[R_CONTROL + i] |= CTL_HALT;
    acc[i] = 0;
    break;
  case MODE_SWAP:
    // It stops, and its partner (the other of the even/odd pair) starts
    regs[R_CONTROL + i] |= CTL_HALT;
    acc[i] = 0;
    regs[R_CONTROL + (i ^ 1)] &= ~CTL_HALT;
    break;
  }
}

bool DOC5503::irq()
{
  if (irqDirty) {
    irqCached = false;
    for (int i = 0; i < 32 && !irqCached; i++)
      if (pending[i] && (regs[R_CONTROL + i] & CTL_IE))
        irqCached = true;
    irqDirty = false;
  }
  return irqCached;
}

uint8_t DOC5503::read(uint8_t reg)
{
  switch (reg) {
  case R_OIR:
    // Bit 7 is 0 during an interrupt, bits 5-1 are the oscillator,
    // and bits 6 and 0 are always 1. Reading clears that oscillator's
    // interrupt, and the next one (if any) takes its place (data
    // sheet p. 15).
    for (int i = 0; i < 32; i++) {
      if (pending[i] && (regs[R_CONTROL + i] & CTL_IE)) {
        pending[i] = false;
        irqDirty = true;
        return 0x41 | (i << 1);
      }
    }
    return 0xFF;
  case R_ENABLE:
    // The unused bits read as 1 (data sheet p. 16)
    return regs[R_ENABLE] | 0xC1;
  case R_AD:
    // Nothing's connected to the A/D input, which reads as the middle
    // of its range
    return 0x80;
  }
  return regs[reg];
}

void DOC5503::write(uint8_t reg, uint8_t v)
{
  irqDirty = true;   // (a control register's IE, among others)
  if (reg >= R_DATA && reg < R_DATA + 32)
    return;   // read-only (p. 111)
  if (reg == R_OIR || reg == R_AD)
    return;

  regs[reg] = v;
  // "Whenever the halt bit is set by DOC or the processor and M1 is set,
  // the OSC will be reset to zero" (data sheet p. 9)
  if (reg >= R_CONTROL && reg < R_CONTROL + 32 &&
      (v & CTL_HALT) && (v & CTL_M1))
    acc[reg - R_CONTROL] = 0;
}

// The oscillators share one output (each in its own time slot) and
// the filter, after it averages them (Figure 5-9, p. 118). So a
// pass's output is the average over its slots, which we then resample
// to 44.1kHz by averaging over each sample's time.
//
// FIXME: the analog gain after the DOC is a guess. With all 32
// oscillators enabled, one at full volume comes out at about a quarter
// of full scale before the GLU's volume.
void DOC5503::output(int32_t v, int64_t len)
{
  double left = (double)len;
  while (left > 0) {
    double take = TICKS_PER_SAMPLE - boxTime;
    if (take > left)
      take = left;
    boxSum += v * take;
    boxTime += take;
    left -= take;
    if (boxTime >= TICKS_PER_SAMPLE) {
      int32_t s = (int32_t)(boxSum / boxTime) * 8 * (volume + 1) / 16;
      if (s > 0x7FFF) s = 0x7FFF;
      if (s < -0x7FFF) s = -0x7FFF;
      boxSum = 0;
      boxTime = 0;

      lockRing();
      int next = (head + 1) % DOC_RING;
      if (next == tail)
        tail = (tail + 1) % DOC_RING;   // full: drop the oldest
      ring[head] = s;
      head = next;
      unlockRing();
    }
  }
}

void DOC5503::renderToBuffer(int16_t *buf, int count)
{
  lockRing();
  int have = (head - tail + DOC_RING) % DOC_RING;
  if (!playing && have >= PRIME)
    playing = true;
  // Don't let it fall further behind than the priming: the emulator
  // makes samples at its own pace, which drifts from the sound card's
  if (playing && have > PRIME + count) {
    tail = (head - PRIME - count + DOC_RING) % DOC_RING;
    have = PRIME + count;
  }
  for (int i = 0; i < count; i++) {
    if (playing && tail != head) {
      last = ring[tail];
      tail = (tail + 1) % DOC_RING;
    } else {
      playing = false;   // hold the last sample until it primes again
    }
    buf[i] = last;
  }
  unlockRing();
}

bool DOC5503::Serialize(int8_t fd)
{
  serializeMagic(DOCMAGIC);
  serialize8(volume);
  serialize64(passStart);
  if (g_filemanager->write(fd, ram, 0x10000) != (int)0x10000)
    goto err;
  if (g_filemanager->write(fd, regs, sizeof(regs)) != (int)sizeof(regs))
    goto err;
  for (int i = 0; i < 32; i++) {
    serialize32(acc[i]);
    serialize8(pending[i]);
  }
  serializeMagic(DOCMAGIC);
  return true;

 err:
  return false;
}

bool DOC5503::Deserialize(int8_t fd)
{
  deserializeMagic(DOCMAGIC);
  deserialize8(volume);
  deserialize64(passStart);
  if (g_filemanager->read(fd, ram, 0x10000) != (int)0x10000)
    goto err;
  if (g_filemanager->read(fd, regs, sizeof(regs)) != (int)sizeof(regs))
    goto err;
  for (int i = 0; i < 32; i++) {
    deserialize32(acc[i]);
    deserialize8(pending[i]);
  }
  irqDirty = true;
  boxSum = boxTime = 0;
  lockRing();
  head = tail = 0;
  playing = false;
  last = 0;
  unlockRing();
  deserializeMagic(DOCMAGIC);
  return true;

 err:
  return false;
}
