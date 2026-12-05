#ifndef __SDLGSSPEAKER_H
#define __SDLGSSPEAKER_H

#include <stdio.h>
#include <stdint.h>
#include "physicalspeaker.h"

class DOC5503;

// The IIgs's built-in speaker ($C030), built from the //e's
// (sdl/sdl-speaker.cpp) without its speed mute and its BIOS pause. It
// mixes in the Ensoniq DOC where the //e mixes in the Mockingboard A.
// GSMMU passes in the Mega II cycles for timing (14 ticks of the
// master clock), which run at the //e's 1.023MHz, so the WSOLA
// pipeline sees the same cycle counts it would see on the //e.
class SDLGSSpeaker : public PhysicalSpeaker {
 public:
  SDLGSSpeaker(DOC5503 *doc);
  virtual ~SDLGSSpeaker();

  virtual void begin();
  virtual void reset();

  virtual void toggle(int64_t c);
  virtual void maintainSpeaker(int64_t c, uint64_t microseconds);
  virtual void beginMixing();
  virtual void mixOutput(uint8_t v);

 private:
  uint8_t mixerValue;
  bool toggleState;
};

#endif
