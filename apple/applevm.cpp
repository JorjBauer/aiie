#include "applevm.h"
#include "filemanager.h"
#include "cpu.h"

#include "appledisplay.h"
#include "applekeyboard.h"
#include "physicalkeyboard.h"

#include "serialize.h"

#include "globals.h"

#ifdef TEENSYDUINO
#include "teensy-println.h"
#include "iocompat.h"
#endif

#include <errno.h>
const char *suspendHdr = "Sus2";

AppleVM::AppleVM()
{
  // FIXME: all this typecasting makes me knife-stabby
  vmdisplay = new AppleDisplay();
  mmu = new AppleMMU((AppleDisplay *)vmdisplay);
  vmdisplay->SetMMU((AppleMMU *)mmu);

  keyboard = new AppleKeyboard((AppleMMU *)mmu);

  saver = NULL;
  disk6 = new DiskII((AppleMMU *)mmu);
  parallel = new ParallelCard();
  ssc = new SSC();
  hd32 = new HD32((AppleMMU *)mmu);
  mouse = new Mouse();
  mockingboard = new Mockingboard();
  soundspeech = new Mockingboard(true);
  uthernet = new Uthernet2(mmu);

  // A stale or corrupt pref could name a slot that does not exist; coerce
  // that to off. (The mouse used to be slot 4 only; its ROM now works in
  // any slot.)
  if (g_slotMouse > 7) g_slotMouse = 0;

  if (g_slotDiskII) ((AppleMMU *)mmu)->setSlot(g_slotDiskII, disk6);
  if (g_slotParallel) ((AppleMMU *)mmu)->setSlot(g_slotParallel, parallel);
  if (g_slotSSC) ((AppleMMU *)mmu)->setSlot(g_slotSSC, ssc);
  if (g_slotHD32) ((AppleMMU *)mmu)->setSlot(g_slotHD32, hd32);
  if (g_slotMouse) ((AppleMMU *)mmu)->setSlot(g_slotMouse, mouse);
  if (g_slotMockingboard) ((AppleMMU *)mmu)->setSlot(g_slotMockingboard, mockingboard);
  if (g_slotSoundSpeech) ((AppleMMU *)mmu)->setSlot(g_slotSoundSpeech, soundspeech);
  if (g_slotUthernet) ((AppleMMU *)mmu)->setSlot(g_slotUthernet, uthernet);
}

void AppleVM::reassignSlots()
{
  // Clear slot pointers and zero their ROM pages so stale ROM data
  // doesn't make the boot scan think a card is still present.
  for (int i = 1; i <= 7; i++) {
    ((AppleMMU *)mmu)->slots[i] = NULL;
    ((AppleMMU *)mmu)->clearSlotRom(i);
  }

  if (g_slotDiskII) ((AppleMMU *)mmu)->setSlot(g_slotDiskII, disk6);
  if (g_slotParallel) ((AppleMMU *)mmu)->setSlot(g_slotParallel, parallel);
  if (g_slotSSC) ((AppleMMU *)mmu)->setSlot(g_slotSSC, ssc);
  if (g_slotHD32) ((AppleMMU *)mmu)->setSlot(g_slotHD32, hd32);
  if (g_slotMouse) ((AppleMMU *)mmu)->setSlot(g_slotMouse, mouse);
  if (g_slotMockingboard) ((AppleMMU *)mmu)->setSlot(g_slotMockingboard, mockingboard);
  if (g_slotSoundSpeech) ((AppleMMU *)mmu)->setSlot(g_slotSoundSpeech, soundspeech);
  if (g_slotUthernet) ((AppleMMU *)mmu)->setSlot(g_slotUthernet, uthernet);

  // Apply any change to the RamWorks aux-expansion size.
  ((AppleMMU *)mmu)->setRamworksSize(g_ramworksSize);
}

AppleVM::~AppleVM()
{
  delete disk6;
  delete parallel;
  delete uthernet;
}

bool AppleVM::Suspend(const char *fn)
{
  /* Open a new suspend file via the file manager; tell all our
     objects to serialize in to it; close the file */

  int8_t fd = g_filemanager->openFile(fn);
  if (fd == -1) {
    // Unable to open; skip suspend
    printf("failed to open suspend file\n");
    return false;
  }

  /* Header */
  serializeString(suspendHdr);

  /* Tell all of the peripherals to suspend */
  if (g_cpu->Serialize(fd) &&
      disk6->Serialize(fd) &&
      hd32->Serialize(fd)
      ) {
    printf("All serialized successfully\n");
  }

  g_filemanager->closeFile(fd);
  return true;
  
 err:
  g_filemanager->closeFile(fd);
  return false;
}

bool AppleVM::Resume(const char *fn)
{
  /* Open the given suspend file via the file manager; tell all our
     objects to deserialize from it; close the file */

  int8_t fd = g_filemanager->openFile(fn);
  if (fd == -1) {
    // Unable to open; skip resume
    printf("Unable to open resume file '%s'\n", fn);
    goto err;
  }

  /* Header */
  deserializeString(debugBuf);
  if (strcmp(debugBuf, suspendHdr)) {
    printf("Bad file header while resuming\n");
    goto err;
  }

  /* Tell all of the peripherals to resume */
  if (g_cpu->Deserialize(fd) &&
      disk6->Deserialize(fd) &&
      hd32->Deserialize(fd)
      ) {
    printf("All deserialized successfully\n");
  } else {
    printf("Deserialization failed\n");
#ifndef TEENSYDUINO
    exit(1);
#endif
    goto err;
  }

  g_filemanager->closeFile(fd);
  return true;
 err:
  g_filemanager->closeFile(fd);
  return false;
}

// fixme: make member vars
unsigned long paddleCycleTrigger[2] = {0, 0};

void AppleVM::triggerPaddleInCycles(uint8_t paddleNum,uint16_t cycleCount)
{
  paddleCycleTrigger[paddleNum] = cycleCount + g_cpu->cycles;
}

void AppleVM::cpuMaintenance(int64_t cycles)
{
  for (uint8_t i=0; i<2; i++) {
    if (paddleCycleTrigger[i] && cycles >= paddleCycleTrigger[i]) {
      ((AppleMMU *)mmu)->triggerPaddleTimer(i);
      paddleCycleTrigger[i] = 0;
    }
  }

  keyboard->maintainKeyboard(cycles);
  disk6->maintenance(cycles);
  hd32->maintenance(cycles);
  if (mouse) mouse->maintainMouse(cycles);
  if (mockingboard) mockingboard->update(cycles);
  if (soundspeech) soundspeech->update(cycles);
  if (g_slotSSC) ssc->maintain(cycles);
  // Don't poll networking if the card's not installed - it eats up
  // time in the critical path for CPU timing
  if (uthernet && g_slotUthernet) uthernet->tick(cycles);
  g_speaker->maintainSpeaker(cycles, 0);
}

void AppleVM::Reset()
{
  // A cold boot resets the whole bus, so reset every installed peripheral card.
  // (Previously only the disk controller and mockingboard were reset, leaving
  // the mouse, hard drive, parallel, and Uthernet cards stale after a reboot or
  // a slot change -- and "Reboot and eject disks" never ejected hard drives.)
  for (int i = 1; i <= 7; i++) {
    Slot *card = ((AppleMMU *)mmu)->slots[i];
    if (card) card->Reset();
  }
  g_speaker->reset();
  mmu->Reset();

  g_cpu->pc = (((AppleMMU *)mmu)->read(0xFFFD) << 8) | ((AppleMMU *)mmu)->read(0xFFFC);

  // give the keyboard a moment to depress keys upon startup
  keyboard->maintainKeyboard(0);
}

// A warm reset: the RESET line reaches every card, and each clears what
// its hardware clears (the Disk II its motor and drive select). Nothing
// is ejected.
void AppleVM::busReset()
{
  for (int i = 1; i <= 7; i++) {
    Slot *card = ((AppleMMU *)mmu)->slots[i];
    if (card) card->busReset();
  }
}

void AppleVM::saveEverything()
{
  disk6->flushAll();
  g_filemanager->flush();
  if (saver)
    saver();
}

void AppleVM::Monitor()
{
  g_cpu->pc = 0xff69; // "call -151"                                                                             
  ((AppleMMU *)mmu)->readSwitches(0xC054); // make sure we're in page 1                                                      
  ((AppleMMU *)mmu)->readSwitches(0xC056); // and that hires is off                                                          
  ((AppleMMU *)mmu)->readSwitches(0xC051); // and text mode is on                                                            
}

const char *AppleVM::DiskName(uint8_t drivenum)
{
  return disk6->DiskName(drivenum);
}

void AppleVM::ejectDisk(uint8_t drivenum)
{
  disk6->ejectDisk(drivenum);
}

void AppleVM::insertDisk(uint8_t drivenum, const char *filename, bool drawIt)
{
  disk6->insertDisk(drivenum, filename, drawIt);
}

const char *AppleVM::HDName(uint8_t drivenum)
{
  return hd32->diskName(drivenum);
}

void AppleVM::ejectHD(uint8_t drivenum)
{
  hd32->ejectDisk(drivenum);
}

void AppleVM::insertHD(uint8_t drivenum, const char *filename)
{
  hd32->insertDisk(drivenum, filename);
}

const char *AppleVM::driveLabel(uint8_t d)
{
  static const char * const labels[4] = {
    "Disk drive 1...",
    "Disk drive 2...",
    "Hard drive 1...",
    "Hard drive 2...",
  };
  return labels[d & 3];
}

const char *AppleVM::driveFilter(uint8_t d)
{
  return isHardDrive(d) ? "img,hdv,2mg" : "dsk,.po,nib,woz";
}

const char *AppleVM::driveMissing(uint8_t d)
{
  if (isHardDrive(d))
    return g_slotHD32 ? NULL : "No hard drive card.";
  return g_slotDiskII ? NULL : "No Disk II controller.";
}

const char *AppleVM::driveImage(uint8_t d)
{
  return isHardDrive(d) ? HDName(d - 2) : DiskName(d);
}

bool AppleVM::driveInsert(uint8_t d, const char *path, bool drawIt)
{
  if (isHardDrive(d))
    insertHD(d - 2, path);
  else
    insertDisk(d, path, drawIt);
  return true;
}

void AppleVM::driveEject(uint8_t d)
{
  if (isHardDrive(d))
    ejectHD(d - 2);
  else
    ejectDisk(d);
}

void AppleVM::warmReset()
{
  g_cpu->Reset();
  busReset();
}

void AppleVM::coldReboot()
{
  Reset();
  g_cpu->Reset();
}

void AppleVM::displayTypeChanged()
{
  if (vmdisplay)
    ((AppleDisplay *)vmdisplay)->displayTypeChanged();
}

VMKeyboard * AppleVM::getKeyboard()
{
  return keyboard;
}

bool AppleVM::isMouseEnabled()
{
  return mouse && mouse->isEnabled();
}
