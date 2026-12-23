// test-iwm: the IWM, an 800K disk in a 3.5" drive, and a 140K disk in
// a 5.25" drive.
//
// Runs ROM-less. We talk to the drive through $C0E0-$C0EF and $C031
// the way ROM 3 does: register addresses on the phases and SEL, a
// pulse on LSTRB to give the drive a command, and the IWM in latch and
// asynchronous mode to read and write the disk. Each access to the I/O
// page takes about a microsecond of emulated time, so the disk turns
// under us while we poll.
//
// The 3.5" sector encoding is only checked against itself here. Whether
// it matches what the ROM expects is checked by booting a disk with
// test-gsrom -3. The 5.25" disk is a DOS-order .dsk that wozzle turns
// into tracks, so its fields are the 16-sector format DOS 3.3 reads, and
// we talk to it the way DOS does: the IWM in synchronous mode.

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "iigs/gsmmu.h"
#include "globals.h"
#include "nix/nix-filemanager.h"

static GSMMU mmu;
static int failures = 0;
static const char *imagePath = "tests/iwm-disk.img";
static const char *image525Path = "tests/iwm-525.dsk";

static void check(const char *what, bool ok)
{
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static uint8_t io(uint8_t reg)
{
  return mmu.read(0xE0C000 | reg, B816_DATA);
}

static void setIO(uint8_t reg, uint8_t v)
{
  mmu.write(0xE0C000 | reg, v, B816_DATA);
}

// About a microsecond each
static void waitMicros(int n)
{
  for (int i = 0; i < n; i++)
    io(0x2E);
}

// The drive's four address lines: CA2-CA0 on phases 2-0, and SEL in
// $C031 bit 7 (with bit 6 picking the 3.5" drives)
static void setAddr(uint8_t a)
{
  io(0xE4 | ((a >> 3) & 1));    // CA2
  io(0xE2 | ((a >> 2) & 1));    // CA1
  io(0xE0 | ((a >> 1) & 1));    // CA0
  setIO(0x31, 0x40 | ((a & 1) ? 0x80 : 0));
}

// The sense line for a drive register, from the status register
static bool sense(uint8_t a)
{
  setAddr(a);
  bool v = io(0xED) & 0x80;
  io(0xEC);
  return v;
}

// A command: CA2 is the value, and a pulse on LSTRB writes it
static void strobe(uint8_t a)
{
  setAddr(a);
  io(0xE7);
  io(0xE6);
}

// The next byte off the disk, or -1 after about 2ms of nothing
static int readNib()
{
  for (int i = 0; i < 2000; i++) {
    uint8_t v = io(0xEC);
    if (v & 0x80)
      return v;
  }
  return -1;
}

static const uint8_t gcrByte[64] = {
  0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6,
  0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
  0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC,
  0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
  0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE,
  0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
  0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6,
  0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF
};

static int fromGcr(int v)
{
  for (int i = 0; i < 64; i++)
    if (gcrByte[i] == v) return i;
  return -1;
}

struct Address {
  int cyl, side, sector, format;
};

// Waits for an address field, and returns false if there isn't a good
// one within a revolution
static bool readAddress(Address *a)
{
  for (int tries = 0; tries < 20000; tries++) {
    if (readNib() != 0xD5) continue;
    if (readNib() != 0xAA) continue;
    if (readNib() != 0x96) continue;
    int f[5];
    for (int k = 0; k < 5; k++)
      f[k] = fromGcr(readNib());
    if (f[0] < 0 || f[1] < 0 || f[2] < 0 || f[3] < 0 || f[4] < 0)
      return false;
    if (((f[0] ^ f[1] ^ f[2] ^ f[3]) & 0x3F) != f[4])
      return false;
    if (readNib() != 0xDE || readNib() != 0xAA)
      return false;
    a->cyl = f[0] | ((f[2] & 1) << 6);
    a->side = (f[2] >> 5) & 1;
    a->sector = f[1];
    a->format = f[3];
    return true;
  }
  return false;
}

// The data field after an address field, as its 524 bytes
static bool readData(int sector, uint8_t out[524])
{
  int n;
  for (n = 0; n < 40; n++)
    if (readNib() == 0xD5) break;
  if (readNib() != 0xAA || readNib() != 0xAD) return false;
  if (fromGcr(readNib()) != sector) return false;
  uint8_t enc[703];
  for (int k = 0; k < 703; k++) {
    int v = fromGcr(readNib());
    if (v < 0) return false;
    enc[k] = v;
  }
  if (readNib() != 0xDE || readNib() != 0xAA) return false;
  return Disk35::decodeSector(enc, out);
}

// Block b of the test image: the block number in its first two bytes,
// then a pattern
static void fillBlock(uint32_t b, uint8_t *p)
{
  p[0] = b & 0xFF;
  p[1] = b >> 8;
  for (int i = 2; i < 512; i++)
    p[i] = (uint8_t)(i * 7 + b * 13);
}

static uint32_t blockFor(int cyl, int side, int sector)
{
  uint32_t b = 0;
  for (int c = 0; c < cyl; c++)
    b += Disk35::sectorsOnCylinder(c) * 2;
  return b + side * Disk35::sectorsOnCylinder(cyl) + sector;
}

static int unhandledCount;
static bool lastWasStrobe;
static uint8_t lastAddr;
static void logDrive(bool isStrobe, uint8_t addr)
{
  unhandledCount++;
  lastWasStrobe = isStrobe;
  lastAddr = addr;
}

static void testCodec()
{
  uint8_t in[524], enc[703], out[524];
  srand(1);
  bool ok = true, range = true;
  for (int round = 0; round < 50; round++) {
    for (int i = 0; i < 524; i++)
      in[i] = (round == 0) ? 0xFF : rand();
    Disk35::encodeSector(in, enc);
    for (int i = 0; i < 703; i++)
      if (enc[i] > 0x3F) range = false;
    if (!Disk35::decodeSector(enc, out) || memcmp(in, out, 524))
      ok = false;
  }
  check("codec: 50 sectors encode and decode back", ok);
  check("codec: every value fits in 6 bits", range);

  // Changing any one value is caught by the sums. (The last group is
  // two bytes, so the low two bits of its top-bits value, at 696, are
  // never used.)
  bool caught = true;
  for (int i = 0; i < 703; i++) {
    if (i == 696) continue;
    uint8_t bad[703];
    memcpy(bad, enc, sizeof(bad));
    bad[i] ^= 0x01;
    if (Disk35::decodeSector(bad, out)) caught = false;
  }
  check("codec: a change to any one value is caught", caught);
}

static bool makeImage()
{
  FILE *f = fopen(imagePath, "wb");
  if (!f) return false;
  uint8_t blk[512];
  for (uint32_t b = 0; b < 1600; b++) {
    fillBlock(b, blk);
    fwrite(blk, 1, 512, f);
  }
  fclose(f);
  return true;
}

static void testNoDrive()
{
  // Mode $0F, as the ROM sets it for the 3.5" drives: latch, async,
  // no timer, and fast
  io(0xE8);
  io(0xED);
  setIO(0xEF, 0x1A);
  io(0xEE);
  check("mode: all five bits", (io(0xED) & 0x1F) == 0x1A);
  setIO(0xEF, 0x0F);
  io(0xEE);
  check("mode: written with the drive off", (io(0xED) & 0x3F) == 0x0F);
  io(0xEC);

  // With the 3.5" drives not selected, the sense line reads 1, and a
  // byte written still runs out into an underrun
  setIO(0x31, 0x00);
  io(0xE9);
  check("status: enabled", io(0xED) & 0x20);
  check("no drive: the sense line reads 1", io(0xED) & 0x80);
  io(0xED);
  setIO(0xEF, 0xFF);
  uint8_t hs = io(0xEC);
  check("handshake: ready again once the byte is in the shift register",
        hs & 0x80);
  check("handshake: no underrun yet", hs & 0x40);
  waitMicros(30);
  check("handshake: underrun after 16us", !(io(0xEC) & 0x40));
  io(0xEE);
  io(0xE8);
  check("status: disabled", !(io(0xED) & 0x20));
  io(0xEC);
}

static void testDriveRegisters()
{
  Disk35 &d = mmu.iwm.drive35[0];
  io(0xEA);     // drive 1
  io(0xE9);     // enabled
  check("drive: installed", !sense(0xF));
  check("drive: double-sided", sense(0xC));
  check("drive: no disk", sense(0x1));

  check("disk: inserts", d.insert(imagePath));
  check("disk: in", !sense(0x1));
  check("disk: switched", sense(0x6));
  strobe(0x9);    // CA2=1, SEL=1: clear switched
  check("disk: switched cleared", !sense(0x6));
  check("disk: not locked", sense(0x3));

  check("motor: off", sense(0x4) && sense(0xD));
  strobe(0x4);    // CA1: the motor, CA2=0 for on
  check("motor: on", !sense(0x4));
  check("motor: ready", !sense(0xD));

  // The tachometer gives 60 pulses a revolution
  int edges = 0;
  bool last = sense(0x7);
  for (int i = 0; i < 4000; i++) {
    bool t = sense(0x7);
    if (t != last) edges++;
    last = t;
  }
  check("tachometer: pulses", edges > 10);

  check("step: at cylinder 0", !sense(0x5));
  strobe(0x0);    // step toward the hub
  check("step: direction in", !sense(0x0));
  strobe(0x2);
  check("step: done", sense(0x2));
  for (int i = 1; i < 20; i++)
    strobe(0x2);
  check("step: off cylinder 0", sense(0x5) && d.cylinder == 20);
  strobe(0x8);    // CA2=1: toward cylinder 0
  check("step: direction out", sense(0x0));
  for (int i = 0; i < 25; i++)
    strobe(0x2);
  check("step: stops at cylinder 0", d.cylinder == 0 && !sense(0x5));
  strobe(0x0);
  for (int i = 0; i < 100; i++)
    strobe(0x2);
  check("step: stops at cylinder 79", d.cylinder == 79);

  // Registers we don't know go to the callback
  d.unhandled = logDrive;
  unhandledCount = 0;
  bool v = sense(0xA);
  check("unknown register: reads 1 and is reported",
        v && unhandledCount == 1 && !lastWasStrobe && lastAddr == 0xA);
  strobe(0x3);    // CA0 SEL: unknown
  check("unknown command: reported",
        unhandledCount == 2 && lastWasStrobe && lastAddr == 0x3);
  d.unhandled = NULL;
}

static void seek(int cyl)
{
  Disk35 &d = mmu.iwm.drive35[0];
  strobe(cyl < d.cylinder ? 0x8 : 0x0);
  while (d.cylinder != cyl)
    strobe(0x2);
}

static void testRead()
{
  // Cylinder 20 is in the 11-sector zone, and every sector comes past
  // in one revolution
  seek(20);
  setAddr(0x9);   // the upper head
  bool seen[12] = { false };
  bool ok = true;
  int count = 0;
  for (int i = 0; i < 11; i++) {
    Address a;
    if (!readAddress(&a) || a.cyl != 20 || a.side != 1 || a.format != 0x22 ||
        a.sector > 10) {
      ok = false;
      break;
    }
    if (!seen[a.sector]) count++;
    seen[a.sector] = true;
  }
  check("read: address fields on cylinder 20, side 1", ok);
  check("read: all 11 sectors in a revolution", count == 11);

  // The data, against the image
  bool same = true;
  for (int s = 0; s < 11; s++) {
    Address a;
    do {
      if (!readAddress(&a)) { same = false; break; }
    } while (a.sector != s);
    uint8_t raw[524], want[512];
    fillBlock(blockFor(20, 1, s), want);
    if (!readData(s, raw) || memcmp(raw + 12, want, 512)) same = false;
  }
  check("read: every sector's data matches its block", same);

  // The lower head, in the outer zone
  seek(3);
  setAddr(0x8);
  Address a;
  bool good = readAddress(&a) && a.cyl == 3 && a.side == 0 && a.sector < 12;
  uint8_t raw[524], want[512];
  fillBlock(blockFor(3, 0, a.sector), want);
  check("read: lower head on cylinder 3",
        good && readData(a.sector, raw) && !memcmp(raw + 12, want, 512));
}

// Writes one byte, waiting for room the way the ROM does
static bool writeByte(uint8_t v)
{
  for (int i = 0; i < 100; i++) {
    if (io(0xEC) & 0x80) {
      setIO(0xED, v);
      return true;
    }
  }
  return false;
}

// Rewrites a sector's data field after its address field
static bool writeSector(int cyl, int side, int sector, const uint8_t data[512])
{
  seek(cyl);
  setAddr(side ? 0x9 : 0x8);
  Address a;
  do {
    if (!readAddress(&a)) return false;
  } while (a.sector != sector);

  uint8_t raw[524], enc[703];
  memset(raw, 0, 12);
  memcpy(raw + 12, data, 512);
  Disk35::encodeSector(raw, enc);

  // Sync, as 8-bit bytes that make 10-bit groups, then the field
  static const uint8_t syncBytes[] = { 0xFF, 0x3F, 0xCF, 0xF3, 0xFC, 0xFF };
  io(0xED);
  setIO(0xEF, syncBytes[0]);
  bool ok = true;
  for (size_t i = 1; i < sizeof(syncBytes); i++)
    ok &= writeByte(syncBytes[i]);
  ok &= writeByte(0xD5) && writeByte(0xAA) && writeByte(0xAD);
  ok &= writeByte(gcrByte[sector]);
  for (int i = 0; i < 703; i++)
    ok &= writeByte(gcrByte[enc[i]]);
  ok &= writeByte(0xDE) && writeByte(0xAA) && writeByte(0xFF);
  for (int i = 0; i < 100 && (io(0xEC) & 0x40); i++)
    ;
  io(0xEE);
  io(0xEC);
  return ok;
}

static bool blockInFile(uint32_t b, uint8_t out[512])
{
  FILE *f = fopen(imagePath, "rb");
  if (!f) return false;
  fseek(f, b * 512, SEEK_SET);
  bool ok = fread(out, 1, 512, f) == 512;
  fclose(f);
  return ok;
}

static void testWrite()
{
  Disk35 &d = mmu.iwm.drive35[0];
  uint8_t data[512], got[512], want[512];
  for (int i = 0; i < 512; i++)
    data[i] = 0xA5 ^ i;

  check("write: the sector goes out with no underrun",
        writeSector(40, 1, 7, data));
  setAddr(0x9);
  Address a;
  do {
    if (!readAddress(&a)) break;
  } while (a.sector != 7);
  uint8_t raw[524];
  check("write: and reads back", a.sector == 7 && readData(7, raw) &&
        !memcmp(raw + 12, data, 512));

  check("write: flushed", d.flush() && d.badSectors == 0);
  uint32_t b = blockFor(40, 1, 7);
  check("write: the block in the file", blockInFile(b, got) &&
        !memcmp(got, data, 512));
  fillBlock(b - 1, want);
  bool ok = blockInFile(b - 1, got) && !memcmp(got, want, 512);
  fillBlock(b + 1, want);
  ok = ok && blockInFile(b + 1, got) && !memcmp(got, want, 512);
  check("write: the blocks on either side unchanged", ok);

  // Locked, nothing reaches the disk
  d.writeProtect = true;
  check("write protect: reported", !sense(0x3));
  for (int i = 0; i < 512; i++)
    data[i] = i;
  writeSector(41, 0, 2, data);
  d.flush();
  fillBlock(blockFor(41, 0, 2), want);
  check("write protect: the block unchanged",
        blockInFile(blockFor(41, 0, 2), got) && !memcmp(got, want, 512));
  d.writeProtect = false;

  strobe(0xC);    // CA2=1, CA1: the motor off
  check("motor: off again", sense(0x4) && sense(0xD));
  strobe(0x4);

  // Ejecting writes the disk back
  writeSector(70, 0, 4, data);
  strobe(0xE);    // CA2 CA1 CA0: eject
  check("eject: no disk", sense(0x1) && !d.hasDisk());
  check("eject: the write is in the file",
        blockInFile(blockFor(70, 0, 4), got) && !memcmp(got, data, 512));
}

static void testSecondDrive()
{
  io(0xEB);
  check("drive 2: not installed", sense(0xF) && sense(0x1));
  io(0xEA);
  io(0xE8);
}


// ---- the 5.25" drive -----------------------------------------------------

// Byte j of the .dsk's track t, logical sector s
static uint8_t dskByte(int t, int s, int j)
{
  if (j == 0) return t;
  if (j == 1) return s;
  return (uint8_t)(j * 3 + t * 11 + s * 5);
}

static bool make525Image()
{
  FILE *f = fopen(image525Path, "wb");
  if (!f) return false;
  for (int t = 0; t < 35; t++)
    for (int s = 0; s < 16; s++)
      for (int j = 0; j < 256; j++)
        fputc(dskByte(t, s, j), f);
  fclose(f);
  return true;
}

// The next byte, the way DOS reads in synchronous mode: wait for the
// top bit, and then for the byte to go away before looking again. Each
// poll is about a microsecond. -1 after about 2ms of nothing.
static int heldFor;
static int readNib5()
{
  for (int i = 0; i < 2000; i++) {
    uint8_t v = io(0xEC);
    if (!(v & 0x80))
      continue;
    heldFor = 1;
    while (io(0xEC) == v && heldFor < 100)
      heldFor++;
    return v;
  }
  return -1;
}

static int fourAndFour()
{
  int a = readNib5(), b = readNib5();
  return ((a << 1) | 1) & b;
}

struct Address5 {
  int volume, track, sector;
};

// The next address field: D5 AA 96, then volume, track, sector, and
// checksum in 4-and-4, then DE AA
static bool readAddress5(Address5 *a)
{
  for (int tries = 0; tries < 20000; tries++) {
    if (readNib5() != 0xD5) continue;
    if (readNib5() != 0xAA) continue;
    if (readNib5() != 0x96) continue;
    a->volume = fourAndFour();
    a->track = fourAndFour();
    a->sector = fourAndFour();
    int sum = fourAndFour();
    if ((a->volume ^ a->track ^ a->sector) != sum)
      return false;
    return readNib5() == 0xDE && readNib5() == 0xAA;
  }
  return false;
}

// The data field after an address field, decoded from 6-and-2
static bool readData5(uint8_t out[256])
{
  int n;
  for (n = 0; n < 40; n++)
    if (readNib5() == 0xD5) break;
  if (readNib5() != 0xAA || readNib5() != 0xAD) return false;
  uint8_t x[343];
  int acc = 0;
  for (int k = 0; k < 343; k++) {
    int v = fromGcr(readNib5());
    if (v < 0) return false;
    acc ^= v;
    x[k] = acc;
  }
  if (acc != 0) return false;
  // The first 86 values hold each byte's low two bits, reversed
  for (int j = 0; j < 256; j++) {
    uint8_t b = (x[j % 86] >> ((j / 86) * 2)) & 3;
    out[j] = (x[86 + j] << 2) | ((b & 1) << 1) | (b >> 1);
  }
  return readNib5() == 0xDE && readNib5() == 0xAA;
}

static void step5(int phase)
{
  io(0xE1 + phase * 2);
  waitMicros(20);
  io(0xE0 + phase * 2);
}

static void testDisk525()
{
  Disk525 &d = mmu.iwm.drive525[0];
  if (!make525Image() || !d.insert(image525Path)) {
    check("5.25: inserted the test disk", false);
    return;
  }

  // The 5.25" drives, and mode 0: synchronous, slow, latch off, and
  // the timer on. The timer keeps the drive enabled for a second after
  // $C0E8, so it's set before the drive's ever turned on.
  setIO(0x31, 0x00);
  io(0xE8);
  io(0xED);
  setIO(0xEF, 0x00);
  io(0xEE);
  check("5.25: mode 0", (io(0xED) & 0x3F) == 0x00);
  io(0xEC);
  check("5.25: reads all ones with the drive off", io(0xEC) == 0xFF);

  // The stepper doesn't move with the drive off
  step5(1);
  check("5.25: no steps with the drive off", d.quarterTrack == 0);

  io(0xE9);
  check("5.25: writable disk on the sense line", !(io(0xED) & 0x80));
  io(0xE3);
  io(0xE7);
  check("5.25: off the sense line with phases 1 and 3 on", io(0xED) & 0x80);
  io(0xE6);
  io(0xE2);
  check("5.25: and back", !(io(0xED) & 0x80));
  io(0xEC);

  // Stepping: a magnet a half track away pulls the head there, two
  // adjacent ones leave it between them, and one straight across
  // doesn't move it
  step5(1);
  check("5.25: phase 1 is half a track in", d.quarterTrack == 2);
  io(0xE3);
  io(0xE5);
  waitMicros(20);
  check("5.25: phases 1 and 2 hold it at a quarter track", d.quarterTrack == 3);
  io(0xE2);
  waitMicros(20);
  io(0xE4);
  check("5.25: phase 2 is a track in", d.quarterTrack == 4);
  io(0xE1);
  waitMicros(20);
  io(0xE0);
  check("5.25: phase 0 straight across doesn't move it", d.quarterTrack == 4);
  step5(1);
  step5(0);
  check("5.25: back to track 0", d.quarterTrack == 0);
  step5(3);
  check("5.25: against the stop", d.quarterTrack == 0);

  // A synchronous read shows a finished byte for two cells and a bit:
  // 8us and about a microsecond (spec p. 3), so about 9 polls
  // (The first one we see, we may have come in partway through.)
  int least = 100, most = 0;
  readNib5();
  for (int i = 0; i < 200; i++) {
    if (readNib5() < 0) break;
    if (heldFor < least) least = heldFor;
    if (heldFor > most) most = heldFor;
  }
  check("5.25: a byte stays on the bus for about 9us",
        least >= 8 && most <= 10);

  // Every sector of track 0, with the data that's in the image
  bool seen[16] = { false };
  bool fieldsOk = true, dataOk = true;
  for (int i = 0; i < 16 && fieldsOk; i++) {
    Address5 a;
    uint8_t buf[256];
    if (!readAddress5(&a) || a.track != 0 || a.sector > 15 || !readData5(buf)) {
      fieldsOk = false;
      break;
    }
    seen[a.sector] = true;
    int logical = buf[1];
    for (int j = 0; j < 256; j++)
      if (logical > 15 || buf[j] != dskByte(0, logical, j)) dataOk = false;
  }
  int count = 0;
  for (int i = 0; i < 16; i++)
    count += seen[i];
  check("5.25: track 0's address and data fields read", fieldsOk && count == 16);
  check("5.25: and the data is the image's", dataOk);

  // To track 1, and its fields say so
  step5(1);
  step5(2);
  Address5 a;
  check("5.25: track 1", d.quarterTrack == 4 && readAddress5(&a) && a.track == 1);

  // A write, timed the way DOS times it: sync bytes 40us apart and the
  // rest 32us apart. Each access here is a slow cycle, so these are
  // 10 and 8 cells.
  static const uint8_t field[] = { 0xD5, 0xAA, 0x96, 0xAB, 0xFF, 0xAA, 0xAB,
                                   0xBF, 0xBE, 0xBE, 0xEA, 0xDE, 0xAA, 0xEB };
  io(0xED);
  setIO(0xEF, 0xFF);     // into write mode, and the first sync byte
  for (int i = 0; i < 20; i++) {
    waitMicros(39);
    setIO(0xED, 0xFF);
  }
  for (unsigned i = 0; i < sizeof(field); i++) {
    waitMicros(i == 0 ? 39 : 31);
    setIO(0xED, field[i]);
  }
  waitMicros(31);
  io(0xEE);              // back to reading
  io(0xEC);

  // Our field is somewhere on track 1 now: volume $57, track 1, sector
  // $3E. The first revolution may still have the old one under it.
  bool found = false;
  for (int i = 0; i < 40 && !found; i++) {
    if (!readAddress5(&a)) continue;
    found = a.volume == 0x57 && a.track == 1 && a.sector == 0x3E;
  }
  check("5.25: a timed write reads back", found);

  // The disk keeps turning while nothing reads it, as on the //e: after
  // a second with no IWM access (far more than the IWM replays a bit at
  // a time), the disk has turned a bit for every 4us cell
  int64_t bits = d.bitsDelivered();
  int64_t cell = mmu.ticks / 56;
  mmu.ticks += 14318180;
  io(0xEC);
  int64_t turned = d.bitsDelivered() - bits, cells = mmu.ticks / 56 - cell;
  check("5.25: the disk turns while nothing's reading",
        turned >= cells - 1 && turned <= cells + 1);

  // A stay on a half track the image doesn't have reads noise, and the
  // disk turns under the head anyway: the bits from the stay are used up
  // on the track the head lands on
  bits = d.bitsDelivered();
  cell = mmu.ticks / 56;
  step5(1);
  bool parked = d.quarterTrack == 2 && !d.onTrack();
  bool noise = false;
  for (int i = 0; i < 20; i++)
    noise = readNib5() >= 0 || noise;
  int64_t parkedBits = d.bitsDelivered() - bits;
  step5(2);
  io(0xEC);
  turned = d.bitsDelivered() - bits;
  cells = mmu.ticks / 56 - cell;
  check("5.25: a half track with nothing on it reads noise",
        parked && noise && parkedBits == 0);
  check("5.25: and the disk turned the whole time",
        d.quarterTrack == 4 && turned >= cells - 1 && turned <= cells + 1);

  // Our field landed on part of a sector, so wozzle can't turn track 1
  // back into .dsk sectors. It says so each time the disk is written
  // back: a second after the drive turns off, and at the eject.
  printf("(expect wozzle to say it can't decode track 1, twice)\n");

  // The motor-on detector in $C036 slows the machine to 1MHz while the
  // drive's on, internal cycles too
  mmu.cyareg = 0x84;
  io(0xE9);
  int64_t t = mmu.ticks;
  mmu.read(0x002000, B816_DATA);
  mmu.read(0x002000, 0);
  check("5.25: 1MHz with the motor detector on", mmu.ticks - t == 28);
  io(0xE8);
  t = mmu.ticks;
  mmu.read(0x002000, B816_DATA);
  mmu.read(0x002000, 0);
  check("5.25: and fast again after $C0E8", mmu.ticks - t == 10);
  mmu.cyareg = 0x80;

  // The disk is written back a second after the drive turns off, as on
  // the //e, so a quick off and on doesn't write it
  bool pending = mmu.iwm.flushPending(0);
  mmu.iwm.maintenance();
  bool stillPending = mmu.iwm.flushPending(0);
  mmu.ticks += 14318180 / 2;
  mmu.iwm.maintenance();
  bool halfSecond = mmu.iwm.flushPending(0);
  mmu.ticks += 14318180;
  mmu.iwm.maintenance();
  check("5.25: written back a second after $C0E8, not at it",
        pending && stillPending && halfSecond && !mmu.iwm.flushPending(0));

  d.eject();
  check("5.25: ejected", !d.hasDisk());
}

int main()
{
  setvbuf(stdout, NULL, _IOLBF, 0);
  g_filemanager = new NixFileManager();
  testCodec();
  if (!makeImage()) {
    printf("FAIL can't write %s\n", imagePath);
    return 1;
  }
  testNoDrive();
  testDriveRegisters();
  testRead();
  testWrite();
  testSecondDrive();
  testDisk525();
  remove(imagePath);
  remove(image525Path);

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
