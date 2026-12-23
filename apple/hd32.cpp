#include "hd32.h"

/* AppleWin 32-MB hard drive emulation.
 *
 * cf. https://github.com/AppleWin/AppleWin/tree/master/firmware/HDD
 *
 *
 * General interface is outlined in 
 *   https://github.com/AppleWin/AppleWin/blob/master/source/Harddisk.cpp
 */

#ifdef TEENSYDUINO
#include <Arduino.h>
#include "teensy-println.h"
#include "iocompat.h"
#else
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#endif

#include "serialize.h"

#include "globals.h"
#include "appleui.h"
#include "cpu.h"

#include "hd32-rom.h"

#define HD32_BLOCKSIZE 512

#define HD32MAGIC 0xF5

#define DEVICE_OK 0x00
#define DEVICE_UNKNOWN_ERROR 0x28
#define DEVICE_IO_ERROR 0x27
#define DEVICE_WRITE_PROTECTED 0x2B
#define DEVICE_OFF_LINE 0x2F

// Switches...
#define HD32_EXEC_RETSTAT 0x0
#define HD32_STATUS 0x1
#define HD32_COMMAND 0x2
#define HD32_UNITNUM 0x3
#define HD32_LBBUF 0x4
#define HD32_HBBUF 0x5
#define HD32_LBBLOCKNUM 0x6
#define HD32_HBBLOCKNUM 0x7
#define HD32_NEXTBYTE 0x8
#define HD32_NBLOCKS_LO 0x9 // read-only: image size in blocks, for STATUS
#define HD32_NBLOCKS_HI 0xA

// The slot ROM (apple/hd32rom.s) makes no reference to its own address, so
// one image serves any slot, but two things in it depend on how the machine
// is configured and the ROM has no way to learn them: which slot it is in
// (its registers are at $C080 + slot*16) and where the floppy controller is
// (the boot fallback). loadROM fills both in. The source pins these offsets
// with .assert, and loadROM checks the opcodes before touching anything.
#define HD32ROM_LDX_SLOT   0x0E // ldx #slot*16: the immediate is the next byte
#define HD32ROM_JMP_FLOPPY 0x40 // jmp $Cs00: the target is the next two bytes

// Commands
#define CMD_STATUS 0x0
#define CMD_READ 0x1
#define CMD_WRITE 0x2
#define CMD_FORMAT 0x3

HD32::HD32(MMU *mmu)
{
  this->mmu = mmu;
  fd[0] = fd[1] = -1;   // so the Reset() below ejects against "no image", not garbage
  activityUntil[0] = activityUntil[1] = 0;
  transfers[0] = transfers[1] = 0;
  unflushed = false;
  writes = writesAtCheck = 0;
  nextFlushCheck = 0;
  Reset();
}

HD32::~HD32()
{
}

bool HD32::Serialize(int8_t fd)
{
  serializeMagic(HD32MAGIC);
  serialize8(driveSelected);
  serialize8(unitSelected);
  serialize8(command);
  serialize8(enabled);
  serialize8(errorState[0]);
  serialize8(errorState[1]);
  serialize16(memBlock[0]);
  serialize16(memBlock[1]);
  serialize32(cursor[0]);
  serialize32(cursor[1]);

  for (int i=0; i<2; i++) {
    const char *fn = diskName(i);
    serializeString(fn);
  }
  serializeMagic(HD32MAGIC);
  return true;

 err:
  return false;
}

bool HD32::Deserialize(int8_t fd)
{
  uint8_t wasEnabled, wasError[2];

  deserializeMagic(HD32MAGIC);

  deserialize8(driveSelected);
  deserialize8(unitSelected);
  deserialize8(command);
  deserialize8(wasEnabled);
  deserialize8(wasError[0]);
  deserialize8(wasError[1]);
  deserialize16(memBlock[0]);
  deserialize16(memBlock[1]);
  deserialize32(cursor[0]);
  deserialize32(cursor[1]);
  
  cachedBlockNum = -1; // just invalidate the cache; it will reload...

  for (int i=0; i<2; i++) {
    char buf[MAXPATH];
    deserializeString(buf);
    // An empty drive has a NULL or empty string name. If we opened
    //that, then the file manager would give the same fd to the next
    //image that's opened...
    if (buf[0])
      insertDisk(i, (char *)buf);
    else
      ejectDisk(i);
  }
  // insertDisk() sets these
  enabled = wasEnabled;
  errorState[0] = wasError[0];
  errorState[1] = wasError[1];

  deserializeMagic(HD32MAGIC);
  
  return true;
 err:
  return false;
}

void HD32::Reset()
{
  enabled = 1;

  // Close any open images cleanly rather than dropping the descriptors: Reset
  // now runs on every cold boot / reboot (see AppleVM::Reset), so leaking here
  // would leak a file handle per reboot.
  ejectDisk(0);
  ejectDisk(1);
  errorState[0] = errorState[1] = 0;
  memBlock[0] = memBlock[1] = 0;
  diskBlock[0] = diskBlock[1] = 0;
  driveSelected = 0;
  command = CMD_STATUS;

  cachedBlockNum = -1;
  cachedBlockDrive = -1;

  for (uint8_t d = 0; d < 2; d++) {
    if (activityUntil[d]) {
      activityUntil[d] = 0;
      g_ui->drawOnOffUIElement(d ? UIeHD2_activity : UIeHD_activity, false);
    }
  }
}

// A block transfer lights the activity LED; maintenance() puts it out
// after a quiet spell long enough to be seen.
#define HD_ACTIVITY_CYCLES 100000   // about a tenth of a second at 1x

void HD32::noteActivity(uint8_t drive)
{
  transfers[drive]++;
  // No UI (the IIgs front end), so no light
  if (!g_ui)
    return;
  if (!activityUntil[drive])
    g_ui->drawOnOffUIElement(drive ? UIeHD2_activity : UIeHD_activity, true);
  activityUntil[drive] = g_cpu->cycles + HD_ACTIVITY_CYCLES;
}

void HD32::maintenance(int64_t cycles)
{
  for (uint8_t d = 0; d < 2; d++) {
    if (activityUntil[d] && cycles > activityUntil[d]) {
      activityUntil[d] = 0;
      g_ui->drawOnOffUIElement(d ? UIeHD2_activity : UIeHD_activity, false);
    }
  }
  // periodic flushes when idle
  if (unflushed && cycles >= nextFlushCheck) {
    if (writes == writesAtCheck) {
      g_filemanager->flush();
      unflushed = false;
    }
    writesAtCheck = writes;
    nextFlushCheck = cycles + 2 * 1023000;
  }
}

uint8_t HD32::readSwitches(uint8_t s)
{
  uint8_t ret = DEVICE_OK;

  if (!enabled) {
    return DEVICE_IO_ERROR;
  }

  switch (s) {
  case HD32_EXEC_RETSTAT:
    switch (command) {
    case CMD_STATUS:
      // set ret to DEVICE_IO_ERROR & set error state=true if no image loaded
      if (fd[driveSelected] == -1) {
	// Nothing inserted
	ret = DEVICE_IO_ERROR;
	errorState[driveSelected] = 1;
      } else {
	ret = DEVICE_OK;
	errorState[driveSelected] = 0;
      }
      break;

    case CMD_READ:
      // FIXME: a raw image's blocks past its end fail in the read itself
      errorState[driveSelected] = 0;
      ret = DEVICE_OK;
      noteActivity(driveSelected);

      cursor[driveSelected] = diskBlock[driveSelected] * HD32_BLOCKSIZE;
      if (pastEnd() || !readBlockFromSelectedDrive()) {
	ret = DEVICE_IO_ERROR;
	errorState[driveSelected] = 1;
      }
      break;
      
    case CMD_WRITE:
      // Clear any stale error first (as CMD_READ/CMD_STATUS do): the driver ROM
      // reports success/failure from errorState via HD32_STATUS, so a leftover 1
      // from an earlier call (e.g. an unhandled SmartPort command hitting the
      // default case) would make a perfectly good write look like an I/O error.
      errorState[driveSelected] = 0;
      ret = DEVICE_OK;
      if (fd[driveSelected] != -1 && locked[driveSelected]) {
	ret = DEVICE_WRITE_PROTECTED;
	errorState[driveSelected] = 1;
	break;
      }
      noteActivity(driveSelected);
      if (pastEnd() || !writeBlockToSelectedDrive()){
	ret = DEVICE_IO_ERROR;
	errorState[driveSelected] = 1;
      }
      break;

    case CMD_FORMAT:
      // Currently ignored. FIXME: make this zero out a 32MB file?
      break;

    default:
      errorState[driveSelected] = 1;
      ret = DEVICE_UNKNOWN_ERROR;
      break;

    }

#ifndef TEENSYDUINO
    // AIIE_HD_TRACE in the environment logs every command the card runs,
    // for finding out what a program asked for when it reports a disk error.
    {
      static int trace = -1;
      if (trace < 0) trace = getenv("AIIE_HD_TRACE") ? 1 : 0;
      if (trace)
	fprintf(stderr, "hd32: cmd %d unit $%02X block %u buf $%04X -> $%02X\n",
		command, unitSelected, diskBlock[driveSelected], memBlock[driveSelected], ret);
    }
#endif
    break;

  case HD32_STATUS:
    ret = errorState[driveSelected];
    break;
    
  case HD32_COMMAND:
    ret = command;
    break;

  case HD32_UNITNUM:
    ret = unitSelected;
    break;

  case HD32_LBBUF:
    ret = memBlock[driveSelected] & 0x00FF;
    break;
  case HD32_HBBUF:
    ret = ((memBlock[driveSelected] & 0xFF00) >> 8);
    break;

  case HD32_LBBLOCKNUM:
    ret = diskBlock[driveSelected] & 0x00FF;
    break;
  case HD32_HBBLOCKNUM:
    ret = ((diskBlock[driveSelected] & 0xFF00) >> 8);
    break;

  case HD32_NEXTBYTE:
    ret = readNextByteFromSelectedDrive();
    break;

  case HD32_NBLOCKS_LO:
    ret = blockCount[driveSelected] & 0xFF;
    break;
  case HD32_NBLOCKS_HI:
    ret = blockCount[driveSelected] >> 8;
    break;
  }

  return ret;
}

void HD32::writeSwitches(uint8_t s, uint8_t v)
{
  if (!enabled)
    return;

  switch (s) {
  case HD32_COMMAND:
    command = v;
    break;
  case HD32_UNITNUM:
    unitSelected = v;
    // FIXME: verify slot#?
    driveSelected = (v & 0x80) ? 1 : 0;
    break;
  case HD32_LBBUF:
    memBlock[driveSelected] = (memBlock[driveSelected] & 0xFF00) | v;
    break;
  case HD32_HBBUF:
    memBlock[driveSelected] = (memBlock[driveSelected] & 0x00FF) | (v << 8);
    break;
  case HD32_LBBLOCKNUM:
    diskBlock[driveSelected] = (diskBlock[driveSelected] & 0xFF00) | v;
    break;
  case HD32_HBBLOCKNUM:
    diskBlock[driveSelected] = (diskBlock[driveSelected] & 0x00FF) | (v << 8);
    break;
  }
}

void HD32::loadROM(uint8_t *toWhere)
{
#ifdef TEENSYDUINO
  println("loading HD32 rom");
  for (uint16_t i=0; i<=0xFF; i++) {
    toWhere[i] = pgm_read_byte(&romData[i]);
  }
#else
  printf("loading HD32 rom\n");
  memcpy(toWhere, romData, 256);
#endif

  if (toWhere[HD32ROM_LDX_SLOT] != 0xA2 || toWhere[HD32ROM_JMP_FLOPPY] != 0x4C) {
    // The image and this loader disagree about the layout. Leave the ROM
    // alone rather than patch the wrong bytes.
#ifdef TEENSYDUINO
    println("HD32 ROM layout mismatch; not patching the slot");
#else
    fprintf(stderr, "HD32 ROM layout mismatch; not patching the slot\n");
#endif
    return;
  }

  toWhere[HD32ROM_LDX_SLOT + 1] = g_slotHD32 << 4;

  if (g_slotDiskII) {
    toWhere[HD32ROM_JMP_FLOPPY + 1] = 0x00;
    toWhere[HD32ROM_JMP_FLOPPY + 2] = 0xC0 + g_slotDiskII;
  } else {
    // No floppy to fall back to: sit on the JMP instead of running off
    // into whatever follows the ROM. The BIOS is still reachable.
    toWhere[HD32ROM_JMP_FLOPPY + 1] = HD32ROM_JMP_FLOPPY;
    toWhere[HD32ROM_JMP_FLOPPY + 2] = 0xC0 + g_slotHD32;
  }
}

uint8_t HD32::readNextByteFromSelectedDrive()
{
  uint8_t ret = 0;
  
  if (fd[driveSelected] == -1) {
    return 0;
  }

  int32_t blockToRead = cursor[driveSelected] >> 9; // 512-byte block number
  if (blockToRead != cachedBlockNum || driveSelected != cachedBlockDrive) {
    int32_t fileOff = blockToRead*512 + (int32_t)hdrOffset[driveSelected];
    if (g_filemanager->lseek(fd[driveSelected], fileOff, SEEK_SET) != fileOff) {
      goto err;
    }
    ssize_t nread = g_filemanager->read(fd[driveSelected], cachedBlock, 512);
    if (nread != 512) {
      goto err;
    }
    cachedBlockNum = blockToRead;
    cachedBlockDrive = driveSelected;
  }

  ret = cachedBlock[cursor[driveSelected] & 0x1FF];
  cursor[driveSelected]++;
  return ret;

 err:
  //  memset(cachedBlock, 0, sizeof(cachedBlock));
  //  cachedBlockNum = -1;
  return false;
}

// Based on diskBlock[driveSelected]; updates cursor[driveSelected].
// Populates the local cache as well as the memory block pointed to.
bool HD32::readBlockFromSelectedDrive()
{
  if (fd[driveSelected]==-1)
    return false;

  cursor[driveSelected] = diskBlock[driveSelected] * HD32_BLOCKSIZE;
  int32_t blockToRead = cursor[driveSelected] >> 9; // 512-byte block number
  if (blockToRead != cachedBlockNum || driveSelected != cachedBlockDrive) {
    int32_t fileOff = blockToRead*512 + (int32_t)hdrOffset[driveSelected];
    if (g_filemanager->lseek(fd[driveSelected], fileOff, SEEK_SET) != fileOff) {
      goto err;
    }
    ssize_t nread = g_filemanager->read(fd[driveSelected], cachedBlock, 512);
    if (nread != 512) {
      goto err;
    }
    cachedBlockNum = blockToRead;
    cachedBlockDrive = driveSelected;
  }
  
  for (uint16_t i=0; i<HD32_BLOCKSIZE; i++) {
    mmu->write(memBlock[driveSelected] + i, cachedBlock[i]);
  }

  return true;

 err:
  //  memset(cachedBlock, 0, sizeof(cachedBlock));
  //  cachedBlockNum = -1;
  return false;
}

bool HD32::writeBlockToSelectedDrive()
{
  cachedBlockNum = -1; // just invalidate any cache we have

  if (fd[driveSelected]==-1)
    return false;

  for (uint16_t i=0; i<HD32_BLOCKSIZE; i++) {
    cachedBlock[i] = mmu->read(memBlock[driveSelected] + i);
  }
  int32_t fileOff = diskBlock[driveSelected]*HD32_BLOCKSIZE + (int32_t)hdrOffset[driveSelected];
  if (g_filemanager->lseek(fd[driveSelected], fileOff, SEEK_SET) != fileOff ||
      g_filemanager->write(fd[driveSelected], cachedBlock, HD32_BLOCKSIZE) != HD32_BLOCKSIZE) {
    // FIXME
#ifndef TEENSYDUINO
    printf("ERROR: failed to write to hd file? errno %d\n", errno);
#endif
    return false;
  }

  writes++;
  unflushed = true;
  return true;
}

void HD32::setEnabled(uint8_t e)
{
  enabled = e;
}

const char *HD32::diskName(int8_t num)
{
  if (fd[num] != -1)
    return g_filemanager->fileName(fd[num]);

  return "";
}

// A 2IMG (.2mg) file wraps the raw disk data in a header (usually 64 bytes).
// Sniff it so block 0 lands on the real data instead of the header. The layout
// is little-endian: "2IMG" magic, then at byte 8 the header length (u16), at
// byte 12 the image format (u32: 0=DOS order, 1=ProDOS order, 2=nibble), at
// byte 16 the flags (u32; bit 31 = locked), at byte 20 the ProDOS block count
// (u32), at byte 24 the data offset (u32), and at byte 28 the data length
// (u32). A comment and creator data may follow the data. HD32 is a ProDOS
// block device, so only the ProDOS-order layout is meaningful; a DOS-order or
// nibble image is flagged but still mounted at its data offset (it simply will
// not mount cleanly in ProDOS).
// Returns false when this is not a 2IMG image.
struct twoImgInfo {
  uint32_t dataOff;
  uint32_t dataLen; // 0 if the header doesn't say
  bool locked;
};

static uint32_t le32(const uint8_t *p)
{
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool sniff2mg(int8_t fd, twoImgInfo *out)
{
  uint8_t h[64];
  if (g_filemanager->lseek(fd, 0, SEEK_SET) != 0)
    return false;
  if (g_filemanager->read(fd, h, sizeof(h)) != (int)sizeof(h))
    return false;
  if (h[0] != '2' || h[1] != 'I' || h[2] != 'M' || h[3] != 'G')
    return false;

  uint32_t format  = le32(&h[12]);
  uint32_t flags   = le32(&h[16]);
  uint32_t blocks  = le32(&h[20]);
  uint32_t dataOff = le32(&h[24]);
  uint32_t dataLen = le32(&h[28]);
  uint16_t hdrLen  = h[8]  | (h[9]  << 8);

  if (dataOff == 0)                 // some writers leave data offset at 0
    dataOff = hdrLen ? hdrLen : 64; // fall back to the header length, then 64
  // and some leave the length at 0, which the block count can stand in for
  if (dataLen == 0 && format == 1)
    dataLen = blocks * HD32_BLOCKSIZE;

#ifndef TEENSYDUINO
  if (format != 1) {
    printf("WARNING: 2IMG image is not ProDOS-ordered (format %u); "
           "it will not mount cleanly as a hard disk\n", format);
  }
#endif
  out->dataOff = dataOff;
  out->dataLen = dataLen;
  out->locked = (flags & 0x80000000) != 0;
  return true;
}

bool HD32::pastEnd()
{
  return bounded[driveSelected] && diskBlock[driveSelected] >= blockCount[driveSelected];
}

void HD32::insertDisk(int8_t driveNum, const char *filename)
{
  ejectDisk(driveNum);   // also drops any cached block of the old image
  fd[driveNum] = g_filemanager->openFile(filename);
  twoImgInfo ti = { 0, 0, false };
  bool twoImg = (fd[driveNum] != -1) && sniff2mg(fd[driveNum], &ti);
  hdrOffset[driveNum] = ti.dataOff;
  bounded[driveNum] = twoImg;
  locked[driveNum] = ti.locked;
  // The ROM's STATUS call reports the volume size from the card, so measure
  // the image once here. ProDOS counts blocks in 16 bits, so a 32MB image
  // (65536 blocks) is reported as 65535, the largest ProDOS volume. A 2IMG
  // image's data ends where its header says, if that's inside the file.
  blockCount[driveNum] = 0;
  if (fd[driveNum] != -1) {
    g_filemanager->seekToEnd(fd[driveNum]);
    uint32_t size = g_filemanager->getSeekPosition(fd[driveNum]);
    if (size > hdrOffset[driveNum]) {
      uint32_t len = size - hdrOffset[driveNum];
      if (ti.dataLen && ti.dataLen < len)
        len = ti.dataLen;
      uint32_t blocks = len / HD32_BLOCKSIZE;
      blockCount[driveNum] = (blocks > 0xFFFF) ? 0xFFFF : blocks;
    }
  }
  errorState[driveNum] = 0;
  enabled = 1;
  if (g_ui) g_ui->drawOnOffUIElement(driveNum ? UIeHD2_state : UIeHD_state, false);
}

void HD32::ejectDisk(int8_t driveNum)
{
  if (fd[driveNum] != -1) {
    g_filemanager->closeFile(fd[driveNum]);
    fd[driveNum] = -1;
  }
  hdrOffset[driveNum] = 0;
  blockCount[driveNum] = 0;
  bounded[driveNum] = false;
  locked[driveNum] = false;
  if (cachedBlockDrive == driveNum) cachedBlockNum = -1;
  if (g_ui) g_ui->drawOnOffUIElement(driveNum ? UIeHD2_state : UIeHD_state, true);
}

