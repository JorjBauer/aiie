#include <stddef.h>
#include <stdio.h>

#include "iwm.h"
#include "globals.h"
#include "serialize.h"

#define IWMMAGIC 0x1E

// Mode register bits, Table 7-6 (p. 156)
#define MODE_LATCH  0x01
#define MODE_ASYNC  0x02
#define MODE_NOTIMER 0x04
#define MODE_FAST   0x08

// The one-second timer is 2^23 FCLK periods (spec p. 8), and FCLK is
// half the master clock
#define TIMER_TICKS (1LL << 24)

// A 2us cell is 14 FCLK periods, which is 28 ticks of the master clock
#define UNIT_TICKS 28

// When the drive spins down, we also need to be sure its contents are flushed
#define FLUSHDELAY TIMER_TICKS

// A 5.25" drive's 4us cell, counted from the 2us units
#define CELL525(unit) ((unit) / 2)

// If we pause reading for more than this many units, we drop data and
// skip ahead since nothing could have read them
#define MAX_CATCHUP 4096

static const int64_t noClock = 0;

IWM::IWM()
{
  clock = &noClock;
  sel35 = sel = false;
  // One 3.5" drive for now
  drive35[1].present = false;
  flushAt[0] = flushAt[1] = 0;
  Reset();
}

void IWM::Reset()
{
  q6 = q7 = false;
  motorOn = false;
  offAt = 0;
  drive2 = false;
  phases = 0;
  mode = 0;
  lastUnit = *clock / UNIT_TICKS;
  shift = data = 0;
  holdUntil = 0;
  writing = false;
  writeShift = writeBits = 0;
  bufferFull = false;
  underrun = false;
}

bool IWM::flush()
{
  bool ok = true;
  for (int i = 0; i < 2; i++) {
    ok = drive35[i].flush() && ok;
    ok = drive525[i].flush() && ok;
  }
  return ok;
}

void IWM::maintenance()
{
  for (int i = 0; i < 2; i++) {
    if (flushAt[i] && *clock > flushAt[i]) {
      drive525[i].flush();
      flushAt[i] = 0;
    }
  }
}

void IWM::queueFlush(int i)
{
  if (drive525[i].hasDisk()) {
    flushAt[i] = *clock + FLUSHDELAY;
    if (flushAt[i] == 0)
      flushAt[i] = 1; // fudge magic number; 0 is "don't flush"
  }
}

// The drive stays enabled for a second after $C0E8, unless the mode
// register turns the timer off
bool IWM::enabled()
{
  return motorOn || *clock < offAt;
}

int8_t IWM::activeDrive()
{
  if (drive())
    return drive2 ? 1 : 0;
  if (drive5())
    return drive2 ? 3 : 2;
  return -1;
}

// The 3.5" drive's address lines: CA2 CA1 CA0 are phases 2-0, then SEL
uint8_t IWM::address()
{
  return ((phases & 7) << 1) | (sel ? 1 : 0);
}

// The 3.5" drive that's enabled, if any
Disk35 *IWM::drive()
{
  if (!sel35 || !enabled())
    return NULL;
  return &drive35[drive2 ? 1 : 0];
}

// The 5.25" drive that's enabled, if any.
//
// Phases 1 and 3 together are the SmartPort bus's enable, and the
// 5.25" drive stays off the lines if that's the enabled. We know that
// from ROM 3: it turns them on with the drive enabled and the 5.25"
// drives selected (FF/59C4), and then waits for the sense line to
// read 1 with no timeout (FF/581C).
Disk525 *IWM::drive5()
{
  if (sel35 || !enabled() || (phases & 0x0A) == 0x0A)
    return NULL;
  Disk525 *d = &drive525[drive2 ? 1 : 0];
  return d->present ? d : NULL;
}

// Something on the drive lines changed: the 3.5" drive's address, or
// the 5.25" drive's stepper
void IWM::lines()
{
  Disk35 *d = drive();
  if (d) d->lines(address());
  Disk525 *d5 = drive5();
  if (d5) d5->magnets(phases);
}

void IWM::setDiskReg(uint8_t v)
{
  catchUp();
  sel = v & 0x80;
  bool was35 = sel35;
  sel35 = v & 0x40;
  // The 5.25" drives' enable follows this bit, so the selected one
  // starts (or stops)
  if (was35 && !sel35 && motorOn)
    drive525[drive2 ? 1 : 0].spinUp(CELL525(lastUnit));
  if (!was35 && sel35 && motorOn)
    queueFlush(drive2 ? 1 : 0);
  lines();
}

// One bit cell, ending at the given unit
void IWM::cell(int64_t unit)
{
  Disk35 *d = drive();
  Disk525 *d5 = drive5();
  bool turning = (d && d->spinning()) || d5;
  int64_t cellNum = (mode & MODE_FAST) ? unit : unit / 2;

  if (q7) {
    uint8_t bit = 0;
    if (sync()) {
      // A byte written goes out from the next cell, and zeros go out
      // when there's nothing new to write
      if (bufferFull) {
        writeShift = data;
        writeBits = 8;
        bufferFull = false;
      }
      if (writeBits) {
        bit = writeShift >> 7;
        writeShift <<= 1;
        writeBits--;
      }
    } else {
      if (!writing)
        return;
      bit = writeShift >> 7;
      writeShift <<= 1;
      if (++writeBits == 8) {
        writeBits = 0;
        if (bufferFull) {
          writeShift = data;
          bufferFull = false;
        } else {
          writing = false;
          underrun = true;
        }
      }
    }
    if (d && turning) d->writeBit(cellNum, bit);
    if (d5) write525(d5, bit, unit);
    return;
  }

  if (!turning)
    return;
  if (d)
    shiftIn(d->readBit(cellNum), unit);
  else
    read525(d5, unit);
}

// Shift a bit from the disk into the read shift register
void IWM::shiftIn(uint8_t bit, int64_t unit)
{
  shift = (shift << 1) | bit;
  if (shift & 0x80) {
    data = shift;
    shift = 0;
    // Two cells and four CLK periods (spec p. 3). In slow mode CLK is
    // FCLK/2, so four of them are 16 ticks; in fast mode, 8.
    if (mode & MODE_FAST)
      holdUntil = (unit + 2) * UNIT_TICKS + 8;
    else
      holdUntil = (unit + 4) * UNIT_TICKS + 16;
  }
}

// The bits a 5.25" disk has turned past the head since we last read
// it, as from apple/diskii.cpp's tickLSS(). Here the IWM's shift
// register does the LSS's work, and the backlog is
// Disk525::calcExpectedBits().
void IWM::read525(Disk525 *d5, int64_t unit)
{
  if (!d5->hasDisk())
    return;

  // When the head is on an unmapped half-track (TMAP 0xFF), we bail
  // out of the LSS loop, and crucially, we do NOT advance
  // deliveredDiskBits. That way, when the head lands on a real track
  // and tickLSS resumes, calcExpectedBits returns a backlog equal to
  // the transit time's worth of bits, which tickLSS then consumes on
  // the destination track. Combined with Woz::getNextWozBit's
  // proportional cross-track scaling, this reproduces the real
  // hardware's angular position after a seek: P_new = P_old_scaled +
  // transit_bits. Blazing Paddles' cross-track check depends on this.
  //
  // But the head does not read nothing there. A real drive on an
  // unformatted or half-track position sees noise, and a loader that
  // polls the latch for a byte with bit 7 set gets garbage that lets its
  // timeout run. With nothing delivered, a poll loop without a timeout
  // (Sundog's, after it seeks past track 34) never leaves. So feed random
  // bits through the LSS, counted separately so that deliveredDiskBits
  // still measures the transit backlog when the head lands on a track.
  if (!d5->onTrack()) {
    int64_t due = d5->calcExpectedBits(CELL525(unit)) - d5->noiseBits;
    if (due > 4096) due = 4096;   // a long stay is not worth replaying
    while (due > 0) {
      shiftIn(d5->noise(), unit);
      d5->noiseBits++;
      due--;
    }
    return;
  }
  d5->noiseBits = 0;

  // Only the last bits of a long backlog can still be in the shift
  // register, so the rest just turn the disk
  int64_t bitsToDeliver = d5->calcExpectedBits(CELL525(unit));
  if (bitsToDeliver > 64) {
    d5->skipBits(bitsToDeliver - 64);
    bitsToDeliver = 64;
  }
  while (bitsToDeliver > 0) {
    shiftIn(d5->nextDiskBit(), unit);
    bitsToDeliver--;
  }
}

// One cell's bit from the write shift register onto a 5.25" disk
void IWM::write525(Disk525 *d5, uint8_t bit, int64_t unit)
{
  // Head parked between tracks (unmapped QT in TMAP)
  if (!d5->onTrack())
    return;
  // Write-protected writes do nothing (real hardware sees the write
  // but the media rejects it)
  if (d5->writeProtected())
    return;

  // Write requests from DOS 3.3 start with 40 self-sync bytes
  // (cf. Beneath Apple DOS, p.3-8 and 3-9). These 0xFF bytes are
  // written in a 40-cycle loop, where a bit is written every 4
  // cycles; it intentionally lets 2 0-bits slip in there to
  // provide the self-sync pattern. Lay down 0-bits for whatever
  // time has passed, then the byte from the latch.
  //
  // (The IWM inserts the zeros itself, one cell at a time, so what's
  // left here is the time the disk turned with nothing written: a
  // backlog from a read, or from a write to a locked disk.)
  int64_t expectedBits = d5->calcExpectedBits(CELL525(unit));
  if (expectedBits <= 0)
    return;
  while (expectedBits > 1) {
    d5->writeNextWozBit(0);
    expectedBits--;
  }
  d5->writeNextWozBit(bit);
}

void IWM::catchUp()
{
  int64_t now = *clock / UNIT_TICKS;
  if (now <= lastUnit)
    return;

  // Asynchronous writes run out even with no drive enabled: ROM 3 waits
  // for the underrun after a SmartPort command whether or not anything
  // was listening (FF/57B7)
  bool active = q7 ? (writing || (sync() && enabled())) : enabled();
  if (!active) {
    lastUnit = now;
    return;
  }
  // A long gap leaves the read shift register empty
  if (now - lastUnit > MAX_CATCHUP) {
    lastUnit = now - 64;
    shift = 0;
  }

  while (lastUnit < now) {
    lastUnit++;
    // In slow mode, a cell is every other unit
    if ((mode & MODE_FAST) || !(lastUnit & 1))
      cell(lastUnit);
  }
}

uint8_t IWM::access(uint8_t reg, bool isWrite, uint8_t v)
{
  catchUp();

  reg &= 0x0F;
  bool on = reg & 1;
  switch (reg >> 1) {
  case 0: case 1: case 2: case 3: {
    uint8_t bit = 1 << (reg >> 1);
    bool rising = on && !(phases & bit);
    if (on) phases |= bit;
    else phases &= ~bit;
    // Phase 3 is LSTRB, which writes CA2 into the 3.5" drive
    Disk35 *d = drive();
    if (d && rising && bit == 0x08)
      d->strobe(address());
    lines();
    break;
  }
  case 4:
    if (!on && motorOn) {
      if (!(mode & MODE_NOTIMER))
        offAt = *clock + TIMER_TICKS;
      // The 5.25" drive's changes go to the image a second later. (The
      // 3.5" drive's wait for the disk to come out.)
      if (!sel35)
        queueFlush(drive2 ? 1 : 0);
    }
    if (on && !motorOn && !sel35)
      drive525[drive2 ? 1 : 0].spinUp(CELL525(lastUnit));
    if (on)
      offAt = 0;
    motorOn = on;
    lines();
    break;
  case 5:
    if (on != drive2) {
      // Queue flushing the cache of the disk that's no longer selected
      queueFlush(drive2 ? 1 : 0);
      // With the motor on, the newly selected drive starts
      if (motorOn && !sel35)
        drive525[on ? 1 : 0].spinUp(CELL525(lastUnit));
    }
    drive2 = on;
    lines();
    break;
  case 6:
    q6 = on;
    break;
  case 7:
    if (on != q7) {
      // Going in or out of write mode starts the write over
      writing = false;
      writeBits = 0;
      bufferFull = false;
      underrun = false;
      data = 0;
    }
    q7 = on;
    break;
  }

  // "Writing to any odd IWM address ($C0E0 through $C0EF) will write to
  // this register" (p. 155). With the drive off that's the Mode
  // register, and with it on it's the Data register.
  if (isWrite) {
    if (on && q6 && q7) {
      if (!enabled()) {
        mode = v & 0x1F;
      } else if (sync()) {
        // into the shift register at the next cell
        data = v;
        bufferFull = true;
      } else if (!writing) {
        writeShift = v;
        writeBits = 0;
        writing = true;
        underrun = false;
      } else {
        data = v;
        bufferFull = true;
      }
    }
    return 0;
  }

  // "Reading from any even IWM address ... will read from this
  // register" (p. 157)
  return readRegister();
}

// Table 7-4, p. 155
uint8_t IWM::readRegister()
{
  if (q6 && !q7) {
    // Status, Table 7-7 (p. 157): bit 7 is the drive's sense line, bit
    // 5 is a drive selected with its motor on, and bits 4-0 are the
    // Mode register. A 5.25" drive puts its write-protect switch on the
    // sense line.
    //
    // With no drive, ROM 3 waits for the sense line to read 1 (the loop
    // at FF/581C), so it reads 1 when nothing is connected. That may or
    // may not be correct behavior, but it's how it's built emperically...
    bool senseLine = true;
    Disk35 *d = drive();
    Disk525 *d5 = drive5();
    if (d)
      senseLine = d->sense(address(), lastUnit);
    else if (d5)
      senseLine = d5->writeProtected();
    return (senseLine ? 0x80 : 0) | (enabled() ? 0x20 : 0) | mode;
  }
  if (q7 && !q6) {
    // Handshake, Table 7-8 (p. 158): bit 7 is set when the data
    // register can take another byte, bit 6 is clear after an underrun
    // and the reserved bits read as 1. ROM 3 waits for the underrun
    // after the last byte of a SmartPort command (FF/57B7).
    return (bufferFull ? 0 : 0x80) | (underrun ? 0 : 0x40) | 0x3F;
  }
  if (!q6 && !q7) {
    // With the drive off, this reads all ones (spec p. 7)
    if (!enabled())
      return 0xFF;
    if (sync())
      return (*clock < holdUntil) ? data : shift;
    uint8_t v = data;
    if (v & 0x80)
      data = 0;
    return v;
  }
  return 0;
}

bool IWM::Serialize(int8_t fd)
{
  serializeMagic(IWMMAGIC);
  serialize8(q6);
  serialize8(q7);
  serialize8(motorOn);
  serialize8(drive2);
  serialize8(phases);
  serialize8(mode);
  serialize8(sel35);
  serialize8(sel);
  serialize8(shift);
  serialize8(data);
  serialize8(writing);
  serialize8(writeShift);
  serialize8(writeBits);
  serialize8(bufferFull);
  serialize8(underrun);
  serialize64(offAt);
  serialize64(lastUnit);
  serialize64(holdUntil);
  for (int i = 0; i < 2; i++)
    if (!drive35[i].Serialize(fd) || !drive525[i].Serialize(fd))
      goto err;
  serializeMagic(IWMMAGIC);
  return true;

 err:
  return false;
}

bool IWM::Deserialize(int8_t fd)
{
  deserializeMagic(IWMMAGIC);
  deserialize8(q6);
  deserialize8(q7);
  deserialize8(motorOn);
  deserialize8(drive2);
  deserialize8(phases);
  deserialize8(mode);
  deserialize8(sel35);
  deserialize8(sel);
  deserialize8(shift);
  deserialize8(data);
  deserialize8(writing);
  deserialize8(writeShift);
  deserialize8(writeBits);
  deserialize8(bufferFull);
  deserialize8(underrun);
  deserialize64(offAt);
  deserialize64(lastUnit);
  deserialize64(holdUntil);
  for (int i = 0; i < 2; i++) {
    if (!drive35[i].Deserialize(fd) || !drive525[i].Deserialize(fd))
      goto err;
    flushAt[i] = 0;
  }
  deserializeMagic(IWMMAGIC);
  return true;

 err:
  return false;
}
