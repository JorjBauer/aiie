// teensy-gsbench: test bench work to see if the Teensy 4.1 can run a
// IIgs in realtime. A ratio of 1.00x or higher is good! Under would
// make me sad.

#include <Arduino.h>
#include <SdFat.h>

#include "cpu816.h"
#include "gsmmu.h"

extern "C" uint8_t external_psram_size;   // in MB, from the Teensy's startup code

#define MASTER_HZ 14318180.0
#define TICKS_PER_FRAME (262 * 65 * 14)
#define ROM_SIZE (4 * 0x10000)

static GSMMU *mmu;
static Cpu816 *cpu;
static SdFat sd;
static FsFile logFile;

// Marked volatile so the compiler won't drop drawing, because nothing
// actually reads it
DMAMEM static volatile uint16_t fb[320 * 200];

static void say(const char *fmt, ...)
{
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print(buf);
  if (logFile) {
    logFile.print(buf);
    logFile.flush();
  }
}

static void stop(const char *why)
{
  say("STOPPED: %s\n", why);
  for (;;)
    delay(1000);
}

static void runTicks(int64_t n)
{
  int64_t target = mmu->ticks + n;
  while (mmu->ticks < target) {
    if (cpu->stopped || (cpu->waiting && !cpu->irqPending && !cpu->nmiPending))
      mmu->idle(target);
    else
      cpu->step();
  }
}

static void timeRun(const char *what, double seconds)
{
  uint32_t start = micros();
  runTicks((int64_t)(seconds * MASTER_HZ));
  double real = (micros() - start) / 1e6;
  say("%-34s %5.2fs emulated in %5.2fs: %5.2fx\n", what, seconds, real,
      seconds / real);
}

static bool doesScreenShow(const char *text)
{
  const uint8_t *page = mmu->slowRam + 0x400;
  int n = strlen(text);
  for (int a = 0; a + n <= 0x400; a++) {
    int i = 0;
    while (i < n && (page[a + i] & 0x7F) == text[i])
      i++;
    if (i == n)
      return true;
  }
  return false;
}

// ---- 1. Memory ----

static uint32_t lcg = 12345;
static inline uint32_t rnd() { lcg = lcg * 1664525 + 1013904223; return lcg; }

static uint8_t onChip[0x10000];

static double readRate(volatile uint8_t *mem, uint32_t mask, uint32_t count)
{
  uint32_t sum = 0;
  uint32_t start = micros();
  for (uint32_t i = 0; i < count; i++)
    sum += mem[rnd() & mask];
  uint32_t us = micros() - start;
  if (sum == 0xFFFFFFFF)
    say(".");   // so the compiler doesn't drop the loop
  return count / (double)us;   // number of reads per microsecond
}

static void testMemory()
{
  const uint32_t n = 4000000;
  double chip = readRate(onChip, 0xFFFF, n);
  double ps64 = readRate(mmu->fastRam, 0xFFFF, n);
  double ps1m = readRate(mmu->fastRam, 0xFFFFF, n);
  say("random reads, on-chip 64K:          %6.1f per us\n", chip);
  say("random reads, PSRAM 64K:            %6.1f per us\n", ps64);
  say("random reads, PSRAM 1MB:            %6.1f per us\n", ps1m);
  say("(a 2.8MHz 65816 needs about 2.8 per us)\n");
}

// ---- 3. The DOC ----

static void startDoc()
{
  for (int i = 0; i < 256; i++)
    mmu->doc.ram[i] = (uint8_t)(0x80 + (i < 128 ? i : 255 - i) - 64) | 1;
  for (int i = 0; i < 32; i++) {
    mmu->doc.write(0x00 + i, 0x00);
    mmu->doc.write(0x20 + i, 0x02 + (i & 3));   // different pitches
    mmu->doc.write(0x40 + i, 0x80);
    mmu->doc.write(0x80 + i, 0x00);
    mmu->doc.write(0xC0 + i, 0x00);
    mmu->doc.write(0xA0 + i, 0x00);   // free run, running
  }
  mmu->doc.write(0xE1, 0x3E);   // all 32
}

// ---- 4. Super hires ----

static uint16_t pal565[16][16];
static uint16_t pairHi[16][16];   // 640 mode: pixels 0 and 1 of a byte
static uint16_t pairLo[16][16];   // 640 mode: pixels 2 and 3

static inline uint16_t to565(uint8_t lo, uint8_t hi)
{
  uint16_t r = hi & 0x0F, g = lo >> 4, b = lo & 0x0F;
  return ((r << 1 | r >> 3) << 11) | ((g << 2 | g >> 2) << 5) | (b << 1 | b >> 3);
}

static inline uint16_t blend(uint16_t a, uint16_t b)
{
  return ((a & 0xF7DE) + (b & 0xF7DE)) >> 1;
}

// One frame from bank $E1: pixels at $2000, SCBs at $9D00, and the
// palettes at $9E00
static void drawShr()
{
  const uint8_t *e1 = mmu->slowRam + 0x10000;
  for (int p = 0; p < 16; p++) {
    for (int c = 0; c < 16; c++)
      pal565[p][c] = to565(e1[0x9E00 + p * 32 + c * 2], e1[0x9E00 + p * 32 + c * 2 + 1]);
    // In 640 mode each pixel's column picks its quarter of the palette:
    // colors 8-11, 12-15, 0-3, then 4-7
    for (int n = 0; n < 16; n++) {
      pairHi[p][n] = blend(pal565[p][8 + (n >> 2)], pal565[p][12 + (n & 3)]);
      pairLo[p][n] = blend(pal565[p][0 + (n >> 2)], pal565[p][4 + (n & 3)]);
    }
  }
  for (int y = 0; y < 200; y++) {
    uint8_t scb = e1[0x9D00 + y];
    int p = scb & 0x0F;
    const uint8_t *src = e1 + 0x2000 + y * 160;
    volatile uint16_t *dst = fb + y * 320;
    if (scb & 0x80) {
      const uint16_t *hi = pairHi[p], *lo = pairLo[p];
      for (int x = 0; x < 160; x++) {
        uint8_t b = src[x];
        *dst++ = hi[b >> 4];
        *dst++ = lo[b & 0x0F];
      }
    } else {
      const uint16_t *pal = pal565[p];
      for (int x = 0; x < 160; x++) {
        uint8_t b = src[x];
        *dst++ = pal[b >> 4];
        *dst++ = pal[b & 0x0F];
      }
    }
  }
}

// Random pixels and palettes, with the SCBs all in one mode
static void fillShr(bool mode640)
{
  uint8_t *e1 = mmu->slowRam + 0x10000;
  for (int a = 0x2000; a < 0x9D00; a++)
    e1[a] = rnd() >> 24;
  for (int y = 0; y < 200; y++)
    e1[0x9D00 + y] = (mode640 ? 0x80 : 0) | (y & 0x0F);
  for (int a = 0x9E00; a < 0xA000; a++)
    e1[a] = rnd() >> 24;
}

static void timeDraw(const char *what, bool mode640)
{
  const int frames = 300;
  fillShr(mode640);
  uint32_t start = micros();
  for (int i = 0; i < frames; i++)
    drawShr();
  double us = (micros() - start) / (double)frames;
  say("%-34s %6.0fus a frame (%4.1f%% of 1/60s)\n", what, us,
      us * 100.0 / 16666.7);
}

// ---- 5. Everything ----

static void timeFrames(const char *what, int frames)
{
  uint32_t start = micros();
  uint32_t worst = 0;
  for (int i = 0; i < frames; i++) {
    uint32_t t = micros();
    runTicks(TICKS_PER_FRAME);
    drawShr();
    uint32_t took = micros() - t;
    if (took > worst)
      worst = took;
  }
  double avg = (micros() - start) / (double)frames;
  double due = TICKS_PER_FRAME / MASTER_HZ * 1e6;
  say("%-34s %6.0fus a frame, worst %6luus, of %5.0fus: %5.2fx\n", what, avg,
      (unsigned long)worst, due, due / avg);
}

void setup()
{
  Serial.begin(115200);
  uint32_t wait = millis();
  while (!Serial && millis() - wait < 4000)
    ;

  if (!sd.begin(SdioConfig(FIFO_SDIO)))
    stop("no SD card");
  logFile = sd.open("/GSBENCH.TXT", O_WRITE | O_CREAT | O_TRUNC);

  say("teensy-gsbench, built " __DATE__ " " __TIME__ "\n");
  say("CPU %lu MHz, PSRAM %u MB\n", (unsigned long)(F_CPU_ACTUAL / 1000000),
      external_psram_size);
  if (!external_psram_size)
    stop("the IIgs's RAM needs PSRAM, and there's none");

  mmu = new GSMMU();
  if (!mmu->fastRam || !mmu->slowRam || !mmu->rom || !mmu->doc.ram)
    stop("couldn't allocate the IIgs's memory");

  FsFile romFile = sd.open("/ROM3.BIN", O_READ);
  if (!romFile)
    stop("no /ROM3.BIN on the SD card");
  if (romFile.size() != ROM_SIZE)
    stop("/ROM3.BIN isn't 256K");
  uint8_t *romData = (uint8_t *)extmem_malloc(ROM_SIZE);
  if (!romData || romFile.read(romData, ROM_SIZE) != ROM_SIZE)
    stop("couldn't read /ROM3.BIN");
  romFile.close();
  mmu->loadROM(romData, ROM_SIZE);
  extmem_free(romData);

  cpu = new Cpu816();
  cpu->SetBus(mmu);
  mmu->setCpu(cpu);
  mmu->Reset();
  cpu->Reset();

  say("\n1. Memory\n");
  testMemory();

  say("\n2-3. Emulation\n");
  timeRun("ROM 3 from RESET", 10.0);
  if (!doesScreenShow("Check startup device"))
    stop("ROM 3 didn't reach \"Check startup device\", so these times don't count");
  say("(ROM 3 is showing \"Check startup device\", as it should)\n");
  startDoc();
  timeRun("ROM 3, with 32 DOC oscillators", 10.0);

  say("\n4. Super hires\n");
  timeDraw("320 mode", false);
  timeDraw("640 mode, pairs blended", true);

  say("\n5. Together (DOC running, 640 mode)\n");
  fillShr(true);
  timeFrames("one frame of each", 600);

  say("\ndone\n");
  if (logFile)
    logFile.close();
}

void loop()
{
  delay(1000);
}
