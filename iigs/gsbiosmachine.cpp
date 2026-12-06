#include <stddef.h>

#include "gsbiosmachine.h"
#include "gsmmu.h"
#include "cpu816.h"
#include "hd32.h"
#include "globals.h"

bool GSBIOSMachine::hasFeature(uint8_t f)
{
#ifndef TEENSYDUINO
  // The Teensy has only about 20% to spare at 1x, so only SDL gets speedup options
  if (f == BIOS_SPEED)
    return true;
#endif
  return f == BIOS_PADDLES && g_paddles != NULL;
}

GSBIOSMachine::GSBIOSMachine(GSMMU *mmu, Cpu816 *cpu, HD32 *hd32)
{
  this->mmu = mmu;
  this->cpu = cpu;
  this->hd32 = hd32;
  saver = NULL;

  // The IWM has just one 3.5" drive for now (see IWM::IWM), so we only
  // list the second if it's actually "there"
  count = 0;
  for (uint8_t i = 0; i < 2; i++) {
    if (mmu->iwm.drive35[i].present) {
      drives[count].kind = K_35;
      drives[count++].unit = i;
    }
  }
  for (uint8_t i = 0; i < 2; i++) {
    drives[count].kind = K_525;
    drives[count++].unit = i;
  }
  for (uint8_t i = 0; i < 2; i++) {
    drives[count].kind = K_HD;
    drives[count++].unit = i;
  }
}

const char *GSBIOSMachine::driveLabel(uint8_t d)
{
  static const char * const labels[3][2] = {
    { "3.5\" drive 1...", "3.5\" drive 2..." },
    { "5.25\" drive 1...", "5.25\" drive 2..." },
    { "Hard drive 1...", "Hard drive 2..." },
  };
  return labels[drives[d].kind][drives[d].unit];
}

bool GSBIOSMachine::isHardDrive(uint8_t d)
{
  return drives[d].kind == K_HD;
}

const char *GSBIOSMachine::driveFilter(uint8_t d)
{
  switch (drives[d].kind) {
  case K_35:  return ".po,2mg";
  case K_525: return "dsk,.do,.po,nib,woz";
  }
  return "img,hdv,2mg,.po";
}

const char *GSBIOSMachine::driveImage(uint8_t d)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  return mmu->iwm.drive35[u].diskName();
  case K_525: return mmu->iwm.drive525[u].diskName();
  }
  return hd32->diskName(u);
}

bool GSBIOSMachine::driveInsert(uint8_t d, const char *path, bool drawIt)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  return mmu->iwm.drive35[u].insert(path);
  case K_525: return mmu->iwm.drive525[u].insert(path);
  }
  hd32->insertDisk(u, path);
  return true;
}

void GSBIOSMachine::driveEject(uint8_t d)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  mmu->iwm.drive35[u].eject(); break;
  case K_525: mmu->iwm.drive525[u].eject(); break;
  case K_HD:  hd32->ejectDisk(u); break;
  }
}

void GSBIOSMachine::warmReset()
{
  mmu->Reset();
  cpu->Reset();
}

void GSBIOSMachine::coldReboot()
{
  for (uint8_t i = 0; i < 2; i++) {
    mmu->iwm.drive35[i].eject();
    mmu->iwm.drive525[i].eject();
  }
  mmu->coldStart();
  cpu->Reset();
}
