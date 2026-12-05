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
// FIXME: no CPU speed row. The IIgs has its own speed setting in the
// Control Panel, and aiie-gs runs at the real machine's speed. I haven't 
// decided how or if I want to run faster than that.

class GSBIOSMachine : public BIOSMachine {
 public:
  GSBIOSMachine(GSMMU *mmu, Cpu816 *cpu, HD32 *hd32);

  virtual const char *machineName() { return "IIgs"; }
  virtual uint8_t machineType() { return MACHINE_IIGS; }
  virtual bool hasFeature(uint8_t f) { return false; }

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

 private:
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
