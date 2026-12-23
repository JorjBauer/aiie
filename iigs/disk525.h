#ifndef __DISK525_H
#define __DISK525_H

#include <stdint.h>

class WozSerializer;

// An Apple 5.25" drive run by the IWM. The disk is read by wozzle, so 
// anything the wozzle library reads (.woz, .dsk, .do, .po, or .nib) is
// supported. Its bits are 4us cells.
//
// This is a rework of apple/diskii.cpp; the IWM does the work of the
// Disk II controller's state machine, so this separates the physical
// drive from the read logic.
//
// FIXME: this doesn't properly time the stepper motor moves (it moves
// instantaneously).

class Disk525 {
 public:
  Disk525();
  ~Disk525();

  // Returns false if wozzle can't read it
  bool insert(const char *path);
  void eject();
  bool flush();
  bool hasDisk() { return disk != 0; }
  // One of: the image's path, NULL, or ""
  const char *diskName();

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  // The four phase lines, one bit each
  void magnets(uint8_t on);

  // The motor started at this cell (4us cells of the master clock)
  void spinUp(int64_t cell);
  // Bits the disk has turned past the head since the last time we read
  int64_t calcExpectedBits(int64_t cell);
  // The track that the head is over
  bool onTrack() { return disk && curWozTrack != 0xFF; }

  uint8_t nextDiskBit();
  void writeNextWozBit(uint8_t bit);

  void skipBits(int64_t n);
  uint8_t noise();
  
  int64_t noiseBits;    // noise bits read since the head left a track
  // Bit count since the drive spun up, for tests
  int64_t bitsDelivered() { return deliveredDiskBits; }

  // The write-protect switch, which the IWM reads on its sense line
  bool writeProtected() { return !disk || writeProt; }

  bool present;
  uint8_t quarterTrack;

 protected:
  void moved();

  WozSerializer *disk;
  bool writeProt;
  uint8_t curWozTrack;  // the image's track under the head, or 0xFF for none
  int64_t driveSpinupCell;
  int64_t deliveredDiskBits;
  uint32_t noiseState;
};

#endif
