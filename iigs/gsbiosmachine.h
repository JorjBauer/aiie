#ifndef __GSBIOSMACHINE_H
#define __GSBIOSMACHINE_H

#include "biosmachine.h"

class GSMMU;
class Cpu816;
class HD32;

// Two IWM 3.5" drives (slot 5), 2 5.25" drives (slot 6), HD32 card's two
// drives (slot 7). Slots are configured via the actual IIgs control panel,
// with configuration in the battery RAM.
//
// The BIOS's speed row (SDL only) runs it at a multiple of whatever the
// Control Panel's speed.

class GSBIOSMachine : public BIOSMachine {
 public:
  GSBIOSMachine(GSMMU *mmu, Cpu816 *cpu, HD32 *hd32);

  virtual const char *machineName() { return "IIgs"; }
  virtual uint8_t machineType() { return MACHINE_IIGS; }

  virtual bool hasFeature(uint8_t f);

  virtual uint8_t driveCount() { return count; }
  virtual const char *driveLabel(uint8_t d);
  virtual bool isHardDrive(uint8_t d);
  virtual const char *driveFilter(uint8_t d);
  virtual const char *driveMissing(uint8_t d) { return NULL; }
  virtual const char *driveImage(uint8_t d);
  virtual bool driveInsert(uint8_t d, const char *path, bool drawIt);
  virtual void driveEject(uint8_t d);

  virtual void warmReset();
  virtual void coldReboot();

  // The front end's own saving (its disks, settings, and battery RAM
  // files), for saveEverything()
  void setSaver(void (*saver)()) { this->saver = saver; }
  virtual void saveEverything() { if (saver) saver(); }

 private:
  void (*saver)();
  enum { K_35, K_525, K_HD };
  struct Drive {
    uint8_t kind;
    uint8_t unit;     // 0 or 1
  };

  GSMMU *mmu;
  Cpu816 *cpu;
  HD32 *hd32;

  Drive drives[6];
  uint8_t count;
};

#endif
