#include <stddef.h>
#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#define FLASHMEM
#endif
// All of this runs from the BIOS, so on the Teensy it stays in flash
// (RAM1 is tight)

#include "gsbiosmachine.h"
#include "gsmmu.h"
#include "cpu816.h"
#include "hd32.h"
#include "uthernet2.h"
#include "globals.h"

FLASHMEM bool GSBIOSMachine::hasFeature(uint8_t f)
{
#ifndef TEENSYDUINO
  // The Teensy has only about 20% to spare at 1x, so only SDL gets speedup options
  if (f == BIOS_SPEED)
    return true;
#endif
  if (f == BIOS_CARDS)
    return cardCount() > 0;
  if (f == BIOS_NETWORK)
    return u2 != NULL;
  return f == BIOS_PADDLES && g_paddles != NULL;
}

FLASHMEM GSBIOSMachine::GSBIOSMachine(GSMMU *mmu, Cpu816 *cpu, HD32 *hd32)
{
  this->mmu = mmu;
  this->cpu = cpu;
  this->hd32 = hd32;
  saver = NULL;
  u2 = NULL;
  u2Slot = 0;
  u2Changed = NULL;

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

FLASHMEM const char *GSBIOSMachine::driveLabel(uint8_t d)
{
  static const char * const labels[3][2] = {
    { "3.5\" drive 1...", "3.5\" drive 2..." },
    { "5.25\" drive 1...", "5.25\" drive 2..." },
    { "Hard drive 1...", "Hard drive 2..." },
  };
  return labels[drives[d].kind][drives[d].unit];
}

FLASHMEM bool GSBIOSMachine::isHardDrive(uint8_t d)
{
  return drives[d].kind == K_HD;
}

FLASHMEM const char *GSBIOSMachine::driveFilter(uint8_t d)
{
  switch (drives[d].kind) {
  case K_35:  return ".po,2mg";
  case K_525: return "dsk,.do,.po,nib,woz";
  }
  return "img,hdv,2mg,.po";
}

FLASHMEM const char *GSBIOSMachine::driveImage(uint8_t d)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  return mmu->iwm.drive35[u].diskName();
  case K_525: return mmu->iwm.drive525[u].diskName();
  }
  return hd32->diskName(u);
}

FLASHMEM bool GSBIOSMachine::driveInsert(uint8_t d, const char *path, bool drawIt)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  return mmu->iwm.drive35[u].insert(path);
  case K_525: return mmu->iwm.drive525[u].insert(path);
  }
  hd32->insertDisk(u, path);
  return true;
}

FLASHMEM void GSBIOSMachine::driveEject(uint8_t d)
{
  uint8_t u = drives[d].unit;
  switch (drives[d].kind) {
  case K_35:  mmu->iwm.drive35[u].eject(); break;
  case K_525: mmu->iwm.drive525[u].eject(); break;
  case K_HD:  hd32->ejectDisk(u); break;
  }
}

FLASHMEM void GSBIOSMachine::warmReset()
{
  mmu->Reset();
  cpu->Reset();
}

FLASHMEM void GSBIOSMachine::coldReboot()
{
  for (uint8_t i = 0; i < 2; i++) {
    mmu->iwm.drive35[i].eject();
    mmu->iwm.drive525[i].eject();
  }
  mmu->coldStart();
  cpu->Reset();
}

FLASHMEM void GSBIOSMachine::setUthernet(Uthernet2 *card, uint8_t slot, void (*changed)(uint8_t slot))
{
  u2 = card;
  u2Changed = changed;
  u2Slot = 0;
  setCardSlot(0, slot);
}

FLASHMEM void GSBIOSMachine::setCardSlot(uint8_t c, uint8_t slot)
{
  if (!u2 || !cardSlotAllowed(c, slot) || slot == u2Slot)
    return;
  if (u2Slot)
    mmu->insertCard(u2Slot, NULL);
  u2Slot = slot;
  if (slot)
    mmu->insertCard(slot, u2);
  if (u2Changed)
    u2Changed(slot);
}

FLASHMEM const char *GSBIOSMachine::cardHelp(uint8_t line)
{
  static const char * const help[] = {
    "A digit is the slot; 0 removes it.",
    "Slots 3 and 4 always reach the card.",
    "Slots 1 and 2 need \"Your Card\" in",
    "the Control Panel.",
    NULL
  };
  return help[line < 4 ? line : 4];
}
