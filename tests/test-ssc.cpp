// test-ssc: the Super Serial Card, its 6551, and its ROM, entered by the
// real CPU in several slots.
//
// The hardware half drives the card's registers directly and checks
// them against the manual (Table A-7) and the 6551 data sheet. The
// ROM half is based on what the manual says: the ID bytes (Table
// A-2), PR#n through the output hook, and the Pascal 1.1 entries
// (Table A-1).

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

#include "cpu.h"
#include "applemmu.h"
#include "appledisplay.h"
#include "ssc.h"
#include "serialdevice.h"
#include "physicalspeaker.h"
#include "physicalpaddles.h"
#include "physicaldisplay.h"
#include "physicalmouse.h"
#include "physicalprinter.h"
#include "filemanager.h"
#include "vmram.h"
#include "vm.h"
#include "vmui.h"
#include "nix-filemanager.h"
#include "applevm.h"
#include "globals.h"

const char *AppleVM::DiskName(uint8_t) { return ""; }
const char *AppleVM::HDName(uint8_t) { return ""; }

// ---------------------------------------------------------------------
// stubs

class NullDisplay : public PhysicalDisplay {
public:
  virtual ~NullDisplay() {}
  virtual void blit() {}
  virtual void flush() {}
  virtual void drawUIImage(uint8_t) {}
  virtual void drawDriveActivity(int8_t, int8_t, int8_t, int8_t) {}
  virtual void drawImageOfSizeAt(const uint8_t *, uint16_t, uint16_t,
                                 uint16_t, uint16_t) {}
  virtual void drawPixel(uint16_t, uint16_t, uint16_t) {}
  virtual void clrScr(uint8_t) {}
  virtual void cacheDoubleWidePixel(uint16_t, uint16_t, uint8_t) {}
  virtual void cachePixel(uint16_t, uint16_t, uint8_t) {}
};

class NullSpeaker : public PhysicalSpeaker {
public:
  virtual ~NullSpeaker() {}
  virtual void begin() {}
  virtual void reset() {}
  virtual void toggle(int64_t) {}
  virtual void maintainSpeaker(int64_t, uint64_t) {}
  virtual void beginMixing() {}
  virtual void mixOutput(uint8_t) {}
};

class NullPaddles : public PhysicalPaddles {
public:
  virtual ~NullPaddles() {}
  virtual void startReading() {}
  virtual uint8_t paddle0() { return 0xFF; }
  virtual uint8_t paddle1() { return 0xFF; }
};

class NullUI : public VMui {
public:
  virtual void drawStaticUIElement(uint8_t) {}
  virtual void drawOnOffUIElement(uint8_t, bool) {}
  virtual void drawPercentageUIElement(uint8_t, uint8_t) {}
  virtual void blit() {}
};

class NullPrinter : public PhysicalPrinter {
public:
  virtual void addLine(uint8_t *) {}
  virtual void update() {}
  virtual void moveDownPixels(uint8_t) {}
};

class Recorder : public SerialDevice {
public:
  uint8_t got[4096]; int n;
  const char *reply; bool isReady;
  Recorder() { n = 0; reply = ""; isReady = true; }
  virtual void receive(uint8_t b) { if (n < (int)sizeof(got)) got[n] = b; n++; }
  virtual int send() { return *reply ? (uint8_t)*reply++ : -1; }
  virtual bool ready() { return isReady; }
  void clear() { n = 0; }
};

FileManager *g_filemanager = NULL;
Cpu *g_cpu = NULL;
VMui *g_ui = NULL;
VMRam g_ram;
PhysicalSpeaker *g_speaker = NULL;
PhysicalPaddles *g_paddles = NULL;
PhysicalMouse *g_mouse = NULL;
PhysicalDisplay *g_display = NULL;
PhysicalPrinter *g_printer = NULL;
VM *g_vm = NULL;
uint8_t g_ramworksSize = 0;
bool g_cycleBeacon = false;
uint8_t g_slotDiskII = 0;
uint8_t g_slotHD32 = 0;
uint8_t g_slotSSC = 0;
uint8_t g_displayType = m_blackAndWhite;
uint8_t g_luminanceCutoff = 0;
bool g_video7 = false;

class LoggingSSC : public SSC {
public:
  struct { bool write; uint8_t reg, value; } log[16];
  int next;
  LoggingSSC(SerialDevice *dev) : SSC(dev) { next = 0; }
  virtual uint8_t readSwitches(uint8_t s) {
    uint8_t v = SSC::readSwitches(s);
    note(false, s, v);
    return v;
  }
  virtual void writeSwitches(uint8_t s, uint8_t v) {
    SSC::writeSwitches(s, v);
    note(true, s, v);
  }
  struct { bool write; uint8_t reg, value; } first[32];
  void note(bool w, uint8_t s, uint8_t v) {
    if (next < 32) { first[next].write = w; first[next].reg = s; first[next].value = v; }
    log[next % 16].write = w; log[next % 16].reg = s; log[next % 16].value = v;
    next++;
  }
  void dump() {
    printf("    the card's first register accesses in this call:\n");
    for (int i = 0; i < next && i < 32; i++)
      printf("      %s $C0n%X %s $%02X\n", first[i].write ? "write" : "read ",
             first[i].reg, first[i].write ? "<-" : "->", first[i].value);
    int from = next > 16 ? next - 16 : 0;
    if (from < 32) from = 32;
    if (from < next) printf("    ...and the last ones (%d in all):\n", next);
    for (int i = from; i < next; i++)
      printf("      %s $C0n%X %s $%02X\n", log[i % 16].write ? "write" : "read ",
             log[i % 16].reg, log[i % 16].write ? "<-" : "->", log[i % 16].value);
  }
};

static Cpu cpu;
static AppleMMU *mmu;
static AppleDisplay *disp;
static LoggingSSC *card;
static Recorder *rec;
static int failures = 0;
static const char *slotName;

static void fail(const char *what, const char *fmt, ...)
{
  failures++;
  printf("  FAIL (%s): %s: ", slotName, what);
  va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
  printf("\n");
}

static uint8_t reg(uint8_t r) { return mmu->read(0xC080 + (g_slotSSC << 4) + r); }
static void setReg(uint8_t r, uint8_t v) { mmu->write(0xC080 + (g_slotSSC << 4) + r, v); }

static void expectReg(const char *what, uint8_t r, uint8_t want)
{
  uint8_t got = reg(r);
  if (got != want) fail(what, "$C0%X%X is $%02X, expected $%02X", 8 + g_slotSSC, r, got, want);
}

static void expectSent(const char *what, const char *want, bool mask7 = false)
{
  size_t len = strlen(want);
  bool same = ((size_t)rec->n == len);
  for (size_t i = 0; same && i < len; i++)
    same = ((mask7 ? (rec->got[i] & 0x7F) : rec->got[i]) == (uint8_t)want[i]);
  if (!same) {
    char got[256] = ""; int p = 0;
    for (int i = 0; i < rec->n && p < 240; i++) p += snprintf(got + p, sizeof(got) - p, "%02X ", rec->got[i]);
    char exp[256] = ""; p = 0;
    for (size_t i = 0; i < len && p < 240; i++) p += snprintf(exp + p, sizeof(exp) - p, "%02X ", (uint8_t)want[i]);
    fail(what, "printer got [%s], expected [%s]", got, exp);
  }
  rec->clear();
}

static void placeCard(uint8_t slot)
{
  if (g_slotSSC) {
    mmu->setSlot(g_slotSSC, NULL);
    mmu->clearSlotRom(g_slotSSC);
  }
  g_slotSSC = slot;
  rec = new Recorder();
  card = new LoggingSSC(rec);
  mmu->setSlot(slot, card);

  mmu->Reset();
}

// ---------------------------------------------------------------------
// the hardware

// 1 start, 8 data, and 1 stop bit at 9600 baud, in //e cycles
#define CHAR9600 1063

static void hardwareSuite()
{
  card->Reset();
  cpu.cycles = 100000;

  // The reset state (with command 0, see SSC::acia_reset), and DCD and
  // DSR asserted (0)
  expectReg("status after a reset", 9, 0x10);
  expectReg("command after a reset", 0xA, 0x00);
  expectReg("control after a reset", 0xB, 0x00);

  // The ImageWriter switch settings with CTS asserted
  expectReg("SW1", 1, 0xEE);
  expectReg("SW2", 2, 0x78);

  // 9600 baud, 8 data bits, 1 stop bit; DTR on, no receive interrupt,
  // transmitter on without its interrupt
  setReg(0xB, 0x1E);
  setReg(0xA, 0x0B);
  expectReg("control reads back", 0xB, 0x1E);
  expectReg("command reads back", 0xA, 0x0B);

  // An idle transmitter takes a byte at once
  setReg(8, 'A');
  expectSent("first byte goes out at once", "A");
  expectReg("transmit register empty again", 9, 0x10);

  // The next one waits for the shift register
  setReg(8, 'B');
  expectReg("transmit register full", 9, 0x00);
  expectSent("second byte waits", "");
  cpu.cycles += CHAR9600 - 1;
  expectReg("still full a cycle early", 9, 0x00);
  cpu.cycles += 1;
  expectReg("empty after one character time", 9, 0x10);
  expectSent("second byte after one character time", "B");

  // 300 baud takes 32 times as long
  cpu.cycles += 100000;
  setReg(0xB, 0x16);
  setReg(8, 'C');
  setReg(8, 'D');
  cpu.cycles += 34015;
  expectReg("300 baud: still full", 9, 0x00);
  cpu.cycles += 1;
  expectReg("300 baud: empty after 34016 cycles", 9, 0x10);
  expectSent("300 baud bytes", "CD");
  setReg(0xB, 0x1E);

  cpu.cycles += 100000;
  setReg(0xA, 0x0F);
  setReg(8, 'E');
  cpu.cycles += 100000;
  expectReg("a break holds the byte", 9, 0x00);
  expectSent("a break sends nothing", "");
  setReg(0xA, 0x02);
  expectReg("RTS and DTR off still send", 9, 0x10);
  expectSent("held byte", "E");
  cpu.cycles += 100000;

  // The programmed reset clears command bits 4-0 and leaves 7-5. (The
  // data sheet's Figure 7 says 00010, but then the SSC's R command
  // couldn't make PR#n reinitialize, as the manual's Appendix B says it
  // does.)
  setReg(0xA, 0x6B);
  setReg(9, 0);
  expectReg("programmed reset", 0xA, 0x60);
  expectReg("programmed reset leaves control", 0xB, 0x1E);

  // Receiving, no faster than the baud rate
  cpu.cycles += 100000;
  rec->reply = "IW";
  expectReg("receiver off (DTR off) takes nothing", 9, 0x10);
  setReg(0xA, 0x0B);
  expectReg("receive register full", 9, 0x18);
  expectReg("first byte", 8, 'I');
  expectReg("receive register empty", 9, 0x10);
  cpu.cycles += CHAR9600 - 1;
  expectReg("next byte not before a character time", 9, 0x10);
  cpu.cycles += 1;
  expectReg("next byte after a character time", 9, 0x18);
  expectReg("second byte", 8, 'W');

  // The printer's DTR is our DSR
  rec->isReady = false;
  expectReg("DSR off when the printer isn't ready", 9, 0x50);
  rec->isReady = true;
  expectReg("DSR on when it is", 9, 0x10);

  // Ctrl-Reset reaches the 6551
  card->busReset();
  expectReg("command after Ctrl-Reset", 0xA, 0x00);
  expectReg("control after Ctrl-Reset", 0xB, 0x00);
  rec->clear();

  setReg(0xB, 0x16);
  setReg(0xA, 0x0B);
  setReg(8, 'F');
  setReg(8, 'G');
  expectSent("300 baud before the reset", "F");
  card->Reset();
  cpu.cycles = 6;
  setReg(0xB, 0x1E);
  setReg(0xA, 0x0B);
  setReg(8, 'H');
  expectSent("first byte after a reset goes out at once", "H");

  setReg(8, 'I');
  cpu.cycles = 1000000;
  reg(9);
  expectSent("queued byte", "I");
  setReg(8, 'J');
  cpu.cycles = 6;
  setReg(8, 'K');
  expectSent("bytes after the count moved back", "JK");
  rec->clear();
}

// ---------------------------------------------------------------------
// the ROM

static const uint16_t RET = 0x0300;

static bool runFrom(uint16_t pc, long limit)
{
  mmu->write(0x01FF, (RET - 1) >> 8);
  mmu->write(0x01FE, (RET - 1) & 0xFF);
  cpu.sp = 0xFD;
  cpu.pc = pc;
  for (long i = 0; i < limit; i++) {
    if (cpu.pc == RET) return true;
    cpu.step();
  }
  return false;
}

static void homeCursor()
{
  mmu->write(0x20, 0);       // WNDLFT
  mmu->write(0x21, 40);      // WNDWDTH
  mmu->write(0x22, 0);       // WNDTOP
  mmu->write(0x23, 24);      // WNDBTM
  mmu->write(0x24, 0);       // CH
  mmu->write(0x25, 0);       // CV
  mmu->write(0x28, 0x00);    // BASL
  mmu->write(0x29, 0x04);    // BASH
  mmu->write(0x32, 0xFF);    // INVFLG
}

static void cout(uint8_t ch)
{
  uint16_t csw = mmu->read(0x36) | (mmu->read(0x37) << 8);
  cpu.a = ch | 0x80; cpu.x = 0x11; cpu.y = 0x22; cpu.flags = F_I;
  card->next = 0;
  if (!runFrom(csw, 2000000)) {
    fail("output hook", "never returned for $%02X", ch);
    card->dump();
  } else if (getenv("SSC_TRACE")) {
    printf("  (%s) $%02X:\n", slotName, ch);
    card->dump();
    printf("    screen holes:");
    for (uint16_t h = 0x478; h < 0x800; h += 0x80)
      printf(" $%04X=$%02X", h + g_slotSSC, mmu->read(h + g_slotSSC));
    printf("\n");
  }
  if (cpu.x != 0x11 || cpu.y != 0x22)
    fail("output hook", "X=$%02X Y=$%02X after $%02X, expected $11/$22", cpu.x, cpu.y, ch);
}

// A Pascal 1.1 call: X is $Cn, Y is $n0, and the entry's offset is in
// the branch table (Table A-1)
static bool pascal(uint8_t tableAt, uint8_t a, const char *what)
{
  uint16_t base = 0xC000 + (g_slotSSC << 8);
  uint8_t off = mmu->read(base + tableAt);
  cpu.a = a; cpu.x = 0xC0 + g_slotSSC; cpu.y = g_slotSSC << 4; cpu.flags = F_I;
  card->next = 0;
  if (!runFrom(base + off, 2000000)) {
    fail(what, "never returned");
    card->dump();
    return false;
  }
  return true;
}

static void romSuite()
{
  uint16_t base = 0xC000 + (g_slotSSC << 8);
  card->Reset();
  rec->clear();

  // Table A-2
  static const struct { uint8_t at, want; } id[] = {
    { 0x05, 0x38 }, { 0x07, 0x18 }, { 0x0B, 0x01 }, { 0x0C, 0x31 } };
  for (size_t i = 0; i < sizeof(id) / sizeof(id[0]); i++) {
    uint8_t got = mmu->read(base + id[i].at);
    if (got != id[i].want)
      fail("ID bytes", "$%04X is $%02X, expected $%02X", base + id[i].at, got, id[i].want);
  }
  uint8_t internal[0x700];
  mmu->write(0xC007, 0);
  for (int i = 0; i < 0x700; i++) internal[i] = mmu->read(0xC800 + i);
  mmu->write(0xC006, 0);
  mmu->read(0xCFFF);
  mmu->read(base);
  bool differs = false;
  for (int i = 0; i < 0x700 && !differs; i++)
    differs = (mmu->read(0xC800 + i) != internal[i]);
  if (!differs) fail("$C800 ROM", "$C800-$CEFF is still the internal ROM");
  mmu->read(0xCFFF);

  // PR#n: CSW points at $Cn00. With 80 columns and the video off
  // (SW2-3 OFF, SW2-4 ON) and a line feed after each return (SW2-5 ON).
  homeCursor();
  // KSW is the keyboard (KEYIN), as on a running //e; $Cn00 looks at it
  // (Table A-9's notes)
  mmu->write(0x38, 0x1B);
  mmu->write(0x39, 0xFD);
  mmu->write(0x36, 0x00);
  mmu->write(0x37, 0xC0 + g_slotSSC);
  const char *hello = "HELLO\r";
  for (const char *p = hello; *p; p++) cout(*p);
  // The last byte can still be waiting behind the one being sent
  cpu.cycles += 100000;
  reg(9);
  expectSent("PR#n prints", "HELLO\r\n", true);

  // Control-I 4D changes the data format (8 data bits, 2 stop bits), and
  // Control-I R resets the card and unhooks it. The next PR#n has to
  // reinitialize from the switches (manual chapter 2 and Appendix B).
  uint8_t switchCtl = reg(0xB);
  const char *fmt4 = "\t4D\r";
  for (const char *p = fmt4; *p; p++) cout(*p);
  if (reg(0xB) == switchCtl)
    fail("4D", "the control register is still $%02X", switchCtl);
  const char *reset = "\tR\r";
  for (const char *p = reset; *p; p++) cout(*p);
  if (mmu->read(0x37) == 0xC0 + g_slotSSC)
    fail("R", "CSW still points at the card");
  homeCursor();
  mmu->write(0x36, 0x00);
  mmu->write(0x37, 0xC0 + g_slotSSC);
  cout('A');
  expectReg("R, then PR#n reloads the switches", 0xB, switchCtl);
  cpu.cycles += 100000;
  reg(9);
  rec->clear();

  // Pascal 1.1: init, write, and status
  card->Reset();
  if (pascal(0x0D, 0, "Pascal init") && cpu.x != 0)
    fail("Pascal init", "error code $%02X", cpu.x);
  rec->clear();
  if (pascal(0x0F, 'P', "Pascal write") && cpu.x != 0)
    fail("Pascal write", "error code $%02X", cpu.x);
  cpu.cycles += 100000;
  reg(9);
  expectSent("Pascal write", "P", true);
  if (pascal(0x10, 0, "Pascal status") && !(cpu.flags & F_C))
    fail("Pascal status", "not ready for output (carry clear)");
}

int main(int argc, char **argv)
{
  g_filemanager = new NixFileManager();
  g_speaker = new NullSpeaker();
  g_paddles = new NullPaddles();
  g_ui = new NullUI();
  g_display = new NullDisplay();
  g_printer = new NullPrinter();
  g_cpu = &cpu;

  disp = new AppleDisplay();
  mmu = new AppleMMU(disp);
  disp->SetMMU(mmu);
  cpu.SetMMU(mmu);
  mmu->Reset();

  printf("Super Serial Card\n");
  static const uint8_t slots[] = { 1, 2, 4, 7 };
  for (size_t i = 0; i < sizeof(slots); i++) {
    char name[16];
    snprintf(name, sizeof(name), "slot %d", slots[i]);
    slotName = name;
    printf(" %s\n", name);
    placeCard(slots[i]);
    hardwareSuite();
    romSuite();
  }

  if (failures) {
    printf("%d FAILURE%s\n", failures, failures == 1 ? "" : "S");
    return 1;
  }
  printf("all passed\n");
  return 0;
}
