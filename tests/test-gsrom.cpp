// test-gsrom: runs a IIgs ROM 3 image headless and reports how far it got.
//
// It resets the 65816 into the ROM, runs it for a number of cycles,
// and then prints the I/O registers the ROM used that GSMMU doesn't
// handle yet, where the CPU spent its time, the last instructions it
// ran, and the 40- or 80-column text screen. With -e sets exit code
// for testing: it exits 0 only if the specified text is on the
// screen. Useful for figuring out what to work on next.
//
// The ROM isn't in the tree. ROM 3 comes as two chips, 341-0728
// (banks $FC-$FD) and 341-0748 (banks $FE-$FF); cat them together in
// that order to get the 256K image. A dump of 341-0748 read with its
// top address line the usual way has its two 64K halves swapped: bank
// $FF has to end with the reset vector ($FA62 at $FF/FFFC).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>
#include <algorithm>

#include "cpu816.h"
#include "globals.h"
#include "nix/nix-filemanager.h"
#include "apple/hd32.h"
#include "iigs/gsmmu.h"

static Cpu816 cpu;
static GSMMU mmu;

struct IOUse {
  long count;
  uint32_t firstPC;
  uint8_t lastVal;
};
static std::map<uint16_t, IOUse> ioUses;   // reg | 0x100 for a write

static void logIO(uint8_t reg, bool isWrite, uint8_t val)
{
  uint16_t key = reg | (isWrite ? 0x100 : 0);
  std::map<uint16_t, IOUse>::iterator it = ioUses.find(key);
  if (it == ioUses.end()) {
    IOUse u;
    u.count = 1;
    u.firstPC = mmu.lastOpcode;
    u.lastVal = val;
    ioUses[key] = u;
  } else {
    it->second.count++;
    it->second.lastVal = val;
  }
}

// The ADB commands unanswered: the command byte, its length, the PC
// that sent it, and how many times. Useful for seeing what might be
// something we need to look at next
struct ADBUse {
  long count;
  uint8_t len;
  uint32_t firstPC;
};
static std::map<uint8_t, ADBUse> adbUses;

// The IRQs the 65816 handled, counted for each source that was
// holding the line at the time (by GSIRQ_ bit). A source that's never
// cleared shows up here as a very big number.
static const char *irqNames[] = {
  "VBL", "quarter-second", "scan line", "one second", "ADB keyboard",
  "ADB data", "ADB mouse"
};
static long irqTaken[sizeof(irqNames) / sizeof(irqNames[0])];

// The clock chip commands GSRTC doesn't handle, and how many times
static std::map<uint8_t, long> rtcUses;

// The 3.5" drive registers Disk35 doesn't handle: the address, plus
// 0x10 for a strobe
static std::map<uint8_t, long> driveUses;

static void logDrive(bool isStrobe, uint8_t addr)
{
  driveUses[addr | (isStrobe ? 0x10 : 0)]++;
}

static void logRTC(uint8_t cmd)
{
  rtcUses[cmd]++;
}

static void logADB(uint8_t cmd, uint8_t len)
{
  std::map<uint8_t, ADBUse>::iterator it = adbUses.find(cmd);
  if (it != adbUses.end()) {
    it->second.count++;
    return;
  }
  ADBUse u;
  u.count = 1;
  u.len = len;
  u.firstPC = mmu.lastOpcode;
  adbUses[cmd] = u;
}

// The //e text screen's row addresses
static uint16_t rowBase(int row)
{
  return 0x0400 + 0x80 * (row % 8) + 0x28 * (row / 8);
}

// A screen byte as ASCII. $00-$3F are inverse and $80-$FF normal. With
// ALTCHAR off, $40-$7F flash (and $60-$7F are the symbols); with it on,
// $40-$5F are MouseText, which we show as '#'.
static char screenChar(uint8_t c)
{
  if (c >= 0x40 && c < 0x80) {
    if (mmu.altchar && c < 0x60) return '#';
    if (!mmu.altchar && c >= 0x60) c -= 0x40;
  }
  c &= 0x7F;
  if (c < 0x20) c += 0x40;
  return (c < 0x7F) ? c : ' ';
}

// The text page as the Mega II shows it: $E0 (and $E1 for 80 columns)
static std::vector<std::string> screen()
{
  std::vector<std::string> rows;
  uint32_t page = (mmu.page2 && !mmu.store80) ? 0x0400 : 0;
  for (int r = 0; r < 24; r++) {
    std::string s;
    uint16_t b = rowBase(r) + page;
    for (int c = 0; c < 40; c++) {
      if (mmu.col80)
        s += screenChar(mmu.slowRam[0x10000 + b + c]);
      s += screenChar(mmu.slowRam[b + c]);
    }
    rows.push_back(s);
  }
  return rows;
}

static void usage(const char *me)
{
  fprintf(stderr,
          "usage: %s -r rom [-d image] [-3 image] [-5 image] [-b bram] [-B bram] [-c millions] [-R] [-D]\n"
          "       [-j paddles] [-J buttons] [-k keys] [-a millions] [-e text] [-t n] [-q]\n"
          "       [-s bank/addr[,n]] [-m bank/addr,len] [-n seconds]\n"
          "  -r  the 256K ROM 3 image\n"
          "  -d  a hard disk image, on the HD32 card in slot 7\n"
          "  -3  an 800K or 400K disk image, in the first 3.5\" drive\n"
          "  -5  a 5.25\" disk image (.woz, .dsk, .do, .po, or .nib), in the first 5.25\" drive\n"
          "  -b  load the 256 bytes of battery RAM from this file first\n"
          "  -B  save the battery RAM to this file at the end\n"
          "  -c  millions of CPU cycles to run (default 30)\n"
          "  -j  the paddles: up to four paddle settings (0-255), with commas\n"
          "  -J  switches 0-3 that are down, as a mask (1 is switch 0)\n"
          "  -R  then press Control-Reset\n"
          "  -D  then press Control-Command-Escape\n"
          "  -k  then type these keys (\\r is Return)\n"
          "  -a  millions of cycles to run after each of those (default 5)\n"
          "  -e  exit 0 only if this text is on the screen\n"
          "  -t  instructions to show from the end of the run (default 24)\n"
          "  -q  just the screen and the verdict\n"
          "  -s  stop the nth time (default 1) the 65816 gets to this address, e.g. 00/FF3A\n"
          "  -m  show this much memory from here at the end (peek(): the I/O page is 0)\n"
          "  -n  the clock chip reads this many seconds since 1904, not the host's time\n",
          me);
  exit(2);
}

int main(int argc, char *argv[])
{
  const char *romPath = NULL;
  const char *diskPath = NULL;
  const char *disk35Path = NULL;
  const char *disk525Path = NULL;
  const char *bramIn = NULL;
  const char *bramOut = NULL;
  const char *expect = NULL;
  long millions = 30;
  long after = 5;
  bool pressReset = false;
  bool deskManager = false;
  const char *keys = NULL;
  int traceLen = 24;
  static uint32_t stopAt = 0xFFFFFFFF;   // -s
  static long stopCount = 1;
  uint32_t dumpAt = 0, dumpLen = 0;   // -m
  bool quiet = false;
  int ch;

  while ((ch = getopt(argc, argv, "r:d:3:5:b:B:c:j:J:Rk:Da:e:t:qs:m:n:")) != -1) {
    switch (ch) {
    case 'r': romPath = optarg; break;
    case 'd': diskPath = optarg; break;
    case '3': disk35Path = optarg; break;
    case '5': disk525Path = optarg; break;
    case 'b': bramIn = optarg; break;
    case 'B': bramOut = optarg; break;
    case 'c': millions = atol(optarg); break;
    case 'j': {
      int p[4];
      int n = sscanf(optarg, "%d,%d,%d,%d", &p[0], &p[1], &p[2], &p[3]);
      for (int i = 0; i < n; i++)
        mmu.paddle[i] = (p[i] < 0) ? GSMMU::NO_PADDLE : (p[i] > 255 ? 255 : p[i]);
      break;
    }
    case 'J':
      for (int i = 0; i < 4; i++)
        mmu.button[i] = atoi(optarg) & (1 << i);
      break;
    case 'R': pressReset = true; break;
    case 'k': keys = optarg; break;
    case 'D': deskManager = true; break;
    case 'a': after = atol(optarg); break;
    case 'e': expect = optarg; break;
    case 't': traceLen = atoi(optarg); break;
    case 'q': quiet = true; break;
    case 'n': mmu.rtc.testNow = atoll(optarg); break;   // so two runs match
    case 'm': {
      unsigned bank, addr, len;
      if (sscanf(optarg, "%x/%x,%x", &bank, &addr, &len) != 3) usage(argv[0]);
      dumpAt = (bank << 16) | (addr & 0xFFFF);
      dumpLen = len;
      break;
    }
    case 's': {
      unsigned bank, addr;
      if (sscanf(optarg, "%x/%x", &bank, &addr) != 2) usage(argv[0]);
      stopAt = (bank << 16) | (addr & 0xFFFF);
      const char *comma = strchr(optarg, ',');
      if (comma) stopCount = atol(comma + 1);
      break;
    }
    default: usage(argv[0]);
    }
  }
  if (!romPath) usage(argv[0]);

  FILE *f = fopen(romPath, "rb");
  if (!f) { perror(romPath); return 2; }
  std::vector<uint8_t> img(0x40001);
  size_t len = fread(&img[0], 1, img.size(), f);
  fclose(f);
  if (!mmu.loadROM(&img[0], len)) {
    fprintf(stderr, "%s: %lu bytes; a ROM 3 image is 262144\n", romPath,
            (unsigned long)len);
    return 2;
  }
  if (mmu.rom[0x3FFFC] != 0x62 || mmu.rom[0x3FFFD] != 0xFA) {
    fprintf(stderr, "%s: bank $FF doesn't end with the reset vector $FA62; "
            "are its 64K halves swapped?\n", romPath);
    return 2;
  }

  g_filemanager = new NixFileManager();
  GSSlotBus slotBus(&mmu);
  HD32 hd32(&slotBus);
  // With no disk in it, the card's ROM hands the boot back to the ROM's
  // slot scan, which goes on to the slots below it
  hd32.setEnabled(1);
  mmu.insertCard(7, &hd32);
  if (diskPath)
    hd32.insertDisk(0, diskPath);

  mmu.unhandledIO = logIO;
  mmu.adb.unhandledCommand = logADB;
  mmu.rtc.unhandledCommand = logRTC;
  mmu.iwm.drive35[0].unhandled = logDrive;
  if (disk35Path && !mmu.iwm.drive35[0].insert(disk35Path)) {
    fprintf(stderr, "%s: not a 400K or 800K block image\n", disk35Path);
    return 2;
  }
  if (disk525Path && !mmu.iwm.drive525[0].insert(disk525Path)) {
    fprintf(stderr, "%s: not a 5.25\" disk image\n", disk525Path);
    return 2;
  }
  if (bramIn) {
    FILE *bf = fopen(bramIn, "rb");
    if (!bf || fread(mmu.rtc.bram, 1, 256, bf) != 256) {
      fprintf(stderr, "%s: can't read 256 bytes\n", bramIn);
      return 2;
    }
    fclose(bf);
  }
  uint8_t bramBefore[256];
  memcpy(bramBefore, mmu.rtc.bram, 256);
  cpu.SetBus(&mmu);
  mmu.setCpu(&cpu);
  cpu.Reset();

  // Where the time went, a page (256 bytes) at a time, and the last few
  // instructions
  std::map<uint32_t, long> pages;
  std::vector<uint32_t> trace(traceLen > 0 ? traceLen : 1);
  long steps = 0;
  int64_t limit = (int64_t)millions * 1000000;

  // Runs until the cycle count reaches limit, or until() returns true
  auto run = [&](bool (*until)()) {
    while (cpu.cycles < limit && !cpu.stopped && !(until && until())) {
      uint32_t pc = ((uint32_t)cpu.pbr << 16) | cpu.pc;
      if (pc == stopAt && --stopCount <= 0) {
        printf("stopped at %02X/%04X, cycle %lld\n", pc >> 16, pc & 0xFFFF,
               (long long)cpu.cycles);
        limit = cpu.cycles;   // and the steps after this one don't run either
        break;
      }
      trace[steps % trace.size()] = pc;
      pages[pc >> 8]++;
      // WAI makes no bus cycles, so move the clock on to the next line
      if (cpu.waiting && !cpu.irqPending && !cpu.nmiPending)
        mmu.idle(INT64_MAX);
      if (cpu.irqPending && !(cpu.flags & F816_I)) {
        uint8_t src = mmu.irqSources();
        for (size_t b = 0; b < sizeof(irqNames) / sizeof(irqNames[0]); b++)
          if (src & (1 << b)) irqTaken[b]++;
      }
      cpu.step();
      steps++;
    }
  };
  run(NULL);

  if (pressReset) {
    mmu.adb.setModifiers(ADBMOD_CONTROL);
    mmu.Reset();
    cpu.Reset();
    mmu.adb.setModifiers(0);
    limit = cpu.cycles + after * 1000000;
    run(NULL);
  }

  if (deskManager) {
    mmu.adb.setModifiers(ADBMOD_CONTROL | ADBMOD_COMMAND);
    mmu.adb.keyDown(0x1B, false);
    mmu.adb.keyUp();
    mmu.adb.setModifiers(0);
    limit = cpu.cycles + after * 1000000;
    run(NULL);
  }

  if (keys) {
    // One key at a time: down until the program clears the strobe (or a
    // second goes by), then up
    for (const char *k = keys; *k; k++) {
      uint8_t c = *k;
      if (c == '\\' && k[1] == 'r') {
        c = 0x0D;
        k++;
      }
      mmu.adb.keyDown(c, false);
      limit = cpu.cycles + 2800000;
      run([]() { return !mmu.adb.keyWaiting(); });
      mmu.adb.keyUp();
      if (mmu.adb.keyWaiting())
        printf("key $%02X was never read\n", c);
      limit = cpu.cycles + 100000;
      run(NULL);
    }
    limit = cpu.cycles + after * 1000000;
    run(NULL);
  }

  for (uint32_t i = 0; i < dumpLen; i += 16) {
    printf("%02X/%04X:", (dumpAt + i) >> 16, (dumpAt + i) & 0xFFFF);
    for (uint32_t j = i; j < i + 16 && j < dumpLen; j++)
      printf(" %02X", mmu.peek(dumpAt + j));
    printf("\n");
  }

  if (!quiet) {
    printf("ran %ld instructions, %lld cycles (%.2f emulated seconds)%s\n",
           steps, (long long)cpu.cycles, mmu.ticks / 14318180.0,
           cpu.stopped ? "; STP" : "");
    printf("PC %02X/%04X  A %04X X %04X Y %04X S %04X D %04X DB %02X P %02X %s\n",
           cpu.pbr, cpu.pc, cpu.a, cpu.x, cpu.y, cpu.sp, cpu.d, cpu.dbr,
           cpu.flags, cpu.emulation ? "E" : "N");

    printf("\nunhandled I/O (register, first PC, count, last value written):\n");
    for (std::map<uint16_t, IOUse>::iterator it = ioUses.begin();
         it != ioUses.end(); ++it) {
      bool w = it->first & 0x100;
      printf("  %s $C0%02X  first at %02X/%04X  x%ld",
             w ? "write" : "read ", it->first & 0xFF,
             it->second.firstPC >> 16, it->second.firstPC & 0xFFFF,
             it->second.count);
      if (w) printf("  ($%02X)", it->second.lastVal);
      printf("\n");
    }

    printf("\nunanswered ADB commands (command, bytes, first PC, count):\n");
    for (std::map<uint8_t, ADBUse>::iterator it = adbUses.begin();
         it != adbUses.end(); ++it)
      printf("  $%02X  %d byte%s  first at %02X/%04X  x%ld\n", it->first,
             it->second.len, it->second.len == 1 ? "" : "s",
             it->second.firstPC >> 16, it->second.firstPC & 0xFFFF,
             it->second.count);

    printf("\nunhandled clock chip commands (command, count):\n");
    for (std::map<uint8_t, long>::iterator it = rtcUses.begin();
         it != rtcUses.end(); ++it)
      printf("  $%02X  x%ld\n", it->first, it->second);

    printf("\nunhandled 3.5\" drive registers (CA2 CA1 CA0 SEL, count):\n");
    for (std::map<uint8_t, long>::iterator it = driveUses.begin();
         it != driveUses.end(); ++it)
      printf("  %s %X  x%ld\n", (it->first & 0x10) ? "strobe" : "sense ",
             it->first & 0x0F, it->second);

    int changed = 0;
    for (int i = 0; i < 256; i++)
      if (mmu.rtc.bram[i] != bramBefore[i]) changed++;
    printf("\nbattery RAM: %d byte%s changed\n", changed, changed == 1 ? "" : "s");

    printf("\nIRQs taken, by the sources holding the line:\n");
    for (size_t b = 0; b < sizeof(irqNames) / sizeof(irqNames[0]); b++)
      if (irqTaken[b])
        printf("  %-15s %ld\n", irqNames[b], irqTaken[b]);

    std::vector<std::pair<long, uint32_t> > hot;
    for (std::map<uint32_t, long>::iterator it = pages.begin(); it != pages.end(); ++it)
      hot.push_back(std::make_pair(it->second, it->first));
    std::sort(hot.rbegin(), hot.rend());
    printf("\nbusiest pages (instructions):\n");
    for (size_t i = 0; i < hot.size() && i < 8; i++)
      printf("  %02X/%02Xxx  %ld\n", hot[i].second >> 8, hot[i].second & 0xFF,
             hot[i].first);

    printf("\nlast instructions:\n ");
    long n = steps < (long)trace.size() ? steps : (long)trace.size();
    for (long i = steps - n; i < steps; i++) {
      uint32_t pc = trace[i % trace.size()];
      printf(" %02X/%04X", pc >> 16, pc & 0xFFFF);
      if ((i - (steps - n)) % 8 == 7) printf("\n ");
    }
    printf("\n\nvideo: %s%s%s%s, NEWVIDEO $%02X, SHADOW $%02X, CYAREG $%02X, SLOT $%02X\n",
           mmu.text ? "TEXT" : "GRAPHICS", mmu.col80 ? " 80COL" : "",
           mmu.mixed ? " MIXED" : "", mmu.hires ? " HIRES" : "",
           mmu.newvideo, mmu.shadow, mmu.cyareg, mmu.slotromsel);
    printf("interrupts: INTEN $%02X, INTFLAG $%02X, sources $%02X, IRQ %s, I flag %s\n",
           mmu.inten, mmu.intflag, mmu.irqSources(), cpu.irqPending ? "pending" : "clear",
           (cpu.flags & F816_I) ? "set" : "clear");
  }

  // Write back what the disks changed
  Disk525 &d525 = mmu.iwm.drive525[0];
  if (d525.hasDisk()) {
    if (!d525.flush())
      printf("couldn't write the 5.25\" disk image\n");
    if (!quiet)
      printf("5.25\" drive: track %d.%02d\n", d525.quarterTrack / 4, (d525.quarterTrack % 4) * 25);
  }
  Disk35 &d35 = mmu.iwm.drive35[0];
  if (d35.hasDisk()) {
    if (!d35.flush())
      printf("couldn't write the 3.5\" disk image\n");
    if (!quiet)
      printf("3.5\" drive: cylinder %d, %d sector%s that didn't decode\n",
             d35.cylinder, d35.badSectors, d35.badSectors == 1 ? "" : "s");
  }

  if (bramOut) {
    FILE *bf = fopen(bramOut, "wb");
    if (!bf || fwrite(mmu.rtc.bram, 1, 256, bf) != 256) {
      fprintf(stderr, "%s: can't write the battery RAM\n", bramOut);
      return 2;
    }
    fclose(bf);
  }

  std::vector<std::string> rows = screen();
  bool found = false;
  printf("+%s+\n", std::string(rows[0].size(), '-').c_str());
  for (size_t i = 0; i < rows.size(); i++) {
    printf("|%s|\n", rows[i].c_str());
    if (expect && rows[i].find(expect) != std::string::npos) found = true;
  }
  printf("+%s+\n", std::string(rows[0].size(), '-').c_str());

  if (expect) {
    printf("%s: \"%s\"\n", found ? "found" : "NOT FOUND", expect);
    return found ? 0 : 1;
  }
  return 0;
}
