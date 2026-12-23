#ifndef __DOC5503_H
#define __DOC5503_H

#include <stdint.h>
#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#include <pthread.h>
#endif

// The Ensoniq 5503 Digital Oscillator Chip (DOC) has 32 oscillators
// that each step through a wavetable in the DOC's 64K of sound
// RAM. The rules are from the Apple IIgs Hardware Reference, chapter
// 5 (pp. 101-120), and Ensoniq's "5503 Digital Oscillator Chip" data
// sheet.
//
// The DOC runs on the IIgs's master clock. It gets 7.16MHz and
// divides it by 8, so each oscillator time slot is 16 ticks
// (894.886kHz, p. 113). A pass over all the enabled oscillators takes
// N + 2 slots, because the DOC spends two more refreshing its RAM
// (data sheet p. 15). We run whole passes, catching up to the clock
// whenever the 65816 touches the DOC and once per video line, so its
// interrupts land within a pass (38us with all 32 running) of when
// they're due.
//
// Its output goes into a ring of 44.1kHz samples, which the front end's
// audio thread pulls with renderToBuffer().
//
// FIXME: mode 2 on an odd oscillator is amplitude modulation in the
// data sheet (p. 9), but the Hardware Reference only describes sync.
// We run it as free run.

#define DOC_RING 16384

class DOC5503 {
 public:
  DOC5503();
  ~DOC5503();

  // The RESET line: one oscillator enabled (p. 108), and the registers
  // at 0, except that every oscillator is halted.
  //
  // FIXME: neither document gives the reset values of the control
  // registers. All 0 would leave the oscillators running, and each would
  // store an interrupt (with IE off) as soon as it read a 0 byte.
  void Reset();

  // Runs the oscillators up to this master clock tick
  void run(int64_t ticks);

  // The 65816's side, through the sound GLU. Call run() first.
  uint8_t read(uint8_t reg);
  void write(uint8_t reg, uint8_t v);

  // The IRQ happens when an oscillator with its interrupt enabled has
  // finished its wavetable, and the 65816 hasn't read it from $E0 yet
  bool irq();

  // The sound GLU's volume, $C03C bits 0-3 (p. 105)
  void setVolume(uint8_t v) { volume = v & 0x0F; }

  // For the audio thread: count samples at 44.1kHz. Before there's
  // enough to play it's silence, and when it runs dry it holds the last
  // sample.
  void renderToBuffer(int16_t *buf, int count);

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  // The 64K of sound RAM
  uint8_t *ram;

 private:
  void runPass();
  void step(int osc);
  void endOfTable(int osc);
  void output(int32_t v, int64_t len);

  uint8_t regs[256];
  uint32_t acc[32];     // the 24-bit accumulators (with room to see a carry out)
  bool pending[32];     // finished a wavetable, and not read from $E0 yet

  // We cache irq()'s answer, and only re-evaluate after pending[] or a
  // register changes. Otherwise a disk loop polling the IWM would scan 32
  // oscillators each time.
  bool irqCached;
  bool irqDirty;
  uint8_t volume;

  int64_t passStart;    // the tick the next pass starts at
  int32_t passSum;      // this pass's output

  // Resampling to 44.1kHz: the output since the last sample, weighted
  // by time
  double boxSum;
  double boxTime;

  // The ring buffer is shared with the audio thread. The Teensy has only
  // one core, and its audio library pulls samples in an interrupt; we
  // turn off interrupts around ring work instead of using a mutex.
#ifdef TEENSYDUINO
  void lockRing() { __disable_irq(); }
  void unlockRing() { __enable_irq(); }
#else
  pthread_mutex_t ringLock;
  void lockRing() { pthread_mutex_lock(&ringLock); }
  void unlockRing() { pthread_mutex_unlock(&ringLock); }
#endif
  int16_t ring[DOC_RING];
  int head, tail;       // samples go in at head and come out at tail
  bool playing;         // primed, and playing from the ring
  int16_t last;         // what we play when the ring runs dry
};

#endif
