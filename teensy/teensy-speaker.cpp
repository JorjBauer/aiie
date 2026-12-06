#include <Arduino.h>
#include "teensy-speaker.h"
#include "teensy-println.h"
#include <Audio.h>
#include <string.h>

#include "globals.h"
#include "wsola-speaker.h"
#include "applevm.h"
#include "doc5503.h"

TeensyAudio audioDriver;
static int64_t caughtUp = 0;   // use for WSOLA playback samples
AudioMixer4             mixer2;
AudioMixer4             mixer1;
AudioOutputMQS          i2s;

AudioConnection         patchCord1(audioDriver, 0, mixer1, 0);
AudioConnection         patchCord2(audioDriver, 0, mixer2, 0);
AudioConnection         patchCord3(mixer2, 0, i2s, 1);
AudioConnection         patchCord4(mixer1, 0, i2s, 0);

#define HIGHVAL ((int16_t)0x4FFF)
#define LOWVAL  ((int16_t)-0x4FFF)

static volatile uint8_t audioRunning = 0;

DOC5503 * volatile g_gsDoc = NULL;
volatile uint32_t g_audioCycles = 0;

TeensySpeaker::TeensySpeaker(uint8_t sda, uint8_t scl) : PhysicalSpeaker()
{
  toggleState = false;
  mixerValue = 0x80;
  AudioMemory(8);
}

TeensySpeaker::~TeensySpeaker() {}

void TeensySpeaker::begin()
{
  float curVolume = (float)g_volume / 15.0f;
  mixer1.gain(0, curVolume);
  mixer1.gain(1, curVolume);
  mixer2.gain(0, curVolume);
  mixer2.gain(1, curVolume);

  __disable_irq();
  wsola_reset();
  toggleState = false;
  audioRunning = 0;
  __enable_irq();
  caughtUp = 0;
}

void TeensySpeaker::reset()
{
  __disable_irq();
  wsola_reset();
  __enable_irq();
  caughtUp = 0;
}

// WSOLA turns the speaker's toggles into samples for the audio
// interrupt to read. That work runs with interrupts off. The IIgs
// catches up once a frame (about 735 samples), which kept interrupts
// off for about 270us, and Serial3's FIFO (the ESP-01, at 230400
// baud) overruns after about 170us. So we catch up in steps of 256
// cycles (about 11 samples), with interrupts on between them which
// satisfies both.
static void catchUp(int64_t c)
{
  if (caughtUp > c || c - caughtUp > 1023000) {
    // After a reset or a long pause (the BIOS) just reset
    __disable_irq();
    wsola_flush(c);
    __enable_irq();
  } else {
    for (int64_t at = caughtUp; at < c;) {
      at = (c - at > 256) ? at + 256 : c;
      __disable_irq();
      wsola_flush(at);
      __enable_irq();
    }
  }
  caughtUp = c;
}

void TeensySpeaker::toggle(int64_t c)
{
  catchUp(c);
  __disable_irq();
  wsola_toggle(c, HIGHVAL, LOWVAL);
  __enable_irq();
}

void TeensySpeaker::maintainSpeaker(int64_t c, uint64_t microseconds)
{
  catchUp(c);
}

void TeensySpeaker::maintainSpeaker() {}

void TeensySpeaker::beginMixing() {}
void TeensySpeaker::mixOutput(uint8_t v) {}

// Audio library pulls one block (AUDIO_BLOCK_SAMPLES samples, typically
// 128 on Teensy 4.x) at a time. WSOLA's staging buffer decouples that
// block size from the internal 256-sample analysis frame.
void TeensyAudio::update(void)
{
  uint32_t startCycles = ARM_DWT_CYCCNT;
  audio_block_t *block = allocate();
  if (!block) return;

  if (audioRunning == 0) audioRunning = 1;

  if (g_biosInterrupt) {
    audioRunning = 0;
    memset(block->data, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
    transmit(block, 0);
    release(block);
    return;
  }

  __disable_irq();

  // Speaker: wait for priming before producing, otherwise zero-fill.
  if (audioRunning >= 2) {
    wsola_produce(block->data, AUDIO_BLOCK_SAMPLES);
  } else {
    memset(block->data, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
    if (wsola_has_primed_fill(AUDIO_BLOCK_SAMPLES * 16))
      audioRunning = 2;
  }

  // Mockingboard and Sound/Speech I: always render regardless of speaker
  // priming state. We skip the Sound/Speech I when it isn't installed.
  Mockingboard *mbs[2] = { g_vm ? ((AppleVM *)g_vm)->mockingboard : NULL,
                           (g_vm && g_slotSoundSpeech) ? ((AppleVM *)g_vm)->soundspeech : NULL };
  for (int c = 0; c < 2; c++) {
    Mockingboard *mb = mbs[c];
    if (!mb) continue;
    int16_t mbBuf[AUDIO_BLOCK_SAMPLES];
    mb->renderToBuffer(mbBuf, AUDIO_BLOCK_SAMPLES);
    for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
      int32_t mixed = (int32_t)block->data[i] + (int32_t)mbBuf[i];
      if (mixed > 0x7FFF) mixed = 0x7FFF;
      if (mixed < -0x7FFF) mixed = -0x7FFF;
      block->data[i] = (int16_t)mixed;
    }
  }

  __enable_irq();

  // The DOC turns interrupts off and back on around its own ring
  // buffer, so this has to be outside the section above
  if (g_gsDoc) {
    int16_t docBuf[AUDIO_BLOCK_SAMPLES];
    g_gsDoc->renderToBuffer(docBuf, AUDIO_BLOCK_SAMPLES);
    for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
      int32_t mixed = (int32_t)block->data[i] + (int32_t)docBuf[i];
      if (mixed > 0x7FFF) mixed = 0x7FFF;
      if (mixed < -0x7FFF) mixed = -0x7FFF;
      block->data[i] = (int16_t)mixed;
    }
  }

  transmit(block, 0);
  release(block);
  g_audioCycles += ARM_DWT_CYCCNT - startCycles;
}
