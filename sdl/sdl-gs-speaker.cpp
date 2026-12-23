#include "sdl-gs-speaker.h"
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>

extern "C"
{
#include <SDL.h>
#include <SDL_thread.h>
};

#include "globals.h"
#include "wsola-speaker.h"
#include "iigs/doc5503.h"

// Volume 0..15 maps LINEARLY to amplitude. The old form shifted 0x4FFF
// right by (15 - g_volume), which HALVES the level per step: by mid-scale
// it was already near -36 dB, so anything under ~60% was effectively muted
// and only the top few steps carried any level. A straight proportion of
// full scale keeps the whole range usable (step 1 is ~1/15, 15 is full).
//
// FIXME: the Sound Control register's volume ($C03C bits 0-3, Hardware
// Reference p. 105) may set the speaker's level too; the book doesn't say.
#define HIGHVAL ((int16_t)(((int32_t)0x4FFF * (g_volume)) / 15))
#define LOWVAL  ((int16_t)(-(((int32_t)0x4FFF * (g_volume)) / 15)))

#define SDLSIZE (2048)
#define AUDIO_SAMPLE_RATE_EXACT 44100
#define SAMPLEBYTES sizeof(int16_t)

static pthread_mutex_t togmutex = PTHREAD_MUTEX_INITIALIZER;
static volatile uint8_t audioRunning = 0;   // sdl-speaker.cpp has one of its own
// The DOC - we mix it in where the //e mixes in its Mockingboard
static DOC5503 *doc = NULL;

// Debug: dump wall-clock output to /tmp/out.wav. Compare with the
// pre-WSOLA reference capture to see what the WSOLA pipeline is
// doing to the signal.
//#define DEBUG_OUT_WAV
#ifdef DEBUG_OUT_WAV
static int outputFD = -1;
#endif

static void audioCallback(void *unused, Uint8 *stream, int len)
{
  int outputCount = len / SAMPLEBYTES;
  int16_t *out = (int16_t *)stream;

  pthread_mutex_lock(&togmutex);

  // Muted at 128x and up
  if (g_biosInterrupt || g_speed >= AUDIO_MUTE_SPEED) {
    audioRunning = 0;
    memset(stream, 0, len);
    pthread_mutex_unlock(&togmutex);
    return;
  }

  // Speaker: wait for priming before producing, otherwise zero-fill.
  if (audioRunning) {
    wsola_produce(out, outputCount);
  } else {
    memset(stream, 0, len);
    // Prime to ~2x the callback size before starting, matching
    // TARGET_LAG in wsola-speaker.cpp. Starting at just SDLSIZE leaves
    // zero headroom: the first callback's burst-drain bottoms the buffer
    // out and any clock drift then underruns periodically (audible
    // click at a regular interval). The buffer controller only ever
    // drains excess, never refills, so the starting cushion is what we
    // live on.
    if (wsola_has_primed_fill(2 * SDLSIZE))
      audioRunning = 1;
  }

  // The DOC: always render regardless of speaker priming state
  if (doc) {
    int16_t mbBuf[SDLSIZE];
    doc->renderToBuffer(mbBuf, outputCount);
    for (int i = 0; i < outputCount; i++) {
      int32_t mixed = (int32_t)out[i] + (int32_t)mbBuf[i];
      if (mixed > 0x7FFF) mixed = 0x7FFF;
      if (mixed < -0x7FFF) mixed = -0x7FFF;
      out[i] = (int16_t)mixed;
    }
  }

  // Keep-alive dither. The producer-frozen debugger test proved the periodic
  // click is generated below us: when the buffer is drained we emit a constant
  // value (DC, or zeros before priming), and the output device (built-in amp,
  // HDMI, USB/BT DAC) mutes / re-syncs on bit-identical silence and clicks on
  // each transition. A few-LSB broadband dither keeps the stream "alive" so the
  // device never sees silence; at ~-78 dBFS it is inaudible under real audio.
  {
    static uint32_t ditherState = 0x1234567;
    for (int i = 0; i < outputCount; i++) {
      // xorshift32 -> small signed dither in roughly [-4, +4]
      ditherState ^= ditherState << 13;
      ditherState ^= ditherState >> 17;
      ditherState ^= ditherState << 5;
      int d = (int)(ditherState & 0x7) - 3;   // -3..+4
      int32_t v = (int32_t)out[i] + d;
      if (v > 0x7FFF) v = 0x7FFF;
      if (v < -0x7FFF) v = -0x7FFF;
      out[i] = (int16_t)v;
    }
  }

#ifdef DEBUG_OUT_WAV
  if (outputFD == -1) {
    outputFD = open("/tmp/out.wav", O_RDWR | O_CREAT | O_TRUNC, 0600);
    // Signed 16-bit mono @ 44100 Hz.
    unsigned char buf[44] = { 'R','I','F','F',
                              0xff,0xff,0xff,0x7f,
                              'W','A','V','E',
                              'f','m','t',' ',
                              16,0,0,0,
                              1,0,
                              1,0,
                              0x44,0xAC,0,0,
                              0x88,0x58,1,0,
                              2,0,
                              16,0,
                              'd','a','t','a',
                              0xff,0xff,0xff,0x7f };
    write(outputFD, buf, sizeof(buf));
  }
  write(outputFD, (void *)out, outputCount * SAMPLEBYTES);
#endif

  pthread_mutex_unlock(&togmutex);
}

SDLGSSpeaker::SDLGSSpeaker(DOC5503 *d)
{
  doc = d;
  toggleState = false;
  mixerValue = 0x80;
  pthread_mutex_init(&togmutex, NULL);
}

SDLGSSpeaker::~SDLGSSpeaker() {}

void SDLGSSpeaker::reset()
{
  pthread_mutex_lock(&togmutex);
  wsola_reset();
  pthread_mutex_unlock(&togmutex);
}

void SDLGSSpeaker::begin()
{
  wsola_reset();
  audioRunning = 0;

  // Desktop: open SDL's audio device; its callback (audioCallback) pulls the speaker.
  SDL_AudioSpec audioDevice, audioActual;
  SDL_memset(&audioDevice, 0, sizeof(audioDevice));
  audioDevice.freq     = AUDIO_SAMPLE_RATE_EXACT;
  audioDevice.format   = AUDIO_S16;
  audioDevice.channels = 1;
  audioDevice.samples  = SDLSIZE;
  audioDevice.callback = audioCallback;
  audioDevice.userdata = NULL;

  SDL_OpenAudio(&audioDevice, &audioActual);
  printf("Actual: freq %d channels %d samples %d\n",
         audioActual.freq, audioActual.channels, audioActual.samples);
  SDL_PauseAudio(0);
}

void SDLGSSpeaker::toggle(int64_t c)
{
  // While muted for speed we don't record toggles. closeBIOS() resets
  // the speaker so it will start clean after a speed change.
  if (g_speed >= AUDIO_MUTE_SPEED)
    return;

  pthread_mutex_lock(&togmutex);
  wsola_toggle(c, HIGHVAL, LOWVAL);
  pthread_mutex_unlock(&togmutex);
}

void SDLGSSpeaker::maintainSpeaker(int64_t c, uint64_t microseconds)
{
  if (g_speed >= AUDIO_MUTE_SPEED)
    return;

  pthread_mutex_lock(&togmutex);
  wsola_flush(c);
  pthread_mutex_unlock(&togmutex);
}
void SDLGSSpeaker::beginMixing() {}
void SDLGSSpeaker::mixOutput(uint8_t v) {}
