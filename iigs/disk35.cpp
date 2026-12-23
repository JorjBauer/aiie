#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "disk35.h"
#include "gsalloc.h"
#include "globals.h"
#include "filemanager.h"
#include "serialize.h"

#define DISK35MAGIC 0x35

// The 64 disk bytes for 6-bit values, the same table 16-sector 5.25"
// disks use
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

// 2us cells in one revolution at each zone's speed (394, 429, 472,
// 525, and 590 rpm)
static const uint32_t zoneCells[5] = { 76142, 69930, 63559, 57143, 50847 };

// 10-bit sync groups before each sector. What's left of the track after
// the sectors is more sync, which ends up ahead of sector 0.
#define SYNC_PER_SECTOR 30

// The address field's format byte: the sides, and 2:1 interleave
#define FORMAT_ONE_SIDE 0x02
#define FORMAT_TWO_SIDES 0x22

// The sense line registers (CA2 CA1 CA0 SEL). Inside Macintosh III,
// pp. III-35 and III-36, documents the Mac 400K drive's registers. The
// 800K drive has three more not listed in any Apple document I can find, 
// so those come from what the IIgs ROM 3 driver does with them (bank
// $FF addresses below).
enum {
  REG_DIRTN    = 0x0,   // the step direction: 1 is toward cylinder 0. The
                        // ROM finds a drive by writing it and reading it
                        // back (FF/4802).
  REG_CSTIN    = 0x1,   // 0 when there's a disk in the drive
  REG_STEP     = 0x2,   // 0 while the head is stepping
  REG_WRTPRT   = 0x3,   // 0 when the disk is locked
  REG_MOTORON  = 0x4,   // 0 when the motor is on (polarity from FF/4947)
  REG_TK0      = 0x5,   // 0 at cylinder 0
  REG_SWITCHED = 0x6,   // (our name) 1 when the disk changed (ROM: FF/4A06)
  REG_TACH     = 0x7,   // 60 pulses a revolution (IM III, for the 400K
                        // drive; ROM 3 doesn't read it)
  REG_RDDATA0  = 0x8,   // the bit under the lower head
  REG_RDDATA1  = 0x9,   // ...and the upper head
  REG_SIDES    = 0xC,   // 1 for a double-sided drive
  REG_READY    = 0xD,   // (our name) 0 when the disk can be read. The ROM waits
                        // up to about 1.2s for it before every read or
                        // write (FF/4925).
  REG_DRVIN    = 0xF    // 0 when a drive is connected
};
// ROM 3 also reads 1010 once at reset (FF/47D3). It stores a bit but 
// never tests it?

// The control registers, addressed by CA1 CA0 SEL. CA2 is the value.
// These are from IM III p. III-35 too, except for SWITCHED.
enum {
  CTL_DIRTN    = 0x0,   // the step direction
  CTL_SWITCHED = 0x1,   // 1 clears SWITCHED (ROM: FF/47C3, FF/4A4C)
  CTL_STEP     = 0x2,   // 0 steps the head
  CTL_MOTORON  = 0x4,   // 0 turns the motor on, 1 off
  CTL_EJECT    = 0x6    // 1 ejects
};

Disk35::Disk35()
{
  present = true;
  writeProtect = false;
  cylinder = 0;
  head = 0;
  motorOn = false;
  writes = 0;
  stepOut = false;
  switched = false;
  unhandled = NULL;
  badSectors = 0;
  image = NULL;
  imageSize = 0;
  sides = 0;
  blockDirty = NULL;
  fd = -1;
  dataOffset = 0;
  path = NULL;
  memset(tracks, 0, sizeof(tracks));
  lastTrack = NULL;
  lastCell = 0;
  lastPos = 0;
}

Disk35::~Disk35()
{
  eject();
}

static uint32_t le32(const uint8_t *p)
{
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool Disk35::insert(const char *path)
{
  eject();

  bool locked = false;
  if (!g_filemanager)
    return false;
  fd = g_filemanager->openFile(path);
  if (fd < 0)
    return false;

  // A .2mg image's header has the block map and whether it's
  // a locked volume. It has to be ProDOS order (format 1).
  int end = g_filemanager->lseek(fd, 0, SEEK_END);
  uint32_t fileSize = (end > 0) ? (uint32_t)end : 0;
  uint32_t size = fileSize;
  dataOffset = 0;
  uint8_t h[64];
  if (fileSize >= sizeof(h) &&
      g_filemanager->lseek(fd, 0, SEEK_SET) == 0 &&
      g_filemanager->read(fd, h, sizeof(h)) == (int)sizeof(h) &&
      !memcmp(h, "2IMG", 4)) {
    if (le32(&h[12]) != 1) {
      g_filemanager->closeFile(fd);
      fd = -1;
      return false;
    }
    dataOffset = le32(&h[24]);
    if (dataOffset == 0)
      dataOffset = (h[8] | (h[9] << 8)) ? (h[8] | (h[9] << 8)) : 64;
    size = le32(&h[28]);
    if (size == 0)
      size = le32(&h[20]) * 512;
    if (le32(&h[16]) & 0x80000000)
      locked = true;
  }

  if ((size != 819200 && size != 409600) || dataOffset + size > fileSize) {
    g_filemanager->closeFile(fd);
    fd = -1;
    return false;
  }

  image = (uint8_t *)gsCalloc(size, 1);
  if (!image ||
      g_filemanager->lseek(fd, dataOffset, SEEK_SET) != (int)dataOffset ||
      g_filemanager->read(fd, image, size) != (int)size) {
    if (image)
      gsFree(image);
    image = NULL;
    g_filemanager->closeFile(fd);
    fd = -1;
    return false;
  }
  imageSize = size;
  sides = (size == 819200) ? 2 : 1;
  blockDirty = (bool *)gsCalloc(size / 512, sizeof(bool));
  writeProtect = locked;
  switched = true;
  badSectors = 0;
  this->path = strdup(path);
  return true;
}

void Disk35::eject()
{
  if (image) {
    flush();
    freeTracks();
    gsFree(image);
    gsFree(blockDirty);
    image = NULL;
    blockDirty = NULL;
  }
  if (fd >= 0) {
    g_filemanager->closeFile(fd);
    fd = -1;
  }
  imageSize = 0;
  sides = 0;
  motorOn = false;
  free(path);
  path = NULL;
}

void Disk35::freeTracks()
{
  lastTrack = NULL;
  for (int i = 0; i < 160; i++) {
    if (tracks[i].bits)
      gsFree(tracks[i].bits);
    tracks[i].bits = NULL;
    tracks[i].dirty = false;
  }
}

bool Disk35::flush()
{
  if (!image)
    return true;

  for (int i = 0; i < 160; i++) {
    if (tracks[i].dirty) {
      decodeTrack(i >> 1, i & 1, &tracks[i]);
      tracks[i].dirty = false;
    }
  }

  bool ok = true, wrote = false;
  for (uint32_t b = 0; b < imageSize / 512; b++) {
    if (!blockDirty[b])
      continue;
    uint32_t at = dataOffset + b * 512;
    if (g_filemanager->lseek(fd, at, SEEK_SET) != (int)at ||
        g_filemanager->write(fd, image + b * 512, 512) != 512)
      ok = false;
    blockDirty[b] = false;
    wrote = true;
  }
  if (wrote)
    g_filemanager->flush();
  return ok;
}

uint32_t Disk35::cellsOnCylinder(uint8_t cyl)
{
  return zoneCells[cyl / 16];
}

uint32_t Disk35::blockFor(uint8_t cyl, uint8_t side, uint8_t sector)
{
  uint32_t b = 0;
  for (uint8_t c = 0; c < cyl; c++)
    b += sectorsOnCylinder(c) * sides;
  return b + side * sectorsOnCylinder(cyl) + sector;
}

Disk35::Track *Disk35::track(uint8_t cyl, uint8_t side)
{
  if (!image)
    return NULL;
  Track *t = &tracks[cyl * 2 + side];
  if (!t->bits)
    buildTrack(cyl, side, t);
  return t;
}

bool Disk35::sense(uint8_t addr, int64_t cell)
{
  if (!present)
    return true;

  switch (addr) {
  case REG_DIRTN: return stepOut;
  case REG_CSTIN: return !image;
  case REG_STEP: return true;     // every step finishes immediately (FIXME)
  case REG_WRTPRT: return !(image && writeProtect);
  case REG_MOTORON: return !motorOn;
  case REG_TK0: return cylinder != 0;
  case REG_SWITCHED: return switched;
  case REG_TACH: {
    if (!spinning())
      return false;
    uint32_t n = cellsOnCylinder(cylinder);
    return ((cell % n) * 120 / n) & 1;
  }
  case REG_RDDATA0:
  case REG_RDDATA1:
    return readBit(cell);
  case REG_SIDES: return true;
  case REG_READY: return !spinning();
  case REG_DRVIN: return false;
  }

  if (unhandled)
    unhandled(false, addr);
  return true;
}

void Disk35::strobe(uint8_t addr)
{
  if (!present)
    return;

  bool v = addr & 0x08;
  switch (addr & 7) {
  case CTL_DIRTN:
    stepOut = v;
    return;
  case CTL_SWITCHED:
    if (v) {
      switched = false;
      return;
    }
    break;
  case CTL_STEP:
    if (!v) {
      if (stepOut && cylinder > 0)
        cylinder--;
      else if (!stepOut && cylinder < 79)
        cylinder++;
      return;
    }
    break;
  case CTL_MOTORON:
    // "The motor will run only if the drive is enabled and a disk is in
    // place" (IM III p. III-36). We only see strobes while the drive's
    // enabled.
    motorOn = !v && image;
    return;
  case CTL_EJECT:
    if (v) {
      eject();
      return;
    }
    break;
  }

  if (unhandled)
    unhandled(true, addr);
}

void Disk35::lines(uint8_t addr)
{
  if (addr == REG_RDDATA0)
    head = 0;
  else if (addr == REG_RDDATA1)
    head = 1;
}

// Where a cell is on its track. The IWM almost always asks for the cell
// after the last one, so we step from there instead of dividing: a
// 64-bit divide is a library call on the Teensy, and this runs for
// every bit, so we need to keep the overhead to a minimum.
uint32_t Disk35::position(Track *t, int64_t cell)
{
  uint32_t pos;
  if (t == lastTrack && cell == lastCell + 1) {
    pos = lastPos + 1;
    if (pos >= t->count)
      pos = 0;
  } else {
    pos = (uint32_t)(cell % t->count);
  }
  lastTrack = t;
  lastCell = cell;
  lastPos = pos;
  return pos;
}

uint8_t Disk35::readBit(int64_t cell)
{
  if (!spinning())
    return 0;
  Track *t = track(cylinder, head);
  uint32_t pos = position(t, cell);
  return (t->bits[pos >> 3] >> (7 - (pos & 7))) & 1;
}

void Disk35::writeBit(int64_t cell, uint8_t bit)
{
  if (!spinning() || writeProtect)
    return;
  Track *t = track(cylinder, head);
  uint32_t pos = position(t, cell);
  uint8_t mask = 0x80 >> (pos & 7);
  if (bit)
    t->bits[pos >> 3] |= mask;
  else
    t->bits[pos >> 3] &= ~mask;
  t->dirty = true;
  writes++;
}

// Three bytes at a time are four 6-bit values: the top two bits of
// each, then the low six of each. Each byte is XORed with one of three
// running sums first, and the sums go at the end the same way (the
// last group is just two bytes, so 524 bytes make 699 values, and then
// the 4 for the sums).
void Disk35::encodeSector(const uint8_t in[524], uint8_t out[703])
{
  uint32_t c1 = 0, c2 = 0, c3 = 0;
  int o = 0;
  for (int i = 0; i < 524;) {
    // c1 rotates left, and the bit that went around carries into c3
    c1 = (c1 & 0xFF) << 1;
    if (c1 & 0x100) c1++;

    uint8_t a = in[i++];
    c3 += a;
    if (c1 > 0xFF) { c3++; c1 &= 0xFF; }
    a ^= c1;

    uint8_t b = in[i++];
    c2 += b;
    if (c3 > 0xFF) { c2++; c3 &= 0xFF; }
    b ^= c3;

    bool three = i < 524;
    uint8_t c = 0;
    if (three) {
      c = in[i++];
      c1 += c;
      if (c2 > 0xFF) { c1++; c2 &= 0xFF; }
      c ^= c2;
    }

    out[o++] = ((a >> 2) & 0x30) | ((b >> 4) & 0x0C) | ((c >> 6) & 0x03);
    out[o++] = a & 0x3F;
    out[o++] = b & 0x3F;
    if (three)
      out[o++] = c & 0x3F;
  }
  c1 &= 0xFF;
  c2 &= 0xFF;
  c3 &= 0xFF;
  out[o++] = ((c3 >> 2) & 0x30) | ((c2 >> 4) & 0x0C) | ((c1 >> 6) & 0x03);
  out[o++] = c3 & 0x3F;
  out[o++] = c2 & 0x3F;
  out[o++] = c1 & 0x3F;
}

// The other direction, and false if the sums don't match
bool Disk35::decodeSector(const uint8_t in[703], uint8_t out[524])
{
  uint32_t c1 = 0, c2 = 0, c3 = 0;
  int n = 0;
  for (int i = 0; i < 524;) {
    uint8_t hi = in[n++];
    uint8_t a = in[n++] | ((hi << 2) & 0xC0);
    uint8_t b = in[n++] | ((hi << 4) & 0xC0);
    bool three = i + 2 < 524;
    uint8_t c = three ? (in[n++] | ((hi << 6) & 0xC0)) : 0;

    c1 = (c1 & 0xFF) << 1;
    if (c1 & 0x100) c1++;

    a ^= c1;
    c3 += a;
    if (c1 > 0xFF) { c3++; c1 &= 0xFF; }
    out[i++] = a;

    b ^= c3;
    c2 += b;
    if (c3 > 0xFF) { c2++; c3 &= 0xFF; }
    out[i++] = b;

    if (three) {
      c ^= c2;
      c1 += c;
      if (c2 > 0xFF) { c1++; c2 &= 0xFF; }
      out[i++] = c;
    }
  }
  c1 &= 0xFF;
  c2 &= 0xFF;
  c3 &= 0xFF;
  uint8_t hi = in[n++];
  uint8_t s3 = in[n++] | ((hi << 2) & 0xC0);
  uint8_t s2 = in[n++] | ((hi << 4) & 0xC0);
  uint8_t s1 = in[n++] | ((hi << 6) & 0xC0);
  return s1 == c1 && s2 == c2 && s3 == c3;
}

// Puts bits on a track, MSB first
struct BitWriter {
  uint8_t *bits;
  uint32_t pos, count;
  void put(uint8_t v, int n) {
    for (int i = 0; i < n && pos < count; i++, pos++) {
      if (i < 8 && (v & (0x80 >> i)))
        bits[pos >> 3] |= 0x80 >> (pos & 7);
    }
  }
  void sync(int groups) {
    for (int i = 0; i < groups; i++)
      put(0xFF, 10);
  }
};

void Disk35::buildTrack(uint8_t cyl, uint8_t side, Track *t)
{
  t->count = cellsOnCylinder(cyl);
  t->bits = (uint8_t *)gsCalloc((t->count + 7) / 8, 1);
  t->dirty = false;
  // The back side of a single-sided disk is blank
  if (side >= sides)
    return;

  uint8_t n = sectorsOnCylinder(cyl);
  uint8_t format = (sides == 2) ? FORMAT_TWO_SIDES : FORMAT_ONE_SIDE;

  // 2:1 interleave: sector s is in slot 2s, wrapping around to the odd
  // slots when n is even
  uint8_t order[12];
  for (uint8_t s = 0; s < n; s++)
    order[(2 * s) % n + ((n % 2 == 0 && 2 * s >= n) ? 1 : 0)] = s;

  BitWriter w = { t->bits, 0, t->count };
  for (uint8_t slot = 0; slot < n; slot++) {
    uint8_t s = order[slot];
    uint8_t trk = cyl & 0x3F;
    uint8_t sideTrk = (side << 5) | (cyl >> 6);

    w.sync(SYNC_PER_SECTOR);
    w.put(0xD5, 8); w.put(0xAA, 8); w.put(0x96, 8);
    w.put(gcrByte[trk], 8);
    w.put(gcrByte[s], 8);
    w.put(gcrByte[sideTrk], 8);
    w.put(gcrByte[format], 8);
    w.put(gcrByte[(trk ^ s ^ sideTrk ^ format) & 0x3F], 8);
    w.put(0xDE, 8); w.put(0xAA, 8);

    w.sync(5);
    w.put(0xD5, 8); w.put(0xAA, 8); w.put(0xAD, 8);
    w.put(gcrByte[s], 8);
    uint8_t raw[524], enc[703];
    memset(raw, 0, 12);   // tag bytes
    memcpy(raw + 12, image + blockFor(cyl, side, s) * 512, 512);
    encodeSector(raw, enc);
    for (int i = 0; i < 703; i++)
      w.put(gcrByte[enc[i]], 8);
    w.put(0xDE, 8); w.put(0xAA, 8); w.put(0xFF, 8);
  }
  while (w.pos + 10 <= w.count)
    w.sync(1);
  while (w.pos < w.count)
    w.put(0xFF, 1);
}

// Reads the track like IWM (a shift register that latches once its
// top bit is set) for two revolutions to get a full track read in order
bool Disk35::decodeTrack(uint8_t cyl, uint8_t side, Track *t)
{
  static uint8_t fromGcr[256];
  static bool tableBuilt = false;
  if (!tableBuilt) {
    memset(fromGcr, 0xFF, sizeof(fromGcr));
    for (int i = 0; i < 64; i++)
      fromGcr[gcrByte[i]] = i;
    tableBuilt = true;
  }
  if (side >= sides)
    return true;

  uint32_t max = t->count * 2 / 8;
  uint8_t *nibs = (uint8_t *)malloc(max);
  uint32_t count = 0;
  uint8_t shift = 0;
  for (uint32_t i = 0; i < t->count * 2 && count < max; i++) {
    uint32_t pos = i % t->count;
    shift = (shift << 1) | ((t->bits[pos >> 3] >> (7 - (pos & 7))) & 1);
    if (shift & 0x80) {
      nibs[count++] = shift;
      shift = 0;
    }
  }

  uint8_t n = sectorsOnCylinder(cyl);
  bool found[12] = { false };
  bool ok = true;
  for (uint32_t i = 0; i + 10 < count; i++) {
    if (nibs[i] != 0xD5 || nibs[i + 1] != 0xAA || nibs[i + 2] != 0x96)
      continue;
    uint8_t f[5];
    bool good = true;
    for (int k = 0; k < 5; k++) {
      f[k] = fromGcr[nibs[i + 3 + k]];
      if (f[k] == 0xFF) good = false;
    }
    if (!good || ((f[0] ^ f[1] ^ f[2] ^ f[3]) & 0x3F) != f[4])
      continue;
    uint8_t trk = f[0] | ((f[2] & 1) << 6);
    uint8_t s = f[1];
    if (trk != cyl || ((f[2] >> 5) & 1) != side || s >= n || found[s])
      continue;

    // The data field follows within a few sync groups
    uint32_t d = i + 10;
    while (d + 3 < count && d < i + 40 &&
           !(nibs[d] == 0xD5 && nibs[d + 1] == 0xAA && nibs[d + 2] == 0xAD))
      d++;
    if (d + 4 + 703 > count || nibs[d] != 0xD5 || fromGcr[nibs[d + 3]] != s)
      continue;
    uint8_t enc[703], raw[524];
    for (int k = 0; k < 703; k++) {
      enc[k] = fromGcr[nibs[d + 4 + k]];
      if (enc[k] == 0xFF) good = false;
    }
    if (!good || !decodeSector(enc, raw))
      continue;

    uint32_t b = blockFor(cyl, side, s);
    if (memcmp(image + b * 512, raw + 12, 512)) {
      memcpy(image + b * 512, raw + 12, 512);
      blockDirty[b] = true;
    }
    found[s] = true;
  }
  free(nibs);

  for (uint8_t s = 0; s < n; s++) {
    if (!found[s]) {
      badSectors++;
      ok = false;
    }
  }
  return ok;
}

bool Disk35::Serialize(int8_t fd)
{
  const char *name = diskName();
  uint8_t len = strlen(name) < MAXPATH ? strlen(name) : 0;

  if (!flush())
    return false;
  serializeMagic(DISK35MAGIC);
  serialize8(len);
  if (len && g_filemanager->write(fd, name, len) != len)
    goto err;
  serialize8(cylinder);
  serialize8(head);
  serialize8(motorOn);
  serialize8(stepOut);
  serialize8(switched);
  serializeMagic(DISK35MAGIC);
  return true;

 err:
  return false;
}

bool Disk35::Deserialize(int8_t fd)
{
  char name[MAXPATH];
  uint8_t len;

  deserializeMagic(DISK35MAGIC);
  deserialize8(len);
  if (len >= MAXPATH || (len && g_filemanager->read(fd, name, len) != len))
    goto err;
  name[len] = 0;
  eject();
  if (len && !insert(name))
    goto err;
  deserialize8(cylinder);
  deserialize8(head);
  deserialize8(motorOn);
  deserialize8(stepOut);
  deserialize8(switched);
  if (cylinder > 79 || head > 1)
    goto err;
  deserializeMagic(DISK35MAGIC);
  return true;

 err:
  return false;
}
