//* test-gssmall: GSDisplay's small frame (GS_SMALL_FRAME), the 320x240
//* RGB565 one the Teensy draws into its panel's buffer. test-gsvideo and
//* test-gstext check the modes themselves in the full-size frame. This
//* checks that the small one halves them the way gsdisplay.h says:
//* pairs of the //e's pixels and of 640 mode's are blended, and 320
//* mode's are one each.
//*
//* With a directory argument it also writes each screen there as a PPM,
//* to look at. With a ROM 3 image after that, it also boots the ROM and
//* saves the screen it gets to (rom.ppm), which is what the Teensy's
//* panel would show.
//*
//*   make test-gssmall [ARGS="/some/dir [iigs-rom3.rom]"]

#include <stdio.h>
#include <string.h>

#include <vector>

#include "cpu816.h"
#include "iigs/gsmmu.h"
#include "iigs/gsdisplay.h"

#ifndef GS_SMALL_FRAME
#error "build this with -DGS_SMALL_FRAME"
#endif

static GSMMU mmu;
static GSDisplay gs(&mmu);
static gspixel_t buf[GS_FRAME_H * GS_FRAME_W];
static int failures = 0;
static const char *dumpDir = NULL;

static uint8_t *e0 = NULL;
static uint8_t *e1 = NULL;

static uint16_t blend(uint16_t a, uint16_t b)
{
  return (uint16_t)((a & b) + (((a ^ b) & 0xF7DE) >> 1));
}

static uint16_t color(uint8_t c)
{
  return GSDisplay::pixel(GSDisplay::appleColor(c));
}

static void dump(const char *name)
{
  if (!dumpDir)
    return;
  char path[512];
  snprintf(path, sizeof(path), "%s/%s.ppm", dumpDir, name);
  FILE *f = fopen(path, "wb");
  if (!f) {
    perror(path);
    return;
  }
  fprintf(f, "P6\n%d %d\n255\n", GS_FRAME_W, GS_FRAME_H);
  for (int i = 0; i < GS_FRAME_W * GS_FRAME_H; i++) {
    uint16_t p = buf[i];
    uint8_t rgb[3] = { (uint8_t)((p >> 8) & 0xF8), (uint8_t)((p >> 3) & 0xFC),
                       (uint8_t)((p << 3) & 0xF8) };
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

static void frame(const char *name)
{
  memset(buf, 0xEE, sizeof(buf));   //* a color GSDisplay won't draw here
  gs.draw();
  dump(name);
}

static void expect(const char *what, int x, int y, uint16_t want)
{
  uint16_t got = gs.frame[y][x];
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: pixel (%d,%d) is $%04X, wanted $%04X\n", what, x, y, got, want);
    failures++;
  }
}

static void clearVideo()
{
  memset(e0, 0, 0x10000);
  memset(e1, 0, 0x10000);
  mmu.Reset();
}

//* Palette 0's color n, as $0RGB
static void setColor(int n, uint16_t rgb)
{
  e1[0x9E00 + n * 2] = rgb & 0xFF;
  e1[0x9E00 + n * 2 + 1] = rgb >> 8;
}

int main(int argc, char *argv[])
{
  if (argc > 1)
    dumpDir = argv[1];
  e0 = mmu.slowRam;
  e1 = mmu.slowRam + 0x10000;
  gs.setFrame(buf);

  if (GSDisplay::pixel(0xFF0000) == 0xF800 && GSDisplay::pixel(0x00FF00) == 0x07E0 &&
      GSDisplay::pixel(0x0000FF) == 0x001F)
    printf("ok   pixel(): red, green, and blue in RGB565\n");
  else {
    printf("FAIL pixel(): red $%04X, green $%04X, blue $%04X\n",
           GSDisplay::pixel(0xFF0000), GSDisplay::pixel(0x00FF00), GSDisplay::pixel(0x0000FF));
    failures++;
  }

  //* The //e's 560 pixels are 280 of ours, centered
  if (GS_II_X == 20 && GS_II_Y == 24 && GS_SHR_X == 0 && GS_SHR_Y == 20)
    printf("ok   the pictures sit at (20,24) and (0,20)\n");
  else {
    printf("FAIL the pictures sit at (%d,%d) and (%d,%d)\n", GS_II_X, GS_II_Y,
           GS_SHR_X, GS_SHR_Y);
    failures++;
  }

  //* Lores: a block is 14 of the //e's pixels across, so 7 of ours
  clearVideo();
  mmu.border = 6;
  mmu.text = false;
  e0[0x400] = 0x21;   //* row 0, column 0: deep red on top, dark blue below
  e0[0x401] = 0x0F;   //* column 1: white on top
  frame("lores");
  expect("border: medium blue", 0, 0, color(6));
  expect("lores: block 0's top is deep red", GS_II_X, GS_II_Y, color(1));
  expect("lores: and its last column", GS_II_X + 6, GS_II_Y + 3, color(1));
  expect("lores: and its bottom is dark blue", GS_II_X, GS_II_Y + 4, color(2));
  expect("lores: block 1 starts 7 of ours across", GS_II_X + 7, GS_II_Y, color(15));

  //* Double lores: 80 blocks of 7 of the //e's pixels, so a block's edge
  //* falls halfway through one of ours, which is the two colors blended
  clearVideo();
  mmu.text = false;
  mmu.col80 = mmu.dhires = true;
  e1[0x400] = 0x0F;   //* aux column 0: white (it's the same unswizzled)
  e0[0x400] = 0x00;   //* main column 0: black
  frame("dlores");
  expect("double lores: the white block", GS_II_X + 1, GS_II_Y, color(15));
  expect("double lores: its edge is half white and half black", GS_II_X + 3, GS_II_Y,
         blend(color(15), color(0)));
  expect("double lores: the black block", GS_II_X + 5, GS_II_Y, color(0));

  //* Hires: each of the 280 pixels is two of the //e's, so one of ours
  clearVideo();
  mmu.text = false;
  mmu.hires = true;
  e0[0x2000] = 0x7F;   //* line 0: seven lit pixels in a row are white
  frame("hires");
  expect("hires: a run of lit pixels is white", GS_II_X + 3, GS_II_Y, color(15));
  expect("hires: the unlit pixel after it is black", GS_II_X + 8, GS_II_Y, color(0));

  //* 40-column text: an inverse space is a solid cell in the text color
  clearVideo();
  mmu.textcol = 0xF2;   //* white on dark blue
  e0[0x400] = 0x20;     //* inverse space
  frame("text40");
  expect("text: an inverse space is white", GS_II_X + 3, GS_II_Y + 4, color(15));
  expect("text: a normal space is the background", GS_II_X + 10, GS_II_Y + 4, color(2));

  //* Super hires 320 mode: one of ours per pixel
  clearVideo();
  mmu.newvideo = 0xC1;
  setColor(1, 0x0F00);   //* red
  setColor(2, 0x000F);   //* blue
  e1[0x9D00] = 0x00;     //* line 0: 320 mode, palette 0
  e1[0x2000] = 0x12;     //* pixels 0 and 1: red, blue
  frame("shr320");
  expect("320 mode: pixel 0 is red", GS_SHR_X, GS_SHR_Y, 0xF800);
  expect("320 mode: pixel 1 is blue", GS_SHR_X + 1, GS_SHR_Y, 0x001F);

  //* Super hires 640 mode: pixels 0 and 1 of a byte take colors 8-11
  //* and 12-15, and are blended into one of ours
  clearVideo();
  mmu.newvideo = 0xC1;
  setColor(8, 0x0F00);    //* red
  setColor(12, 0x000F);   //* blue
  setColor(0, 0x00F0);    //* green
  setColor(4, 0x0FFF);    //* white
  e1[0x9D00] = 0x80;      //* line 0: 640 mode
  e1[0x2000] = 0x00;      //* all four pixels are value 0
  frame("shr640");
  expect("640 mode: pixels 0 and 1 are red and blue, blended", GS_SHR_X, GS_SHR_Y,
         blend(0xF800, 0x001F));
  expect("640 mode: pixels 2 and 3 are green and white, blended", GS_SHR_X + 1, GS_SHR_Y,
         blend(0x07E0, 0xFFFF));

  //* ROM 3, until its text page says it found nothing to boot
  if (argc > 2) {
    std::vector<uint8_t> img(0x40001);
    FILE *f = fopen(argv[2], "rb");
    size_t n = f ? fread(&img[0], 1, img.size(), f) : 0;
    if (f)
      fclose(f);
    clearVideo();
    if (!mmu.loadROM(&img[0], (uint32_t)n)) {
      printf("FAIL %s isn't a ROM 3 image\n", argv[2]);
      return 1;
    }
    static Cpu816 cpu;
    cpu.SetBus(&mmu);
    mmu.setCpu(&cpu);
    cpu.Reset();
    const char *want = "Check startup device";
    bool found = false;
    for (int second = 0; second < 15 && !found; second++) {
      int64_t target = mmu.ticks + 14318180;
      while (mmu.ticks < target) {
        if (cpu.stopped || (cpu.waiting && !cpu.irqPending && !cpu.nmiPending))
          mmu.idle(target);
        else
          cpu.step();
      }
      for (int a = 0x400; a + 20 <= 0x800 && !found; a++) {
        int i = 0;
        while (i < 20 && (e0[a + i] & 0x7F) == want[i])
          i++;
        found = (i == 20);
      }
    }
    //* The ROM draws a line under it a moment later
    for (int64_t target = mmu.ticks + 3 * 14318180; mmu.ticks < target; ) {
      if (cpu.stopped || (cpu.waiting && !cpu.irqPending && !cpu.nmiPending))
        mmu.idle(target);
      else
        cpu.step();
    }
    frame("rom");
    if (found)
      printf("ok   ROM 3 shows \"%s\" (rom.ppm)\n", want);
    else {
      printf("FAIL ROM 3 never showed \"%s\"\n", want);
      failures++;
    }
  }

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
