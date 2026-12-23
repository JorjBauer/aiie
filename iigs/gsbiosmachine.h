#ifndef __GSBIOSMACHINE_H
#define __GSBIOSMACHINE_H

#include "biosmachine.h"

class GSMMU;
class Cpu816;
class HD32;
class Uthernet2;
class ParallelCard;
class Slot;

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

  // The cards, in the order they're set up, in slots 1-4
  void setUthernet(Uthernet2 *card, uint8_t slot, void (*changed)(uint8_t slot));
  void setParallel(ParallelCard *card, uint8_t slot);
  uint8_t uthernetSlot() { return u2Card >= 0 ? cards[u2Card].slot : 0; }
  uint8_t parallelSlot() { return parCard >= 0 ? cards[parCard].slot : 0; }
  virtual uint8_t cardCount() { return nCards; }
  virtual const char *cardName(uint8_t c) { return c < nCards ? cards[c].name : ""; }
  virtual uint8_t cardSlot(uint8_t c) { return c < nCards ? cards[c].slot : 0; }
  virtual bool cardSlotAllowed(uint8_t c, uint8_t slot);
  virtual void setCardSlot(uint8_t c, uint8_t slot);
  virtual const char *cardHelp(uint8_t line);
  
  // The Slots screen's two lines about opening the Control Panel. The
  // Electron app needs its own because Control-Open Apple-Esc opens the
  // BIOS from within. Strings should live outside this object.
  void setPanelHelp(const char *line1, const char *line2);

  //* The front end sends Control-Open Apple-Esc itself, because only it knows
  //* when the BIOS has let go of the keyboard. Without this, the BIOS doesn't
  //* list the Control Panel.
  void setPanelOpener(void (*opener)()) { panelOpener = opener; }
  virtual void controlPanel() { if (panelOpener) panelOpener(); }

  virtual bool hasSlotSettings() { return true; }
  virtual uint8_t slotSetting(uint8_t slot);
  virtual uint8_t slotChoiceCount(uint8_t slot);
  virtual int slotChoice(uint8_t slot);
  virtual void setSlotChoice(uint8_t slot, uint8_t choice);
  virtual const char *slotLabel(uint8_t slot);
  virtual int networkCard() { return u2Card; }

  // The front end's own saving (its disks, settings, and battery RAM
  // files), for saveEverything()
  void setSaver(void (*saver)()) { this->saver = saver; }
  virtual void saveEverything() { if (saver) saver(); }

 private:
  struct Card {
    const char *name;
    Slot *card;
    uint8_t slot;                   // 0: not installed
    void (*changed)(uint8_t slot);  // or NULL
  };
  Card cards[2];
  uint8_t nCards;
  int u2Card, parCard;   // their places in cards[], or -1
  ParallelCard *parallel;
  int addCard(const char *name, Slot *card, uint8_t slot, void (*changed)(uint8_t slot));
  int cardIn(uint8_t slot);
  void setSetting(uint8_t slot, uint8_t v);
  uint8_t choiceKind(uint8_t slot, uint8_t choice);
  void (*saver)();
  void (*panelOpener)();
  const char *panelHelp[2];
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
