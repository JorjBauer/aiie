// The IIgs's front end on the Teensy 4.1. teensy.ino calls gsSetup()
// at power on when the IIgs is the saved machine, and gsLoop() from
// then on. It's sdl/aiie-gs.cpp's run loop with the Teensy's parts:
//
// - The IIgs's RAM and the disk images are in PSRAM (gsalloc.h), and
//   the ROM is built in (iigs/gsrom-rom.h).
// - GSDisplay draws straight into the ILI9341's frame buffer, which DMA
//   sends to the panel on its own. We draw every other frame (30Hz):
//   the CPU has about 8% to spare at 600MHz, and a frame costs about 1ms.
// - The USB keyboard is the ADB keyboard. F10 (or PrintScreen, or the
//   reset button) is the BIOS, and Control-F12 is Control-Reset.
// - The analog joystick is paddles 0 and 1.
// - A strip across the top shows the drive lights and the battery, and
//   warns when the battery is low.
// - The DOC's samples are mixed into the speaker's audio (teensy-speaker).
// - The settings are /AIIEGS.CFG and the battery RAM is /AIIEGS.BRM, on
//   the SD card. Nothing ever quits here, so we save them (and flush the
//   3.5" disks) when the BIOS opens and closes, before the Machine row
//   resets the Teensy, and every couple of seconds when they've changed.
//
// Over the USB serial port it prints a status line every 5 seconds: the
// speed against real time, and where the Teensy's time goes. Used for
// debugging and probably will be pulled when it's looking good.
//
// - A USB mouse is the ADB mouse.
//
// FIXME: no RA8875 panel, and no game controller buttons.

#include <Arduino.h>
#include <Bounce2.h>
#include <string.h>

#include "teensy-gs.h"
#include "teensy-display.h"
#include "teensy-filemanager.h"
#include "teensy-prefs.h"
#include "teensy-speaker.h"
#include "teensy-paddles.h"
#include "teensy-usb.h"
#include "teensy-keyboard.h"
#include "globals.h"
#include "bios.h"
#include "biosmachine.h"
#include "physicalkeyboard.h"
#include "cpu816.h"
#include "gsmmu.h"
#include "gsdisplay.h"
#include "gsbiosmachine.h"
#include "gsprefs.h"
#include "hd32.h"
#include "uthernet2.h"
#include "uthernet2interface.h"
#include "parallelcard.h"
#include "imagewriter.h"
#include "teensy-printer.h"
#include "teensy-testconsole.h"
#include "teensy-hangwatch.h"
#include "gsrom-rom.h"

extern "C" uint8_t external_psram_size;   // in MB, from the Teensy's startup code

extern BIOS bios;
extern TeensyUSB usb;
extern Bounce resetButtonDebouncer;
extern void writePrefs();
extern void bringUpUthernetLink();
extern uint8_t usbScancode(uint8_t keycode);

#define TICKS_PER_FRAME (262 * 65 * 14)
#define MASTER_HZ 14318180.0
#define FRAME_US (TICKS_PER_FRAME * 1000000.0 / MASTER_HZ)

#define GSPREFS_FILE "/AIIEGS.CFG"
#define GSBRAM_FILE "/AIIEGS.BRM"

uint8_t g_runMachine = MACHINE_IIE;

static GSMMU *mmu = NULL;
static Cpu816 *cpu = NULL;
static GSDisplay *video = NULL;
static GSSlotBus *slotBus = NULL;
static HD32 *hd32 = NULL;
static Uthernet2 *uthernet = NULL;
static GSBIOSMachine *biosMachine = NULL;

static TeensyKeyboard *builtin = NULL;

// While the BIOS is up, the USB keyboard's keys go here instead of to
// the ADB (as in sdl/aiie-gs.cpp). The BIOS reads them and the built-in
// keyboard's through this.
#define BIOS_KEYRING 32
class GSBIOSKeyboard : public PhysicalKeyboard {
 public:
  GSBIOSKeyboard() : PhysicalKeyboard(NULL) { head = tail = 0; }
  // The built-in keyboard's keys go to the ADB (through GSBuiltinKeys),
  // but not while the BIOS is reading them
  virtual void maintainKeyboard() {
    if (builtin && !g_biosInterrupt)
      builtin->maintainKeyboard();
  }
  virtual bool kbhit() {
    if (head != tail)
      return true;
    return builtin && builtin->kbhit();
  }
  virtual int8_t read() {
    if (head == tail)
      return builtin ? builtin->read() : PK_NONE;
    uint8_t k = ring[tail];
    tail = (uint8_t)((tail + 1) % BIOS_KEYRING);
    return (int8_t)k;
  }
  void push(uint8_t k) {
    uint8_t next = (uint8_t)((head + 1) % BIOS_KEYRING);
    if (next != tail) {
      ring[head] = k;
      head = next;
    }
  }

 private:
  uint8_t ring[BIOS_KEYRING];
  volatile uint8_t head, tail;
};
static GSBIOSKeyboard biosKeys;

// The USB keys that are down (to ignore the library's repeats), the
// modifiers they hold, and how many of them make characters
static bool keyDown[256];
static bool leftShift, rightShift, control, command, option, capsLock;
static uint8_t charKeys;

// The same, held on the built-in keyboard
static bool bLeftShift, bRightShift, bControl, bCommand, bOption;

static uint8_t modifiers()
{
  uint8_t m = 0;
  if (leftShift || rightShift || bLeftShift || bRightShift) m |= ADBMOD_SHIFT;
  if (control || bControl) m |= ADBMOD_CONTROL;
  if (capsLock || (builtin && builtin->getCapsLock())) m |= ADBMOD_CAPSLOCK;
  if (command || bCommand) m |= ADBMOD_COMMAND;
  if (option || bOption) m |= ADBMOD_OPTION;
  return m;
}

// The built-in keyboard's keys: modifiers as PK_ codes, and
// characters with Shift, Caps Lock, and Control already
// applied. Return, Escape, Delete, Tab, and the arrows are already
// the ADB's codes.
class GSBuiltinKeys : public VMKeyboard {
 public:
  virtual void keyDepressed(uint8_t k) { key(k, true); }
  virtual void keyReleased(uint8_t k) { key(k, false); }
  virtual void maintainKeyboard(int64_t cycleCount) {}

 private:
  void key(uint8_t k, bool down) {
    switch (k) {
    case PK_LSHFT: bLeftShift = down; break;
    case PK_RSHFT: bRightShift = down; break;
    case PK_CTRL: bControl = down; break;
    case PK_LA: bCommand = down; break;    // open apple is Command
    case PK_RA: bOption = down; break;     // closed apple is Option
    case PK_LOCK: break;
    default:
      if (k == 0 || k >= 0x80)
        return;
      if (down) {
        charKeys++;
        mmu->adb.setModifiers(modifiers());
        mmu->adb.keyDown(k, false);
      } else if (charKeys && --charKeys == 0) {
        mmu->adb.keyUp();
      }
      return;
    }
    mmu->adb.setModifiers(modifiers());
  }
};
static GSBuiltinKeys builtinKeys;

// Shifted digits and punctuation on a US keyboard
static uint8_t shifted(uint8_t c)
{
  static const char from[] = "1234567890-=[]\\;',./`";
  static const char to[]   = "!@#$%^&*()_+{}|:\"<>?~";
  for (int i = 0; from[i]; i++)
    if (from[i] == c) return to[i];
  return c;
}

// The ASCII the ADB microcontroller would make of a key from the //e's
// scancode table, or -1. Return, Escape, Delete, Tab, and the arrows are
// already the IIgs's codes there (Hardware Reference, Appendix D).
static int asciiFor(uint8_t sc)
{
  int c = sc;
  if (sc >= 0x80 || sc == 0)
    return -1;
  if (c >= 'a' && c <= 'z') {
    if (leftShift || rightShift || capsLock)
      c -= 0x20;
  } else if (c >= ' ' && c < 0x7F && (leftShift || rightShift)) {
    c = shifted(c);
  }
  // Control-@ through Control-_ (Table D-6, p. 263)
  if (c >= 0x40 && c < 0x7F && control)
    c &= 0x1F;
  return c;
}

// USB keycodes 84-99 are the keypad
static bool isKeypad(uint8_t keycode)
{
  return keycode >= 84 && keycode <= 99;
}

FLASHMEM static void handlePress(uint8_t keycode)
{
  if (keyDown[keycode])
    return;
  keyDown[keycode] = true;

  // F10 and PrintScreen open the BIOS, as on the //e
  if (keycode == 67 || keycode == 70) {
    g_biosInterrupt = true;
    return;
  }

  uint8_t sc = usbScancode(keycode);
  switch (sc) {
  case PK_LSHFT: leftShift = true; break;
  case PK_RSHFT: rightShift = true; break;
  case PK_CTRL: control = true; break;
  case PK_LA: command = true; break;     // open apple is Command
  case PK_RA: option = true; break;      // closed apple is Option
  case PK_LOCK:
    // (The USB library keeps the keyboard's light in step by itself)
    capsLock = !capsLock;
    break;
  default:
    {
      int c = asciiFor(sc);
      if (g_biosInterrupt) {
        if (c >= 0)
          biosKeys.push((uint8_t)c);
        return;
      }
      // Control-F12 is Control-Reset; the microcontroller pulls the
      // RESET line (Firmware Reference p. 175, Table 8-1)
      if (keycode == 69) {
        if (control) {
          mmu->Reset();
          cpu->Reset();
        }
        return;
      }
      if (c < 0)
        return;
      charKeys++;
      mmu->adb.setModifiers(modifiers());
      mmu->adb.keyDown((uint8_t)c, isKeypad(keycode));
    }
    return;
  }
  if (!g_biosInterrupt)
    mmu->adb.setModifiers(modifiers());
}

FLASHMEM static void handleRelease(uint8_t keycode)
{
  if (!keyDown[keycode])
    return;
  keyDown[keycode] = false;

  uint8_t sc = usbScancode(keycode);
  switch (sc) {
  case PK_LSHFT: leftShift = false; break;
  case PK_RSHFT: rightShift = false; break;
  case PK_CTRL: control = false; break;
  case PK_LA: command = false; break;
  case PK_RA: option = false; break;
  case PK_LOCK: break;
  default:
    // The any-key-down flag stays on until the last character key is up
    if (sc && sc < 0x80 && keycode != 69 && charKeys) {
      if (--charKeys == 0 && !g_biosInterrupt)
        mmu->adb.keyUp();
    }
    return;
  }
  if (!g_biosInterrupt)
    mmu->adb.setModifiers(modifiers());
}

// The USB library's callbacks only queue the keys, and gsLoop() hands
// them to the ADB between frames, so a key (or a Control-Reset) never
// fires in the middle of an instruction. Bit 8 is set for a press.
#define KEYQUEUE 32
static volatile uint16_t keyQueue[KEYQUEUE];
static volatile uint8_t keyHead, keyTail;

static void queueKey(uint16_t ev)
{
  uint8_t next = (uint8_t)((keyHead + 1) % KEYQUEUE);
  if (next != keyTail) {
    keyQueue[keyHead] = ev;
    keyHead = next;
  }
}

// The USB mouse is the ADB mouse. usb.maintain() calls this from the
// main loop, between frames.
static void gsMouse(int dx, int dy, bool button)
{
  if (g_biosInterrupt)
    return;
  mmu->adb.mouseMove(dx, dy);
  mmu->adb.mouseButton(button);
}

static void gsKeypress(uint8_t keycode) { queueKey(0x100 | keycode); }
static void gsKeyrelease(uint8_t keycode) { queueKey(keycode); }

static void handleKeys()
{
  while (keyTail != keyHead) {
    uint16_t ev = keyQueue[keyTail];
    keyTail = (uint8_t)((keyTail + 1) % KEYQUEUE);
    if (ev & 0x100)
      handlePress((uint8_t)ev);
    else
      handleRelease((uint8_t)ev);
  }

  static bool wasConnected = false;
  static bool shown = false;
  bool connected = usb.keyboardConnected();
  bool caps = capsLock || (builtin && builtin->getCapsLock());
  if (connected && (!wasConnected || caps != shown))
    usb.setCapsLED(caps);
  wasConnected = connected;
  shown = caps;
}

static SdFat *sd()
{
  return ((TeensyFileManager *)g_filemanager)->getSdFat();
}

static bool readFile(const char *name, void *to, size_t len)
{
  FsFile f = sd()->open(name, O_RDONLY);
  if (!f)
    return false;
  bool ok = f.size() == len && f.read(to, len) == (int)len;
  f.close();
  return ok;
}

static bool writeFile(const char *name, const void *from, size_t len)
{
  FsFile f = sd()->open(name, O_WRITE | O_CREAT | O_TRUNC);
  if (!f)
    return false;
  bool ok = f.write((const uint8_t *)from, len) == len;
  f.close();
  return ok;
}

FLASHMEM static bool readGSPrefs(gsprefs_t *p)
{
  // A version 2 file is shorter, so this doesn't use readFile()
  memset(p, 0, sizeof(*p));
  FsFile f = sd()->open(GSPREFS_FILE, O_RDONLY);
  if (!f)
    return false;
  int got = f.read(p, sizeof(*p));
  f.close();
  return got > 0 && gsPrefsValid(p, (size_t)got);
}

static void copyPath(char *to, const char *from)
{
  strncpy(to, from ? from : "", GSPREFS_PATH - 1);
  to[GSPREFS_PATH - 1] = 0;
}

// What's in the files now, so we only write them when something changed
static gsprefs_t savedPrefs;
static uint8_t savedBram[256];

FLASHMEM static void savePrefs()
{
  gsprefs_t p;
  memset(&p, 0, sizeof(p));
  p.magic = GSPREFSMAGIC;
  p.prefsSize = sizeof(gsprefs_t);
  p.version = GSPREFSVERSION;
  p.volume = g_volume;
  if (biosMachine) {
    p.slotUthernet = biosMachine->uthernetSlot();
    p.slotParallel = biosMachine->parallelSlot();
  }
  for (int i = 0; i < 2; i++) {
    copyPath(p.disk35[i], mmu->iwm.drive35[i].diskName());
    copyPath(p.disk525[i], mmu->iwm.drive525[i].diskName());
    copyPath(p.hd[i], hd32->diskName(i));
  }
  if (!memcmp(&p, &savedPrefs, sizeof(p)))
    return;
  if (writeFile(GSPREFS_FILE, &p, sizeof(p)))
    savedPrefs = p;
  else
    Serial.println("IIgs: couldn't save " GSPREFS_FILE);
}

static void saveBram()
{
  if (!memcmp(mmu->rtc.bram, savedBram, 256))
    return;
  if (writeFile(GSBRAM_FILE, mmu->rtc.bram, 256))
    memcpy(savedBram, mmu->rtc.bram, 256);
  else
    Serial.println("IIgs: couldn't save " GSBRAM_FILE);
}

// The 3.5" disks only write back to their images on flush(), so we
// flush a drive when the motor stops. The IIgs does that in ROM from
// its interrupt heartbeat... but a ProDOS 8 program with interrupts
// off will never spin down, so it will never idle, so we never
// flush...
static void flushQuiet35()
{
  static uint32_t lastWrites[2];
  for (int i = 0; i < 2; i++) {
    Disk35 &d = mmu->iwm.drive35[i];
    if ((!d.motorOn || d.writes == lastWrites[i]) && !d.flush())
      Serial.println("IIgs: couldn't write a 3.5\" disk image");
    lastWrites[i] = d.writes;
  }
}

// (FLASHMEM: the cold paths run from flash, to keep RAM1's code under
// a 32K bank boundary; past it, the stack loses a whole bank) The
// paddles' inversion state is stored in the //e's prefs, but both
// machines use it since it's the same physical joystick
FLASHMEM static void savePaddleInversion()
{
  TeensyPrefs tp;
  prefs_t p;
  if (tp.readPrefs(&p) &&
      (p.invertPaddleX != g_invertPaddleX || p.invertPaddleY != g_invertPaddleY)) {
    p.invertPaddleX = g_invertPaddleX;
    p.invertPaddleY = g_invertPaddleY;
    p.version = PREFSVERSION;
    tp.writePrefs(&p);
  }
}

// The network settings (the Wi-Fi, the NAT's subnet, and the forwarded
// ports) live in the //e's prefs, which both machines use; the IIgs's
// BIOS Network screen edits them same as the //e's
FLASHMEM static void saveNetworkSettings()
{
  TeensyPrefs tp;
  prefs_t p;
  if (!tp.readPrefs(&p))
    return;
  if (p.version >= 12 && !strcmp(p.wifiSSID, g_wifiSSID) && !strcmp(p.wifiPass, g_wifiPass) &&
      !strcmp(p.natFwd, g_natFwd) && !strcmp(p.natSubnet, g_natSubnet))
    return;
  strncpy(p.wifiSSID, g_wifiSSID, sizeof(p.wifiSSID) - 1);
  p.wifiSSID[sizeof(p.wifiSSID) - 1] = 0;
  strncpy(p.wifiPass, g_wifiPass, sizeof(p.wifiPass) - 1);
  p.wifiPass[sizeof(p.wifiPass) - 1] = 0;
  strncpy(p.natFwd, g_natFwd, sizeof(p.natFwd) - 1);
  p.natFwd[sizeof(p.natFwd) - 1] = 0;
  strncpy(p.natSubnet, g_natSubnet, sizeof(p.natSubnet) - 1);
  p.natSubnet[sizeof(p.natSubnet) - 1] = 0;
  p.version = PREFSVERSION;
  tp.writePrefs(&p);
}

FLASHMEM static void saveAll()
{
  if (!mmu->iwm.flush())
    Serial.println("IIgs: couldn't write a disk image");
  saveBram();
  savePrefs();
}

FLASHMEM static void readNetworkSettings()
{
  TeensyPrefs tp;
  prefs_t p;
  if (!tp.readPrefs(&p))
    return;
  if (p.version >= 10) {
    strncpy(g_wifiSSID, p.wifiSSID, sizeof(g_wifiSSID) - 1);
    g_wifiSSID[sizeof(g_wifiSSID) - 1] = 0;
    strncpy(g_wifiPass, p.wifiPass, sizeof(g_wifiPass) - 1);
    g_wifiPass[sizeof(g_wifiPass) - 1] = 0;
  }
  if (p.version >= 11) {
    strncpy(g_natFwd, p.natFwd, sizeof(g_natFwd) - 1);
    g_natFwd[sizeof(g_natFwd) - 1] = 0;
  }
  if (p.version >= 12) {
    strncpy(g_natSubnet, p.natSubnet, sizeof(g_natSubnet) - 1);
    g_natSubnet[sizeof(g_natSubnet) - 1] = 0;
  }
}

// The Uthernet II's slot changed (or was set from the prefs)
FLASHMEM static void uthernetSlotChanged(uint8_t slot)
{
  if (slot && !g_uthernet) {
    bringUpUthernetLink();
    if (g_uthernet)
      g_uthernet->applyForwardConfig();
  }
}

bool gsCanRun()
{
  return external_psram_size > 0 && ((TeensyDisplay *)g_display)->frame16() != NULL;
}

void saveMachineChoice(uint8_t machine)
{
  TeensyPrefs tp;
  prefs_t p;
  if (tp.readPrefs(&p) && p.machine != machine) {
    p.machine = machine;
    p.version = PREFSVERSION;
    tp.writePrefs(&p);
  }
}

class TeensyMachineSwitcher : public MachineSwitcher {
 public:
  virtual const char *switchTo(uint8_t machine) {
    if (machine == MACHINE_IIGS && !gsCanRun())
      return "The IIgs needs PSRAM and the ILI9341.";
    if (g_runMachine == MACHINE_IIGS)
      saveAll();
    else
      writePrefs();
    TeensyPrefs tp;
    prefs_t p;
    if (!tp.readPrefs(&p))
      return "Couldn't read the settings.";
    p.machine = machine;
    p.version = PREFSVERSION;
    if (!tp.writePrefs(&p))
      return "Couldn't save the settings.";
    Serial.flush();
    delay(50);
    // The Cortex-M7's application interrupt and reset control register:
    // the key and SYSRESETREQ
    SCB_AIRCR = 0x05FA0004;
    while (1)
      ;
  }
};
static TeensyMachineSwitcher teensySwitcher;
MachineSwitcher *g_machineSwitcher = &teensySwitcher;

static bool biosUp = false;
static uint64_t realUs = 0;       // microseconds since we started timing
static uint32_t lastCycle = 0;    // the cycle counter, at the last tickClock()
static uint64_t startUs = 0;      // realUs when frame 0 started
static int64_t frames = 0;

// The timer used to be micros(), but that counts the SysTick interrupt.
// Took a minute to find the drift... it stops when interrupts are off,
// so this uses the CPU's cycle counter now

static uint64_t realCycles = 0;
static void tickClock()
{
  uint32_t now = ARM_DWT_CYCCNT;
  realCycles += (uint32_t)(now - lastCycle);
  lastCycle = now;
  realUs = realCycles / (F_CPU_ACTUAL / 1000000);
}

static void restartTiming()
{
  tickClock();
  startUs = realUs;
  frames = 0;
}

static uint32_t drawUs = 0, drawCount = 0;
static int64_t statFrames = 0;
static uint64_t statStart = 0;
static uint64_t cpuCycles, drawCycles, inputCycles, saveCycles, waitCycles;
static uint32_t lateFrames, restarts;

// Status strip for the IIgs, above both pictures (line 20 for super hires,
// line 24 for //e graphics).
#define STRIP_Y 4
#define STRIP_H 12
static uint16_t *strip = NULL;   // STRIP_H rows of GS_FRAME_W

#define LIGHT_ON 0xFA00     // the //e's drive light colors
#define LIGHT_OFF 0x58A2
#define STRIP_BOX 0x0000
#define STRIP_TEXT 0xFFFF
#define WARN_TEXT 0xF800

// Battery, read from pin 21. It's connected to a voltage divider. 10
// readings - one per frame, every 30 seconds so that we're sure it is
// settled. The boost module holds the Teensy's Vin at 5v, so we don't
// clip based on the Teensy's voltage needs; instead, we respond to
// the lithium cell's readings under load. Nearly dead at 3.3v; 15-20%
// estimated remaining at 3.5v, and we warn at/below that level.

#define BATTERY_LEVEL_PIN 20
#define BATTERY_SELECT_PIN 21
#define BATTERY_EMPTY 3.58f   // the r9 starts flaking out around 3.57v
#define BATTERY_LOW 3.65f
#define BATTERY_FULL 4.15f
enum { BAT_IDLE, BAT_SETTLING, BAT_READING };
static uint8_t batteryState = BAT_IDLE;
static uint64_t batteryNext = 0;
static uint32_t batterySum;
static uint8_t batteryCount;
static float batteryVolts = 0;   // reads 0 until we get a first reading

static void runBattery(uint64_t now)
{
  switch (batteryState) {
  case BAT_IDLE:
    if (now >= batteryNext) {
      digitalWrite(BATTERY_SELECT_PIN, HIGH);
      batteryNext = now + 1000000;
      batteryState = BAT_SETTLING;
    }
    break;
  case BAT_SETTLING:
    if (now >= batteryNext) {
      batterySum = 0;
      batteryCount = 0;
      batteryState = BAT_READING;
    }
    break;
  case BAT_READING:
    batterySum += analogRead(BATTERY_LEVEL_PIN);
    if (++batteryCount == 10) {
      digitalWrite(BATTERY_SELECT_PIN, LOW);
      // 8-bit readings of half the voltage, against 3.3V
      batteryVolts = batterySum / 10.0f / 256.0f * 3.3f * 2;
      batteryNext = now + 30000000;
      batteryState = BAT_IDLE;
    }
    break;
  }
}

static void stripRect(int x, int y, int w, int h, uint16_t c)
{
  for (int row = y; row < y + h; row++)
    for (int col = x; col < x + w; col++)
      if (row >= 0 && row < STRIP_H && col >= 0 && col < GS_FRAME_W)
        strip[row * GS_FRAME_W + col] = c;
}

// Text in the Apple font, 8 pixels a character, at row 2 of the strip.
static int stripText(int x, const char *str, uint16_t c)
{
  for (; *str; str++, x += 8) {
    const unsigned char *g = PhysicalDisplay::glyphFor(*str);
    for (int row = 0; row < 8; row++)
      for (int col = 0; col < 7; col++)
        if (g[row] & (1 << col))
          stripRect(x + col, 2 + row, 1, 1, c);
  }
  return x;
}

static int stripLight(int x, const char *label, bool on)
{
  x = stripText(x, label, STRIP_TEXT);
  stripRect(x + 1, 3, 6, 6, on ? LIGHT_ON : LIGHT_OFF);
  return x + 12;
}

static void drawStrip(uint16_t *fb)
{
  uint16_t border = GSDisplay::pixel(GSDisplay::appleColor(mmu->border));
  stripRect(0, 0, GS_FRAME_W, STRIP_H, border);

  int8_t active = mmu->iwm.activeDrive();
  // The hard drive's light stays on a moment after a transfer so it's
  // human-visible
  static uint32_t lastTransfers = 0;
  static uint64_t hdUntil = 0;
  uint32_t transfers = hd32->transfers[0] + hd32->transfers[1];
  if (transfers != lastTransfers) {
    lastTransfers = transfers;
    hdUntil = realUs + 150000;
  }

  const int boxW = 4 + (3 * 8 + 12) + 4 + (4 * 8 + 12) + 4 + (2 * 8 + 12) + 4 + 22 + 4;
  int x = GS_FRAME_W - boxW - 2;
  stripRect(x, 0, boxW, STRIP_H, STRIP_BOX);
  x += 4;
  x = stripLight(x, "3.5", active == 0 || active == 1) + 4;
  x = stripLight(x, "5.25", active == 2 || active == 3) + 4;
  x = stripLight(x, "HD", realUs < hdUntil) + 4;

  stripRect(x, 2, 19, 8, STRIP_TEXT);
  stripRect(x + 1, 3, 17, 6, STRIP_BOX);
  stripRect(x + 19, 4, 2, 4, STRIP_TEXT);
  if (batteryVolts > 0) {
    float level = (batteryVolts - BATTERY_EMPTY) / (BATTERY_FULL - BATTERY_EMPTY);
    if (level < 0) level = 0;
    if (level > 1) level = 1;
    uint16_t c = (batteryVolts < BATTERY_LOW) ? 0xF800 : (level < 0.5f ? 0xFFE0 : 0x07E0);
    int w = (int)(level * 15 + 0.5f);
    if (w < 1) w = 1;
    stripRect(x + 2, 4, w, 4, c);
  }

  // Low: flash a warning twice per second
  if (batteryVolts > 0 && batteryVolts < BATTERY_LOW && ((realUs / 500000) & 1)) {
    stripRect(2, 0, 4 + 11 * 8 + 4, STRIP_H, STRIP_BOX);
    stripText(6, "LOW BATTERY", WARN_TEXT);
  }

  memcpy(fb + STRIP_Y * GS_FRAME_W, strip, STRIP_H * GS_FRAME_W * sizeof(uint16_t));
}

#ifdef AIIE_TEST_CONSOLE
// The IIgs's side of the test console (teensy-testconsole.h): keys go
// to the ADB, and the BIOS's keys to its ring
FLASHMEM static void tcKeyDown(uint8_t k) { mmu->adb.keyDown(k, false); }
FLASHMEM static void tcKeyUp(uint8_t k) { mmu->adb.keyUp(); }
FLASHMEM static void tcBiosKey(uint8_t k) { biosKeys.push(k); }

FLASHMEM static char tcFold(uint8_t c)
{
  c &= 0x7F;
  return (char)(c < 0x20 ? c + 0x40 : c);
}

// The text page from banks $E0 and $E1
FLASHMEM static uint8_t tcText(char out[24][80])
{
  const uint8_t *e0 = mmu->slowRam;
  const uint8_t *e1 = mmu->slowRam + 0x10000;
  bool col80 = mmu->col80;
  uint16_t base = (!col80 && mmu->page2 && !mmu->store80) ? 0x800 : 0x400;
  for (uint8_t r = 0; r < 24; r++) {
    uint16_t row = base + 0x80 * (r & 7) + 0x28 * (r >> 3);
    for (uint8_t i = 0; i < 40; i++) {
      if (col80) {
        out[r][i * 2] = tcFold(e1[row + i]);
        out[r][i * 2 + 1] = tcFold(e0[row + i]);
      } else
        out[r][i] = tcFold(e0[row + i]);
    }
  }
  return col80 ? 80 : 40;
}

FLASHMEM static double tcSeconds() { return mmu->ticks / MASTER_HZ; }
FLASHMEM static float tcBattery() { return batteryVolts; }
static TestConsoleHooks tcHooks;
#endif

FLASHMEM const char *gsSetup()
{
  if (!external_psram_size)
    return "the IIgs's RAM needs PSRAM, and there's none";
  TeensyDisplay *td = (TeensyDisplay *)g_display;
  uint16_t *fb = td->frame16();
  if (!fb)
    return "the IIgs only draws on the ILI9341 panel so far";

  mmu = new GSMMU();
  if (!mmu->fastRam || !mmu->slowRam || !mmu->rom || !mmu->doc.ram)
    return "couldn't allocate the IIgs's memory";
  mmu->loadROM(gsRomData, sizeof(gsRomData));
  cpu = new Cpu816();
  cpu->SetBus(mmu);
  mmu->setCpu(cpu);

  // The HD32 card's boot code jumps to the floppy's slot when it has no
  // image - that's the IIgs's slot 6
  g_slotDiskII = 6;
  g_slotHD32 = 7;
  g_speed = 1023000;

  gsprefs_t prefs;
  bool havePrefs = readGSPrefs(&prefs);
  if (!havePrefs)
    memset(&prefs, 0, sizeof(prefs));
  savedPrefs = prefs;
  g_volume = havePrefs ? prefs.volume : 7;

  slotBus = new GSSlotBus(mmu);
  hd32 = new HD32(slotBus);
  hd32->setEnabled(1);
  mmu->insertCard(7, hd32);
  for (int i = 0; i < 2; i++) {
    if (prefs.hd[i][0])
      hd32->insertDisk(i, prefs.hd[i]);
    if (prefs.disk35[i][0] && mmu->iwm.drive35[i].present &&
        !mmu->iwm.drive35[i].insert(prefs.disk35[i]))
      Serial.printf("IIgs: couldn't put %s back in the 3.5\" drive\n", prefs.disk35[i]);
    if (prefs.disk525[i][0] && !mmu->iwm.drive525[i].insert(prefs.disk525[i]))
      Serial.printf("IIgs: couldn't put %s back in the 5.25\" drive\n", prefs.disk525[i]);
  }

  if (readFile(GSBRAM_FILE, savedBram, 256))
    memcpy(mmu->rtc.bram, savedBram, 256);
  else
    memcpy(savedBram, mmu->rtc.bram, 256);   // ROM 3's defaults

  {
    TeensyPrefs tp;
    prefs_t p;
    if (tp.readPrefs(&p)) {
      g_invertPaddleX = p.invertPaddleX;
      g_invertPaddleY = p.invertPaddleY;
    }
  }
  g_paddles = new TeensyPaddles(A3, A2, g_invertPaddleX, g_invertPaddleY);

  video = new GSDisplay(mmu);
  video->setFrame(fb);
  video->reservedFirst = STRIP_Y;
  video->reservedCount = STRIP_H;
  strip = (uint16_t *)malloc(STRIP_H * GS_FRAME_W * sizeof(uint16_t));
  pinMode(BATTERY_SELECT_PIN, OUTPUT);
  digitalWrite(BATTERY_SELECT_PIN, LOW);
  pinMode(BATTERY_LEVEL_PIN, INPUT);
  cpu->Reset();

  builtin = new TeensyKeyboard(&builtinKeys);
  g_keyboard = &biosKeys;
  biosMachine = new GSBIOSMachine(mmu, cpu, hd32);
  biosMachine->setSaver(saveAll);   // before a firmware update

  readNetworkSettings();
  uthernet = new Uthernet2(slotBus);
  biosMachine->setUthernet(uthernet, prefs.slotUthernet, uthernetSlotChanged);
  if (!g_printer)
    g_printer = new TeensyPrinter();
  biosMachine->setParallel(new ParallelCard(), prefs.slotParallel);
  mmu->scc.attach(0, new ImageWriter());
  bios.setMachine(biosMachine);
  bios.setSwitcher(g_machineSwitcher);
#ifdef AIIE_TEST_CONSOLE
  tcHooks.machine = "gs";
  tcHooks.keyDown = tcKeyDown;
  tcHooks.keyUp = tcKeyUp;
  tcHooks.biosKey = tcBiosKey;
  tcHooks.textScreen = tcText;
  tcHooks.seconds = tcSeconds;
  tcHooks.battery = tcBattery;
  tcHooks.bios = biosMachine;
  testConsoleSetHooks(&tcHooks);
#endif

  usb.init();
  usb.attachKeypress(gsKeypress);
  usb.attachKeyrelease(gsKeyrelease);
  usb.attachMouse(gsMouse);

  g_gsDoc = &mmu->doc;
  g_speaker->begin();
  g_runMachine = MACHINE_IIGS;
  Serial.println("IIgs: running");
  lastCycle = ARM_DWT_CYCCNT;
  restartTiming();
  statStart = realUs;
  return NULL;
}

FLASHMEM static void openBIOS()
{
  g_biosInterrupt = true;
  biosUp = true;
  charKeys = 0;
  mmu->adb.keyUp();
  saveAll();
}

FLASHMEM static void closeBIOS()
{
  g_biosInterrupt = false;
  biosUp = false;
  charKeys = 0;
  mmu->adb.keyUp();
  mmu->adb.setModifiers(modifiers());
  g_speaker->begin();   // the volume may have changed
  saveAll();
  savePaddleInversion();
  saveNetworkSettings();
  restartTiming();
}

FLASHMEM static void status()
{
  double real = (realUs - statStart) / 1e6;
  double emulated = statFrames * FRAME_US / 1e6;
  double all = real * F_CPU_ACTUAL / 100.0;   // cycles in 1%
  uint32_t audio = g_audioCycles;
  g_audioCycles = 0;
  if (all <= 0)
    all = 1;
  Serial.printf("IIgs: %.2fx real time, %lu frames drawn at %luus each\n",
                real > 0 ? emulated / real : 0.0, (unsigned long)drawCount,
                (unsigned long)(drawCount ? drawUs / drawCount : 0));
  Serial.printf("      cpu %.1f%%, draw %.1f%%, audio %.1f%%, input %.1f%%, "
                "other %.1f%%, waiting %.1f%%; %lu late frames, %lu restarts\n",
                cpuCycles / all, drawCycles / all, audio / all, inputCycles / all,
                saveCycles / all, waitCycles / all, (unsigned long)lateFrames,
                (unsigned long)restarts);
  statFrames = 0;
  statStart = realUs;
  drawUs = drawCount = 0;
  cpuCycles = drawCycles = inputCycles = saveCycles = waitCycles = 0;
  lateFrames = restarts = 0;
}

void gsLoop()
{
  hangCrumb(HW_PHASE, HWP_GS_INPUT);   // only in -DAIIE_HANG_WATCH builds
  uint32_t c0 = ARM_DWT_CYCCNT;
  tickClock();
  usb.maintain();
  handleKeys();
  // A few of the built-in keyboard's events (it hands over one a call)
  for (int i = 0; i < 4; i++)
    biosKeys.maintainKeyboard();

  // The reset button opens the BIOS once it's let go, because the BIOS
  // reads a held button as Escape
  resetButtonDebouncer.update();
  if (!g_biosInterrupt && !resetButtonDebouncer.read()) {
    while (!resetButtonDebouncer.read())
      resetButtonDebouncer.update();
    g_biosInterrupt = true;
  }

  if (g_biosInterrupt) {
    hangCrumb(HW_PHASE, HWP_GS_BIOS);
    static uint64_t nextBios = 0;
    if (!biosUp) {
      openBIOS();
      nextBios = 0;
    }
    if (realUs >= nextBios) {
      nextBios = realUs + 100000;
      if (!bios.loop())
        closeBIOS();
    }
    return;
  }

  uint32_t c1 = ARM_DWT_CYCCNT;
  inputCycles += c1 - c0;

  hangCrumb(HW_PHASE, HWP_GS_CPU);
  int64_t target = mmu->ticks + TICKS_PER_FRAME;
  uint32_t frameStart = ARM_DWT_CYCCNT;
  uint32_t steps = 0;
  // With a Uthernet, the frame runs in segments of 4 lines and the
  // network is serviced before each chunk (about 4,000 times a
  // second).  Without an Uthernet, it's done in one pass so the
  // inner loop has nothing extra.
  bool net = biosMachine->uthernetSlot() != 0;
  bool stuck = false;
  while (mmu->ticks < target && !stuck) {
    int64_t until = target;
    if (net) {
      uthernet->tick(mmu->megaCycles());
      if (mmu->ticks + 4 * 65 * 14 < target)
        until = mmu->ticks + 4 * 65 * 14;
    }
    while (mmu->ticks < until) {
      // A 65816 in WAI or STP registers no bus cycles, so the clock (and the
      // interrupts that would wake it) has to move on without it
#ifdef AIIE_HANG_WATCH
      if (!(steps & 0xFF))
        hangCrumb(HW_PC, ((uint32_t)cpu->pbr << 16) | cpu->pc);
#endif
      if (cpu->stopped || (cpu->waiting && !cpu->irqPending && !cpu->nmiPending))
        mmu->idle(until);
      else
        cpu->step();
      // A frame should take 16.7ms. One that takes more than a second
      // is stuck; give up on it, so the loop (and the reset button's
      // BIOS) keeps running.
      if (!(++steps & 0xF) &&
          ARM_DWT_CYCCNT - frameStart > F_CPU_ACTUAL) {
        stuck = true;
        break;
      }
    }
  }
  uint32_t c2 = ARM_DWT_CYCCNT;
  cpuCycles += c2 - c1;
  hangCrumb(HW_PHASE, HWP_GS_SPEAKER);
  g_speaker->maintainSpeaker(mmu->megaCycles(), 0);
  frames++;
  statFrames++;

  hangCrumb(HW_PHASE, HWP_GS_DRAW);
  if (!(frames & 1)) {
    uint32_t t = micros();
    video->draw();
    hangCrumb(HW_PHASE, HWP_GS_DRAWN);
    if (strip)
      drawStrip(((TeensyDisplay *)g_display)->frame16());
    hangCrumb(HW_PHASE, HWP_GS_STRIPPED);
    ((TeensyDisplay *)g_display)->blit();
    hangCrumb(HW_PHASE, HWP_GS_BLITTED);
    drawUs += micros() - t;
    drawCount++;
  }
  uint32_t c3 = ARM_DWT_CYCCNT;
  drawCycles += c3 - c2;

  hangCrumb(HW_PHASE, HWP_GS_BATTERY);
  mmu->paddle[0] = g_paddles->paddle0();
  mmu->paddle[1] = g_paddles->paddle1();
  runBattery(realUs);

  hangCrumb(HW_PHASE, HWP_GS_SAVE);
  // Save what's changed every couple seconds (about 120 frames)
  if (!(frames % 120)) {
    flushQuiet35();
    hd32->maintenance(mmu->megaCycles());
    saveBram();
    savePrefs();
  }
  uint32_t c4 = ARM_DWT_CYCCNT;
  saveCycles += c4 - c3;

  hangCrumb(HW_PHASE, HWP_GS_STATUS);
  tickClock();
  if (realUs - statStart >= 5000000)
    status();

  hangCrumb(HW_PHASE, HWP_GS_PACING);
  // Hold to real time: frame n is due n frame lengths after we began.
  // If we're far behind (e.g. after an SD card write), reset the counter 
  // and pretend it didn't happen; running flat out to "catch up" would be
  // too jarring. The machine already paused visibly, just accept it.
  uint64_t due = startUs + (uint64_t)(frames * FRAME_US);
  if (realUs > due)
    lateFrames++;
  if (realUs > due + 100000) {
    restarts++;
    restartTiming();
  } else {
    while (realUs < due) {
      usb.maintain();
      tickClock();
    }
  }
  waitCycles += ARM_DWT_CYCCNT - c4;
}
