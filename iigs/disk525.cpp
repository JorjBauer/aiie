#include <stdio.h>
#include <string.h>

#include "disk525.h"
#include "woz-serializer.h"
#include "globals.h"
#include "serialize.h"

#define DISK525MAGIC 0x52

// The last quarter track the head can physically seek to (see magnets)
#define MAX_QUARTER_TRACK ((35 * 2 - 1) * 2)

Disk525::Disk525()
{
  present = false;
  quarterTrack = 0;
  disk = NULL;
  writeProt = false;
  curWozTrack = 0xFF;
  driveSpinupCell = 0;
  deliveredDiskBits = 0;
  noiseBits = 0;
  noiseState = 0x9E3779B9;
}

Disk525::~Disk525()
{
  eject();
}

bool Disk525::insert(const char *path)
{
  eject();
  disk = new WozSerializer();
  if (!disk->readFile(path, true, T_AUTO)) {
    delete disk;
    disk = NULL;
    return false;
  }
  present = true;

  // Honor the WOZ INFO chunk's write-protect flag. Several copy
  // protections (e.g. Wings of Fury's $C08D handshake) check the
  // WP bits shifted in by the LSS and fail on a writable emulation
  // of an originally-protected disk.
  writeProt = disk->isWriteProtected();

  moved();
  return true;
}

void Disk525::eject()
{
  if (!disk)
    return;
  disk->flush();
  delete disk;
  disk = NULL;
  curWozTrack = 0xFF;
}

const char *Disk525::diskName()
{
  return disk ? disk->diskName() : "";
}

bool Disk525::flush()
{
  return disk ? disk->flush() : true;
}

void Disk525::moved()
{
  curWozTrack = disk ? disk->dataTrackNumberForQuarterTrack(quarterTrack) : 0xFF;
}

void Disk525::spinUp(int64_t cell)
{
  // If the drive isn't already spinning, then start keeping track of how
  // many bits we've delivered (so we can honor the disk bit-delivery time
  // that might be in the Woz disk image).
  driveSpinupCell = cell;
  deliveredDiskBits = 0;
}

int64_t Disk525::calcExpectedBits(int64_t cell)
{
  return (cell - driveSpinupCell) - deliveredDiskBits;
}

uint8_t Disk525::nextDiskBit()
{
  deliveredDiskBits++;
  return disk->nextDiskBit(curWozTrack);
}

void Disk525::writeNextWozBit(uint8_t bit)
{
  deliveredDiskBits++;
  disk->writeNextWozBit(curWozTrack, bit);
}

void Disk525::skipBits(int64_t n)
{
  while (n-- > 0)
    nextDiskBit();
}

uint8_t Disk525::noise()
{
  noiseState ^= noiseState << 13;
  noiseState ^= noiseState >> 17;
  noiseState ^= noiseState << 5;
  return (noiseState >> 7) & 1;
}

void Disk525::magnets(uint8_t on)
{
  if (!present || !(on & 0x0F))
    return;

  // Magnet (n) pulls the head to the quarter tracks that are (2n mod
  // 8).  Each magnet that's on will pull from -3 to +3 quarter tracks
  // away; the one 4 away is straight across and has no effect. The
  // head settles where the pulls balance, so two adjacent magnets
  // will hold it halfway between them.
  int pull = 0, count = 0;
  for (int n = 0; n < 4; n++) {
    if (!(on & (1 << n)))
      continue;
    int d = ((n * 2 - quarterTrack) % 8 + 8) % 8;   // 0..7 ahead of the head
    if (d == 4)
      continue;
    pull += (d > 4) ? d - 8 : d;
    count++;
  }
  if (!count)
    return;
  // A pull that doesn't divide evenly (three magnets on) rounds toward
  // where the head was
  int qt = quarterTrack + pull / count;

  // Cap at 35 tracks (a normal disk size). Some drives let you go farther,
  // and we could support that by increasing this limit, but the images
  // would be different too, so there would be more work to abstract out...
  if (qt > MAX_QUARTER_TRACK)
    qt = MAX_QUARTER_TRACK;
  if (qt < 0)
    qt = 0;
  if (qt != quarterTrack) {
    quarterTrack = qt;
    moved();
  }
}

bool Disk525::Serialize(int8_t fd)
{
  const char *name = diskName();
  uint8_t len = (name && strlen(name) < MAXPATH) ? strlen(name) : 0;

  if (!flush())
    return false;
  serializeMagic(DISK525MAGIC);
  serialize8(len);
  if (len && g_filemanager->write(fd, name, len) != len)
    goto err;
  serialize8(present);
  serialize8(quarterTrack);
  serialize64(driveSpinupCell);
  serialize64(deliveredDiskBits);
  serialize64(noiseBits);
  serialize32(noiseState);

  if (disk && !disk->Serialize(fd))
    goto err;
  serializeMagic(DISK525MAGIC);
  return true;

 err:
  return false;
}

bool Disk525::Deserialize(int8_t fd)
{
  char name[MAXPATH];
  uint8_t len;

  deserializeMagic(DISK525MAGIC);
  deserialize8(len);
  if (len >= MAXPATH || (len && g_filemanager->read(fd, name, len) != len))
    goto err;
  name[len] = 0;
  eject();
  if (len && !insert(name))
    goto err;
  deserialize8(present);
  deserialize8(quarterTrack);
  deserialize64(driveSpinupCell);
  deserialize64(deliveredDiskBits);
  deserialize64(noiseBits);
  deserialize32(noiseState);
  if (quarterTrack > MAX_QUARTER_TRACK)
    goto err;
  moved();
  if (disk && !disk->Deserialize(fd))
    goto err;
  deserializeMagic(DISK525MAGIC);
  return true;

 err:
  return false;
}
