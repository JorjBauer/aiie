#ifndef __DISK35_H
#define __DISK35_H

#include <stdint.h>

// An Apple 3.5" 800K drive via IWM.
//
// The drive is driven by four lines: CA0, CA1, and CA2 are the IWM's
// phases 0-2, where SEL is $C031 bit 7. They address one of 16
// one-bit registers. With LSTRB (phase 3) low, the IWM reads the
// addressed register on its sense line. Pulsing LSTRB writes CA2 into
// one of the drive's control registers, addressed by CA1, CA0, and
// SEL.  Throughout this, an address is the four bits CA2 CA1 CA0 SEL.
//
// The register map comes from Inside Macintosh III (pp. III-33 to
// III-36), which documents the Mac's 400K drive, and from reading the
// 3.5" driver in the IIgs ROM 3 for the 800K drive's extra registers
// (see disk35.cpp). I have no physical IIgs and drive to check so I'm
// going from the manual for how eject, turning the motor off, and
// reading TACH work.
//
// A register I don't know reads 1, which is what an empty sense line
// should read; it goes unhandled along with any strobe we don't know.
//
// The disk is a ProDOS-order block image (.po, or .2mg holding one) of
// 800K, or 400K for a single-sided disk. We build each track's GCR bits
// from the blocks the first time the head reads it: 80 cylinders in
// five speed zones of 16, with 12 sectors per side in the outer zone
// down to 8 in the inner, with 2:1 interleave. Each sector is 12 tag
// bytes (we write zeros) and 512 data bytes, encoded 3 bytes to 4
// nibbles with a running three-byte checksum.
//
// Bits written by the IWM are stored, and flush() decodes the tracks
// that changed and writes back the sectors that read cleanly.
//
// FIXME: steps and spin-up happen instantaneously, and I haven't tested
// formatting disks or using single-sided ones yet. Writes get to the image
// file only once the disk is ejected or the emulator quits.
//
// The image file loads via g_filemanager so this works on the Teensy
// too. The image and its tracks come from gsCalloc (PSRAM there).
// FIXME: the file manager can't open a file read-only, so a locked
// disk is only one whose .2mg header says it should be...

class Disk35 {
 public:
  Disk35();
  ~Disk35();

  // Open the image read-write if possible and read-only (locked)
  // otherwise. Returns false if it isn't a 400K or 800K block image.
  bool insert(const char *path);
  void eject();
  bool flush();
  bool hasDisk() { return image != 0; }
  // The image's path, or "" if nothing is in the drive
  const char *diskName() { return image ? path : ""; }

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  // The sense line for an address (above), at the given 2us cell on
  // the disk's clock
  bool sense(uint8_t addr, int64_t cell);
  // LSTRB: CA2 is written to the control register at addr
  void strobe(uint8_t addr);
  // The address lines changed. The data head follows the last read
  // data register addressed.
  void lines(uint8_t addr);

  // The disk is spining and has a disk in it
  bool spinning() { return motorOn && image; }
  uint8_t readBit(int64_t cell);
  void writeBit(int64_t cell, uint8_t bit);

  bool present;
  bool writeProtect;

  uint8_t cylinder;
  uint8_t head;
  bool motorOn;
  // write tracking so we can find idle times and flush
  uint32_t writes;
  bool stepOut;       // the step direction is toward cylinder 0
  bool switched;      // a disk went in since the host last cleared this

  // A sense read (isStrobe false) or strobe we don't handle
  void (*unhandled)(bool isStrobe, uint8_t addr);

  // Sectors flush() couldn't decode since the last insert
  int badSectors;

  static void encodeSector(const uint8_t in[524], uint8_t out[703]);
  static bool decodeSector(const uint8_t in[703], uint8_t out[524]);
  static uint8_t sectorsOnCylinder(uint8_t cyl) { return 12 - cyl / 16; }
  static uint32_t cellsOnCylinder(uint8_t cyl);

 protected:
  struct Track {
    uint8_t *bits;    // MSB first
    uint32_t count;   // cells in a revolution
    bool dirty;
  };

  Track *track(uint8_t cyl, uint8_t side);
  uint32_t position(Track *t, int64_t cell);
  void buildTrack(uint8_t cyl, uint8_t side, Track *t);
  bool decodeTrack(uint8_t cyl, uint8_t side, Track *t);
  uint32_t blockFor(uint8_t cyl, uint8_t side, uint8_t sector);
  void freeTracks();

  uint8_t *image;     // the blocks
  uint32_t imageSize;
  uint8_t sides;
  bool *blockDirty;
  int8_t fd;
  uint32_t dataOffset;  // past a .2mg header
  char *path;           // the image file, NULL, or ""

  Track tracks[160];    // cylinder * 2 + side

  // The last cell read or written, and where it was on its track
  Track *lastTrack;
  int64_t lastCell;
  uint32_t lastPos;
};

#endif
