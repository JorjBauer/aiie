#include <stddef.h>
#include <stdio.h>
#ifdef TEENSYDUINO
#include <Arduino.h>
#else
#define FLASHMEM
#endif
// All of this runs from the BIOS, so on the Teensy it stays in flash
// (RAM1 is tight)

#include "gsbiosmachine.h"
#include "parallelcard.h"
#include "gsmmu.h"
#include "cpu816.h"
#include "hd32.h"
#include "uthernet2.h"
#include "globals.h"
#include "gsbram.h"

FLASHMEM bool GSBIOSMachine::hasFeature(uint8_t f)
{
#ifndef TEENSYDUINO
  // The Teensy has only about 20% to spare at 1x, so only SDL gets speedup options
  if (f == BIOS_SPEED)
    return true;
#endif
  if (f == BIOS_CARDS)
    return true;
  if (f == BIOS_CONTROLPANEL)
    return panelOpener != NULL;
  if (f == BIOS_NETWORK)
    return u2Card >= 0;
  return f == BIOS_PADDLES && g_paddles != NULL;
}

FLASHMEM GSBIOSMachine::GSBIOSMachine(GSMMU *mmu, Cpu816 *cpu, HD32 *hd32)
{
  this->mmu = mmu;
  this->cpu = cpu;
  this->hd32 = hd32;
  saver = NULL;
  panelOpener = NULL;
  setPanelHelp("The Control Panel (Control-Open Apple-", "Esc) also changes these settings.");
  nCards = 0;
  u2Card = parCard = -1;
  parallel = NULL;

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

FLASHMEM int GSBIOSMachine::addCard(const char *name, Slot *card, uint8_t slot,
                                    void (*changed)(uint8_t slot))
{
  if (nCards >= sizeof(cards) / sizeof(cards[0]))
    return -1;
  int c = nCards++;
  cards[c].name = name;
  cards[c].card = card;
  cards[c].slot = 0;
  cards[c].changed = changed;
  setCardSlot((uint8_t)c, slot);
  return c;
}

FLASHMEM void GSBIOSMachine::setUthernet(Uthernet2 *card, uint8_t slot, void (*changed)(uint8_t slot))
{
  u2Card = addCard("Uthernet II", (Slot *)card, slot, changed);
}

FLASHMEM void GSBIOSMachine::setParallel(ParallelCard *card, uint8_t slot)
{
  parallel = card;
  parCard = nCards;   // so setCardSlot() knows it's the printer card
  parCard = addCard("Parallel (FX-80)", (Slot *)card, slot, NULL);
}

// Slots 1-4 (5-7 are the drives and the hard drive), one card a slot
FLASHMEM bool GSBIOSMachine::cardSlotAllowed(uint8_t c, uint8_t slot)
{
  if (slot > 4)
    return false;
  for (uint8_t i = 0; slot && i < nCards; i++)
    if (i != c && cards[i].slot == slot)
      return false;
  return true;
}

FLASHMEM void GSBIOSMachine::setCardSlot(uint8_t c, uint8_t slot)
{
  if (c >= nCards || !cardSlotAllowed(c, slot) || slot == cards[c].slot)
    return;
  if (cards[c].slot)
    mmu->insertCard(cards[c].slot, NULL);
  cards[c].slot = slot;
  if (slot) {
    if ((int)c == parCard)
      parallel->setSlot(slot);   // its ROM needs to know, before it's loaded
    mmu->insertCard(slot, cards[c].card);
  }
  if (cards[c].changed)
    cards[c].changed(slot);
}

FLASHMEM const char *GSBIOSMachine::cardHelp(uint8_t line)
{
  switch (line) {
  case 0: return "A card choice puts our card in the";
  case 1: return "slot and sets the slot to Your Card.";
  case 2: return panelHelp[0];
  case 3: return panelHelp[1];
  }
  return NULL;
}

FLASHMEM void GSBIOSMachine::setPanelHelp(const char *line1, const char *line2)
{
  panelHelp[0] = line1;
  panelHelp[1] = line2;
}

// What each slot can be. A card's choice also sets the slot to "Your
// Card" in battery RAM, except the Uthernet II in slot 3: it has no ROM,
// and "Your Card" there would turn off the built-in 80-column firmware
// (the ROM turns on SLOTC3ROM for it).
enum { CH_BUILTIN, CH_PARALLEL, CH_UTHERNET, CH_EMPTY, CH_HD };

FLASHMEM uint8_t GSBIOSMachine::slotChoiceCount(uint8_t slot)
{
  if (slot <= 4)
    return 4;
  return 2;     // the built-in port or "Your Card" (the hard drive's, in 7)
}

FLASHMEM uint8_t GSBIOSMachine::choiceKind(uint8_t slot, uint8_t choice)
{
  if (slot <= 4) {
    static const uint8_t kinds[4] = { CH_BUILTIN, CH_PARALLEL, CH_UTHERNET, CH_EMPTY };
    return kinds[choice & 3];
  }
  if (slot == 7)
    return choice ? CH_BUILTIN : CH_HD;   // the hard drive first: it's the default
  return choice ? CH_EMPTY : CH_BUILTIN;
}

FLASHMEM int GSBIOSMachine::cardIn(uint8_t slot)
{
  for (uint8_t i = 0; i < nCards; i++)
    if (cards[i].slot == slot)
      return i;
  return -1;
}

FLASHMEM uint8_t GSBIOSMachine::slotSetting(uint8_t slot)
{
  return mmu->rtc.bram[GSBRAM_SLOT(slot)];
}

FLASHMEM void GSBIOSMachine::setSetting(uint8_t slot, uint8_t v)
{
  if (slot >= 1 && slot <= 7 && slotSetting(slot) != v)
    gsBramSetSlot(mmu->rtc.bram, slot, v);
}

FLASHMEM int GSBIOSMachine::slotChoice(uint8_t slot)
{
  uint8_t n = slotChoiceCount(slot);
  int c = cardIn(slot);
  uint8_t v = slotSetting(slot);
  for (uint8_t i = 0; i < n; i++) {
    uint8_t k = choiceKind(slot, i);
    if ((k == CH_PARALLEL && c >= 0 && c == parCard) ||
        (k == CH_UTHERNET && c >= 0 && c == u2Card) ||
        (k == CH_BUILTIN && c < 0 && v == GSBRAM_BUILTIN) ||
        ((k == CH_EMPTY || k == CH_HD) && c < 0 && v == GSBRAM_YOURCARD))
      return i;
  }
  return -1;
}

FLASHMEM void GSBIOSMachine::setSlotChoice(uint8_t slot, uint8_t choice)
{
  uint8_t k = choiceKind(slot, choice);
  int want = (k == CH_PARALLEL) ? parCard : (k == CH_UTHERNET) ? u2Card : -1;
  int there = cardIn(slot);
  if (there >= 0 && there != want)
    setCardSlot((uint8_t)there, 0);
  if (want >= 0) {
    uint8_t was = cards[want].slot;
    if (was != slot) {
      setCardSlot((uint8_t)want, 0);
      if (was && slotSetting(was) == GSBRAM_YOURCARD)
        setSetting(was, GSBRAM_BUILTIN);
      setCardSlot((uint8_t)want, slot);
    }
  }
  if (k == CH_BUILTIN)
    setSetting(slot, GSBRAM_BUILTIN);
  else if (k == CH_UTHERNET && slot == 3)
    setSetting(slot, GSBRAM_BUILTIN);
  else
    setSetting(slot, GSBRAM_YOURCARD);
}

// The built-in ports are the Control Panel's names (ROM 3's strings);
// slot 1 is the SCC's port 1 (the printer port)
FLASHMEM const char *GSBIOSMachine::slotLabel(uint8_t slot)
{
  static const char * const builtin[8] = {
    "", "Printer port: ImageWriter II", "Modem port", "Built-in text display",
    "Mouse port (ADB)", "Smart Port: 3.5\" drives", "Disk port: 5.25\" drives",
    "AppleTalk (not emulated)" };
  static char buf[40];
  uint8_t v = slotSetting(slot);
  int c = cardIn(slot);
  if (c >= 0) {
    const char *name = (c == parCard) ? "Parallel FX-80" : "Uthernet II";
    if (c == u2Card && slot == 3)
      snprintf(buf, sizeof(buf), "%s + text display", name);
    else if (v == GSBRAM_YOURCARD)
      snprintf(buf, sizeof(buf), "%s (Your Card)", name);
    else
      snprintf(buf, sizeof(buf), "%s (no Your Card)", name);
    return buf;
  }
  if (v == GSBRAM_BUILTIN)
    return builtin[slot];
  if (v == GSBRAM_YOURCARD)
    return slot == 7 ? "Hard drive (Your Card)" : "Empty (Your Card)";
  if (v == 2 && slot <= 2)
    return "AppleTalk (not emulated)";
  snprintf(buf, sizeof(buf), "Control Panel's value %d", v);
  return buf;
}
