#ifndef __BIOSMACHINE_H
#define __BIOSMACHINE_H

#include <stdint.h>

// BIOS abstraction layer so we can present one BIOS to multiple different
// kinds of VMs.
//
// The drives are numbered from 0 in the order the main menu lists
// them. Each machine decides which drives it has and what goes in
// them.

enum {
  BIOS_CARDS = 0,     // slot cards and RamWorks
  BIOS_DISPLAY,       // the //e's display types and Video7
  BIOS_PADDLES,       // paddle inversion
  BIOS_NETWORK,       // the Uthernet's NAT and WiFi
  BIOS_SPEED,         // the CPU speed row
  BIOS_ADVANCED,      // the monitor, debug info, and snapshots
  BIOS_CONTROLPANEL,  // the IIgs's built-in Control Panel
};

// The different machine VMs this can run (the "machine" byte in prefs_t)
enum {
  MACHINE_IIE = 0,
  MACHINE_IIGS = 1,
};

class BIOSMachine {
 public:
  virtual ~BIOSMachine() {}

  // The machine's name as printed for the user ("//e" or "IIgs")
  virtual const char *machineName() = 0;
  // Which one it is (MACHINE_*)
  virtual uint8_t machineType() = 0;

  // Whether the BIOS shows one of the screens or settings above
  virtual bool hasFeature(uint8_t f) = 0;

  virtual uint8_t driveCount() = 0;
  // The main menu's label for a drive, e.g. "Disk drive 1..."
  virtual const char *driveLabel(uint8_t d) = 0;
  
  // A hard drive's new disk is only seen after a reboot, and its
  // browser asks for a hard disk instead of a diskette
  virtual bool isHardDrive(uint8_t d) = 0;
  
  // The file name endings the browser offers for a drive, three
  // characters, comma separated (e.g. "dsk,.po,woz")
  virtual const char *driveFilter(uint8_t d) = 0;
  
  // NULL if the drive is available to use, or why it isn't (the card's
  // not installed or something like that)
  virtual const char *driveMissing(uint8_t d) = 0;
  
  // The image in a drive (its path), or NULL or "" when it's empty
  virtual const char *driveImage(uint8_t d) = 0;
  
  // Return false if the image isn't compatible with that
  // drive. "drawIt" is false when the BIOS is on the screen, so the
  // VM doesn't draw over it.
  virtual bool driveInsert(uint8_t d, const char *path, bool drawIt) = 0;
  virtual void driveEject(uint8_t d) = 0;

  virtual void warmReset() = 0;
  virtual void coldReboot() = 0;

  // The card or RamWorks settings changed (BIOS_CARDS)
  virtual void reassignSlots() {}

  virtual uint8_t cardCount() { return 0; }
  virtual const char *cardName(uint8_t c) { return ""; }
  virtual uint8_t cardSlot(uint8_t c) { return 0; }
  virtual bool cardSlotAllowed(uint8_t c, uint8_t slot) { return false; }
  virtual void setCardSlot(uint8_t c, uint8_t slot) {}
  virtual const char *cardHelp(uint8_t line) { return NULL; }
  virtual bool hasSlotSettings() { return false; }
  virtual uint8_t slotSetting(uint8_t slot) { return 0; }
  virtual uint8_t slotChoiceCount(uint8_t slot) { return 0; }
  virtual int slotChoice(uint8_t slot) { return -1; }
  virtual void setSlotChoice(uint8_t slot, uint8_t choice) {}
  virtual const char *slotLabel(uint8_t slot) { return ""; }

  // Which of those cards is the Uthernet II, for the Network screen
  // (BIOS_NETWORK), or -1 if the machine doesn't list it there (the //e
  // keeps it in g_slotUthernet)
  virtual int networkCard() { return -1; }
  // The display type changed (BIOS_DISPLAY)
  virtual void displayTypeChanged() {};
  // Drop into the machine's monitor (BIOS_ADVANCED)
  virtual void Monitor() {}
  // Open the Control Panel once the BIOS has closed (BIOS_CONTROLPANEL)
  virtual void controlPanel() {}

  // Save and restore the whole machine (BIOS_ADVANCED)
  virtual bool Suspend(const char *fn) { return false; }
  virtual bool Resume(const char *fn) { return false; }

  // Write out whatever is waiting to be saved (disk images, settings).
  // The BIOS calls this before a firmware update, which reboots into the
  // new firmware without returning.
  virtual void saveEverything() {}
};

class MachineSwitcher {
 public:
  virtual ~MachineSwitcher() {}

  // Saves everything and restarts as that machine. It only returns if it
  // can't, and then it returns a string describing why.
  virtual const char *switchTo(uint8_t machine) = 0;
};

#endif
