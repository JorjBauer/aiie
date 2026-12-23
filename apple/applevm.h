#ifndef __APPLEVM_H
#define __APPLEVM_H

#include "cpu.h"
#include "appledisplay.h"
#include "diskii.h"
#include "hd32.h"
#include "vmkeyboard.h"
#include "parallelcard.h"
#include "ssc.h"
#include "mouse.h"
#include "mockingboard.h"
#include "uthernet2.h"

#include "vm.h"
#include "biosmachine.h"
class AppleVM : public VM, public BIOSMachine {
 public:
  AppleVM();
  virtual ~AppleVM();

  bool Suspend(const char *fn);
  bool Resume(const char *fn);

  void cpuMaintenance(int64_t cycles);

  virtual void Reset();
  virtual void busReset();
  void Monitor();

  virtual void triggerPaddleInCycles(uint8_t paddleNum,uint16_t cycleCount);

  const char *DiskName(uint8_t drivenum);
  void ejectDisk(uint8_t drivenum);
  void insertDisk(uint8_t drivenum, const char *filename, bool drawIt = true);

  const char *HDName(uint8_t drivenum);
  void ejectHD(uint8_t drivenum);
  void insertHD(uint8_t drivenum, const char *filename);

  virtual VMKeyboard *getKeyboard();

  bool isMouseEnabled();

  void reassignSlots();

  // BIOS interface. Drives 0 and 1 are the Disk II's, and 2 and 3 are
  // the hard drive card's.
  virtual const char *machineName() { return "//e"; }
  virtual uint8_t machineType() { return MACHINE_IIE; }
  virtual bool hasFeature(uint8_t f) { return f != BIOS_CONTROLPANEL; }
  virtual uint8_t driveCount() { return 4; }
  virtual const char *driveLabel(uint8_t d);
  virtual bool isHardDrive(uint8_t d) { return d >= 2; }
  virtual const char *driveFilter(uint8_t d);
  virtual const char *driveMissing(uint8_t d);
  virtual const char *driveImage(uint8_t d);
  virtual bool driveInsert(uint8_t d, const char *path, bool drawIt);
  virtual void driveEject(uint8_t d);
  virtual void warmReset();
  virtual void coldReboot();
  virtual void displayTypeChanged();

  void setSaver(void (*saver)()) { this->saver = saver; }
  virtual void saveEverything();

  DiskII *disk6;
  HD32 *hd32;
  Mockingboard *mockingboard;
  Mockingboard *soundspeech;   // a Sound/Speech I, if one is installed
 protected:
  VMKeyboard *keyboard;
  void (*saver)();
  ParallelCard *parallel;
  SSC *ssc;
  Mouse *mouse;
  Uthernet2 *uthernet;
};


#endif
