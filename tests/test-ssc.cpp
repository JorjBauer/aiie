// The hardware half directly drives the card's registers and checks
// them against the manual (Table A-7) and the 6551 data sheet. The
// ROM half is based on what's in the manual: the ID bytes (Table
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
  // couldn't make PR#n reinitialize.)
  setReg(0xA, 0x6B);
  setReg(9, 0);
  expectReg("programmed reset", 0xA, 0x60);
  expectReg("programmed reset leaves control", 0xB, 0x1E);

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

static const char *keyq = NULL;

static bool runFrom(uint16_t pc, long limit)
{
  mmu->write(0x01FF, (RET - 1) >> 8);
  mmu->write(0x01FE, (RET - 1) & 0xFF);
  cpu.sp = 0xFD;
  cpu.pc = pc;
  for (long i = 0; i < limit; i++) {
    if (cpu.pc == RET) return true;
    if (keyq && *keyq && !mmu->keyboardStrobePending())
      mmu->injectKeypress(*keyq++);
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
  // The last byte can still be waiting behind one being sent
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

// ---------------------------------------------------------------------
// The rest of the ROM's documented behavior: the commands (manual
// chapters 2 and 3), the screen holes (Table A-6), the column and tab
// logic, P8A handshaking, XOFF, BASIC input, terminal mode, the keyboard
// prompt, the Pascal 1.0 entries (Table A-10), and the block moves.
// These only use the interface other software sees: entry points,
// screen holes, switches, and the 6551.

// The slot's screen holes (Table A-6), at hole + slot
enum { DELAYFLG = 0x478, HANDSHKE = 0x4F8, STATEFLG = 0x578, CMDBYTE = 0x5F8,
       STSBYTE = 0x678, CHNBYTE = 0x6F8, BUFBYTE = 0x778, MISCFLG = 0x7F8 };

static uint8_t hole(uint16_t h) { return mmu->read(h + g_slotSSC); }
static void setHole(uint16_t h, uint8_t v) { mmu->write(h + g_slotSSC, v); }

static void expectHole(const char *what, uint16_t h, uint8_t want)
{
  uint8_t got = hole(h);
  if (got != want) fail(what, "$%04X is $%02X, expected $%02X", h + g_slotSSC, got, want);
}

static void expectBits(const char *what, uint16_t h, uint8_t mask, uint8_t want)
{
  uint8_t got = hole(h);
  if ((got & mask) != want)
    fail(what, "$%04X is $%02X, expected $%02X in the bits $%02X", h + g_slotSSC, got, want, mask);
}

// A reset card with these switches, CSW on $Cn00 for PR#n, KSW on the
// keyboard, and a blank screen
static void setup(uint8_t sw1, uint8_t sw2)
{
  card->Reset();
  card->sw1 = sw1;
  card->sw2 = sw2;
  cpu.cycles += 100000;
  rec->clear();
  rec->reply = "";
  rec->isReady = true;
  for (uint16_t a = 0x400; a < 0x800; a++)
    if ((a & 0x7F) < 0x78) mmu->write(a, 0xA0);
  for (uint16_t h = 0x478; h < 0x800; h += 0x80) setHole(h, 0);
  homeCursor();
  mmu->write(0x38, 0x1B);
  mmu->write(0x39, 0xFD);
  mmu->write(0x36, 0x00);
  mmu->write(0x37, 0xC0 + g_slotSSC);
  keyq = NULL;
  mmu->read(0xC010);
}

static void say(const char *s) { while (*s) cout(*s++); }

// Let the last byte out of the 6551
static void drain()
{
  cpu.cycles += 100000;
  reg(9);
}

// A call through KSW. A is what's under the cursor, as RDKEY passes it.
static uint8_t cin(uint8_t under, const char *what)
{
  uint16_t ksw = mmu->read(0x38) | (mmu->read(0x39) << 8);
  cpu.a = under; cpu.x = 0x11; cpu.y = 0x22; cpu.flags = F_I;
  card->next = 0;
  if (!runFrom(ksw, 8000000)) {
    fail(what, "the input hook never returned");
    return 0;
  }
  if (cpu.x != 0x11 || cpu.y != 0x22)
    fail(what, "X=$%02X Y=$%02X after input, expected $11/$22", cpu.x, cpu.y);
  return cpu.a;
}

static void expectA(const char *what, uint8_t got, uint8_t want)
{
  if (got != want) fail(what, "A is $%02X, expected $%02X", got, want);
}

static void kswToCard() { mmu->write(0x38, 0x05); mmu->write(0x39, 0xC0 + g_slotSSC); }

// The default switches (printer mode, 9600 baud, 80 columns, LF after
// CR), and communications mode with the rest the same
#define SW1_PRINTER 0xEE
#define SW1_COMM    0xEC
#define SW1_P8A     0xEF
#define SW2_DEFAULT 0x78

static void initSuite()
{
  // BASIC, printer mode, 80 columns (Table A-6 and the init defaults)
  setup(SW1_PRINTER, SW2_DEFAULT);
  cout('A');
  expectHole("printer init MISCFLG", MISCFLG, 0x05);
  expectHole("printer init CMDBYTE", CMDBYTE, 0x09);
  expectHole("printer init PWDBYTE", CHNBYTE, 80);
  expectHole("printer init DELAYFLG", DELAYFLG, 0x00);
  expectBits("printer init STATEFLG", STATEFLG, 0xBF, 0x00);
  expectReg("printer init control", 0xB, 0x1E);
  expectReg("printer init command", 0xA, 0x0B);
  if (cpu.a != 0xC1) fail("A after output", "$%02X, expected $C1", cpu.a);
  drain();
  rec->clear();

  // 40 columns keeps the echo and stores the width as 41; SW2-2 ON is a
  // 256ms CR delay; SW2-5 OFF is no LF
  setup(SW1_PRINTER, 0x52);
  cout('A');
  expectHole("40 columns MISCFLG", MISCFLG, 0x84);
  expectHole("40 columns PWDBYTE", CHNBYTE, 41);
  expectHole("SW2-2 ON delay", DELAYFLG, 0x20);
  drain();

  // Communications mode: everything but Pascal, Ctrl-A, 7 data bits
  // with SW2-2 OFF, parity from SW2-3 and SW2-4
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  expectHole("comm init MISCFLG", MISCFLG, 0xEF);
  expectHole("comm init CMDBYTE", CMDBYTE, 0x01);
  expectReg("comm init control", 0xB, 0x3E);
  expectReg("comm init command", 0xA, 0x4B);
  drain();
  rec->clear();

  // P8 and P8A
  setup(0xED, SW2_DEFAULT);
  cout('A');
  expectBits("P8 init STATEFLG", STATEFLG, 0xBF, 0x80);
  drain();
  setup(SW1_P8A, SW2_DEFAULT);
  rec->reply = "\x01\x86";       // (init throws away the first byte)
  cout('A');
  expectBits("P8A init STATEFLG", STATEFLG, 0x1F, 0x03);
  drain();
  rec->clear();

  // Pascal init: just communications, keyboard, and Pascal, then masked
  // for printer mode
  setup(SW1_PRINTER, SW2_DEFAULT);
  if (pascal(0x0D, 0, "Pascal init") && cpu.x != 0)
    fail("Pascal init", "X is $%02X", cpu.x);
  expectHole("Pascal init MISCFLG", MISCFLG, 0x14);
  setup(SW1_COMM, SW2_DEFAULT);
  pascal(0x0D, 0, "Pascal init");
  expectHole("Pascal comm init MISCFLG", MISCFLG, 0x16);
}

static void commandSuite()
{
  setup(SW1_PRINTER, SW2_DEFAULT);
  cout('A');
  drain();
  rec->clear();

  say("\tL D\r");
  expectBits("L D", MISCFLG, 0x01, 0x00);
  say("X\r");
  drain();
  expectSent("no LF after L D", "X\r", true);
  say("\tL E\r");
  expectBits("L E", MISCFLG, 0x01, 0x01);
  say("\tKY\r");
  expectBits("K", MISCFLG, 0x01, 0x00);
  drain();
  expectSent("K needs no return", "Y\r", true);
  say("\tL E\r");

  say("\t6D\r");
  expectReg("6D", 0xB, 0xDE);
  say("\t3P\r");
  expectReg("3P", 0xA, 0x6B);
  say("\t6B\r");
  expectReg("6B", 0xB, 0xD6);
  say("\t0B\r");
  expectReg("0B reloads the switches", 0xB, 0xDE);
  say("\t0D\r\t0P\r");

  say("\t2F\r\t3L\r\t1C\r\t2T\r");
  expectHole("2F 3L 1C 2T", DELAYFLG, 0x9E);
  setHole(DELAYFLG, 0);

  say("\t\t");
  drain();
  expectSent("the command character twice", "\x89");

  // Z lasts until the next call at $Cn00
  say("\tZ\r");
  expectBits("Z", CMDBYTE, 0x80, 0x80);
  say("\tA");
  drain();
  expectSent("zapped", "\tA", true);
  mmu->write(0x36, 0x00);
  cout('Q');
  expectHole("a call at $Cn00 clears Z", CMDBYTE, 0x09);
  drain();
  expectSent("after Z", "Q", true);

  // change command character
  say("\t\x01");
  expectHole("new command character", CMDBYTE, 0x01);
  say("\x01L D\r");
  expectBits("L D with Ctrl-A", MISCFLG, 0x01, 0x00);
  say("\t");
  drain();
  expectSent("Ctrl-I isn't a command now", "\x89");
  say("\x01\t\x01L E\r");
  expectHole("Ctrl-I again", CMDBYTE, 0x09);

  // Errors: unknown, and communications-only in printer mode
  setHole(STSBYTE, 0);
  say("\tW\r");
  expectHole("unknown command", STSBYTE, 0x20);
  setHole(STSBYTE, 0);
  say("\tE E\r");
  expectHole("E in printer mode", STSBYTE, 0x20);
  setHole(STSBYTE, 0);

  say("\tXOFF ENABLE\r");
  expectBits("XOFF ENABLE", MISCFLG, 0x08, 0x08);
  say("\tX D\r\tM E\r");
  expectBits("X D, M E", MISCFLG, 0x28, 0x20);
  say("\tF D\r");
  expectBits("F D", MISCFLG, 0x04, 0x00);
  say("\tT E\r");
  expectBits("T E", MISCFLG, 0x40, 0x40);
  say("\tC\r");
  expectBits("C", STATEFLG, 0x80, 0x80);
  say("\t72N");
  expectHole("72N", CHNBYTE, 72);
  expectBits("72N turns off the echo and tabbing", MISCFLG, 0xC0, 0x00);
  say("\t30N");
  expectHole("30N is ignored", CHNBYTE, 72);
  say("\tI");
  expectHole("I", CHNBYTE, 40);
  expectBits("I turns on the echo", MISCFLG, 0x80, 0x80);
  drain();
  rec->clear();

  // Communications mode: B sends a break and resets the command;
  // C is printer-only
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  say("\x01" "B\r");
  expectReg("after a break", 0xA, 0x4B);
  say("\x01" "C\r");
  expectHole("C in communications mode", STSBYTE, 0x20);
  say("\x01" "E D\r");
  expectBits("E D", MISCFLG, 0x80, 0x00);
  say("\x01" "3S\r");
  expectBits("3S", STATEFLG, 0x38, 0x18);
  say("\x01" "0S\r");
  expectBits("0S", STATEFLG, 0x38, 0x00);
  drain();
  rec->clear();

  // 3S chains the echo to slot 3, the //e's 80-column firmware. Its
  // $C300 entry moves CSW to its own $C3xx entry, and the card keeps
  // that low byte in CHNBYTE for next time. The card's own hook and
  // $C800 space have to be reset afterward.
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  drain();
  rec->clear();
  say("\x01" "3S\r");
  say("QR");
  drain();
  expectSent("chained output still goes out", "QR", true);
  if (hole(CHNBYTE) == 0) fail("3S", "CHNBYTE wasn't updated from CSWL");
  if (mmu->read(0x37) != 0xC0 + g_slotSSC || mmu->read(0x36) != 0x07)
    fail("3S", "CSW is $%02X%02X afterward", mmu->read(0x37), mmu->read(0x36));
  if (mmu->read(0x07F8) != 0xC0 + g_slotSSC)
    fail("3S", "MSLOT is $%02X afterward", mmu->read(0x07F8));
  say("\x01" "0S\r");
  drain();
  rec->clear();
  // The 80-column firmware left the //e in 80 columns
  mmu->Reset();

  // Pascal can't use I, so writes return an error
  setup(SW1_PRINTER, SW2_DEFAULT);
  pascal(0x0D, 0, "Pascal init");
  pascal(0x0F, '\t', "Pascal write");
  if (pascal(0x0F, 'I', "Pascal write") && cpu.x != 0x20)
    fail("I under Pascal", "X is $%02X, expected $20", cpu.x);
  pascal(0x0F, '\r', "Pascal write");
  if (pascal(0x0F, '\t', "Pascal write") && cpu.x != 0)
    fail("Pascal write", "X is $%02X after an error", cpu.x);
  pascal(0x0F, 'L', "Pascal write");
  pascal(0x0F, ' ', "Pascal write");
  pascal(0x0F, 'E', "Pascal write");
  pascal(0x0F, '\r', "Pascal write");
  expectBits("L E under Pascal", MISCFLG, 0x01, 0x01);
  drain();
  rec->clear();
}

static void columnSuite()
{
  // 80 columns, the echo off: CH stays at 0, and Applesoft's comma (CH
  // 16) means the next tab stop after the printer's column
  setup(SW1_PRINTER, SW2_DEFAULT);
  say("AB");
  if (mmu->read(0x24) != 0) fail("CH after AB", "%d, expected 0", mmu->read(0x24));
  mmu->write(0x24, 16);
  say("C");
  drain();
  expectSent("comma", "AB              C", true);
  expectHole("COLBYTE", BUFBYTE, 17);

  // Tabbing: CH follows the column, and HTAB back uses backspaces
  say("\tT E\r");
  mmu->write(0x24, 20);
  say("X");
  if (mmu->read(0x24) != 21) fail("CH with tabbing", "%d, expected 21", mmu->read(0x24));
  mmu->write(0x24, 15);
  say("Y");
  drain();
  expectSent("HTAB", "   X\x08\x08\x08\x08\x08\x08Y", true);
  say("\tT D\r");

  // Within 8 columns of the width, CH is 40 minus the columns left
  setHole(BUFBYTE, 74);
  mmu->write(0x24, 0);
  say("Z");
  if (mmu->read(0x24) != 35) fail("CH near the end", "%d, expected 35", mmu->read(0x24));
  say("\r");
  drain();
  rec->clear();

  // C: a return at the width
  say("\t40N\tC\r");
  for (int i = 0; i < 45; i++) cout('X');
  drain();
  expectSent("a return at the width",
             "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX\r\nXXXXX", true);
  expectHole("the column after", BUFBYTE, 5);
}

static void p8aSuite()
{
  // ETX before the first character and each 154 after
  setup(SW1_P8A, SW2_DEFAULT);
  rec->reply = "\x01\x86\x86\x86";
  for (int i = 0; i < 309; i++) cout('A' + (i % 26));
  drain();
  if (rec->n != 312) {
    fail("P8A", "%d bytes sent, expected 312", rec->n);
  } else {
    static const int at[] = { 0, 155, 310 };
    for (int i = 0; i < 3; i++)
      if (rec->got[at[i]] != 0x83)
        fail("P8A", "byte %d is $%02X, expected ETX ($83)", at[i], rec->got[at[i]]);
    if (rec->got[1] != 0xC1 || rec->got[154] != 0xC1 + (153 % 26) || rec->got[311] != 0xC1 + (308 % 26))
      fail("P8A", "the characters are out of place");
  }
  rec->clear();

  // Anything but ACK gets another ETX
  setup(SW1_P8A, SW2_DEFAULT);
  rec->reply = "\x01Z\x86";
  cout('A');
  drain();
  expectSent("P8A, not ACK", "\x83\x83\xC1");

  // No commands in P8A
  rec->clear();
  cout('\t');
  drain();
  expectSent("no commands in P8A", "\x89");
}

static void xoffSuite()
{
  // Printer mode: XOFF waits for XON, and anything else is dropped
  setup(SW1_PRINTER, SW2_DEFAULT);
  say("\tX E\r");
  rec->reply = "\x13\x11";
  say("AB");
  drain();
  expectSent("XOFF, XON", "AB", true);
  if (*rec->reply) fail("XOFF", "the XON wasn't read");
  rec->reply = "Q";
  say("C");
  cpu.cycles += 2000;
  say("D");
  drain();
  expectSent("printer XOFF check", "CD", true);
  if (*rec->reply) fail("XOFF", "the Q wasn't read");

  // Communications mode: anything else waits for the next input call
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  rec->reply = "Q";
  cpu.cycles += 2000;
  cout('B');
  expectHole("comm XOFF check keeps it", BUFBYTE, 0xD1);
  kswToCard();
  expectA("the kept character", cin(0xA0, "comm input"), 0xD1);
  expectBits("then it's taken", BUFBYTE, 0x80, 0x00);
  drain();
  rec->clear();
}

static void inputSuite()
{
  // IN#n: KSW on $Cn00 moves to $Cn05
  setup(SW1_PRINTER, SW2_DEFAULT);
  mmu->write(0x36, 0xF0);
  mmu->write(0x37, 0xFD);
  mmu->write(0x38, 0x00);
  mmu->write(0x39, 0xC0 + g_slotSSC);
  rec->reply = "\x01H";
  expectA("IN#n", cin(0xA0, "IN#n"), 0xC8);
  if (mmu->read(0x38) != 0x05) fail("IN#n", "KSWL is $%02X, expected $05", mmu->read(0x38));
  if (mmu->read(0x400) != 0xA0) fail("IN#n", "the cursor wasn't put back");

  // M E drops received line feeds
  mmu->write(0x36, 0x07);
  mmu->write(0x37, 0xC0 + g_slotSSC);
  say("\tM E\r");
  cpu.cycles += 2000;
  rec->reply = "\nJ";
  expectA("M E", cin(0xA0, "M E"), 0xCA);

  // Right arrow handling
  keyq = "\x15";
  expectA("right arrow", cin(0xC7, "right arrow"), 0xC7);
  setHole(DELAYFLG, 0x80);
  keyq = "\x15";
  expectA("right arrow, option 2", cin(0x07, "right arrow"), 0xE7);
  setHole(DELAYFLG, 0xC0);
  keyq = "\x15";
  expectA("right arrow, option 3", cin(0x07, "right arrow"), 0xC7);

  // Lowercase key with translate option
  setHole(DELAYFLG, 0x40);
  keyq = "g";
  expectA("lowercase", cin(0xA0, "lowercase"), 0xE7);
  expectBits("lowercase noted", STATEFLG, 0x40, 0x40);
  cout('G');
  drain();
  expectSent("the lowercase fix", "\xE7");
  if (mmu->read(0x211) != 0xE7) fail("the lowercase fix", "$0211 is $%02X", mmu->read(0x211));
  setHole(DELAYFLG, 0);
  keyq = NULL;

  // The keyboard command prompt
  setup(SW1_PRINTER, SW2_DEFAULT);
  cout('A');
  drain();
  rec->clear();
  kswToCard();
  keyq = "\tL D\r";
  expectA("the prompt returns a return", cin(0xA0, "prompt"), 0x8D);
  expectBits("L D at the prompt", MISCFLG, 0x01, 0x00);
  static const char *p = "APPLE SSC:";
  bool same = true;
  for (int i = 0; p[i]; i++) same = same && mmu->read(0x480 + i) == (p[i] | 0x80);
  if (!same) fail("the prompt", "APPLE SSC: isn't on the second line");
  keyq = NULL;
  expectSent("nothing sent at the prompt", "");

  // Terminal mode from Ctrl-T. Out with Ctrl-R
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  drain();
  kswToCard();
  cpu.cycles += 2000;
  rec->reply = "\x94HI\x92";
  expectA("terminal mode returns a return", cin(0xA0, "terminal mode"), 0x8D);
  if (mmu->read(0x401) != 0xC8 || mmu->read(0x402) != 0xC9)
    fail("terminal mode", "the screen has $%02X $%02X, expected H I",
         mmu->read(0x401), mmu->read(0x402));
  expectBits("terminal mode is off", STATEFLG, 0x80, 0x00);
  drain();
  rec->clear();
}

static void pascalSuite()
{
  uint16_t base = 0xC000 + (g_slotSSC << 8);

  // Pascal 1.1 read and status
  setup(SW1_PRINTER, SW2_DEFAULT);
  pascal(0x0D, 0, "Pascal init");
  rec->reply = "qR";
  if (pascal(0x0E, 0, "Pascal read")) {
    expectA("Pascal read", cpu.a, 'q');
    if (cpu.x != 0) fail("Pascal read", "X is $%02X", cpu.x);
  }
  cpu.cycles += 2000;
  if (pascal(0x10, 1, "Pascal status") && !(cpu.flags & F_C))
    fail("Pascal status", "no input ready (carry clear)");
  pascal(0x0E, 0, "Pascal read");
  expectA("Pascal read", cpu.a, 'R');

  // Pascal 1.0, called at $C800 with the card's $C800 space selected
  setup(SW1_PRINTER, SW2_DEFAULT);
  mmu->read(0xCFFF);
  mmu->read(base);
  cpu.a = 0; cpu.x = 0xC0 + g_slotSSC; cpu.y = g_slotSSC << 4; cpu.flags = F_I;
  if (!runFrom(0xC800, 2000000)) fail("Pascal 1.0 init", "never returned");
  else if (cpu.x != 0xC0 + g_slotSSC || cpu.y != (g_slotSSC << 4))
    fail("Pascal 1.0 init", "X=$%02X Y=$%02X", cpu.x, cpu.y);
  expectHole("Pascal 1.0 init MISCFLG", MISCFLG, 0x14);

  cpu.a = 'W'; cpu.x = 0xC0 + g_slotSSC; cpu.y = g_slotSSC << 4; cpu.flags = F_I;
  if (!runFrom(0xC9AA, 2000000)) fail("Pascal 1.0 write", "never returned");
  else if (cpu.x != 0 || cpu.y != 0xC0 + g_slotSSC)
    fail("Pascal 1.0 write", "X=$%02X Y=$%02X", cpu.x, cpu.y);
  drain();
  expectSent("Pascal 1.0 write", "W");

  rec->reply = "r";
  cpu.cycles += 2000;
  cpu.a = 0; cpu.x = 0xC0 + g_slotSSC; cpu.y = g_slotSSC << 4; cpu.flags = F_I;
  if (!runFrom(0xC84D, 2000000)) fail("Pascal 1.0 read", "never returned");
  else {
    expectA("Pascal 1.0 read", cpu.a, 'r');
    if (cpu.x != 0xC0 + g_slotSSC) fail("Pascal 1.0 read", "X is $%02X", cpu.x);
    expectHole("Pascal 1.0 read", STSBYTE, 'r');
  }

  // Block moves with MSLOT set: A1 to A2
  static const uint8_t data[] = { 0x01, 0x82, 0x0D, 0xC4 };
  for (int i = 0; i < 4; i++) mmu->write(0x800 + i, data[i]);
  mmu->write(0x07F8, 0xC0 + g_slotSSC);
  mmu->write(0x3C, 0x00); mmu->write(0x3D, 0x08);
  mmu->write(0x3E, 0x03); mmu->write(0x3F, 0x08);
  mmu->read(0xCFFF);
  mmu->read(base);
  if (!runFrom(0xC941, 2000000)) fail("block send", "never returned");
  drain();
  expectSent("block send", "\x01\x82\x0D\xC4");

  rec->reply = "abc";
  cpu.cycles += 2000;
  mmu->write(0x3C, 0x00); mmu->write(0x3D, 0x09);
  mmu->write(0x3E, 0x02); mmu->write(0x3F, 0x09);
  mmu->read(0xCFFF);
  mmu->read(base);
  if (!runFrom(0xC93D, 2000000)) fail("block receive", "never returned");
  else if (mmu->read(0x900) != 'a' || mmu->read(0x901) != 'b' || mmu->read(0x902) != 'c')
    fail("block receive", "got $%02X $%02X $%02X", mmu->read(0x900), mmu->read(0x901), mmu->read(0x902));
  mmu->read(0xCFFF);
}

static long timed(uint8_t ch)
{
  int64_t c0 = cpu.cycles;
  cout(ch);
  return (long)(cpu.cycles - c0);
}

static void expectAbout(const char *what, long got, long want)
{
  if (got < want * 9 / 10 || got > want * 11 / 10)
    fail(what, "%ld cycles, expected about %ld", got, want);
}

static void moreSuite()
{
  setup(SW1_PRINTER, SW2_DEFAULT);
  cout('A');
  cout('\r');
  if (cpu.a != 0x8A) fail("A after a return", "$%02X, expected $8A", cpu.a);
  drain();
  rec->clear();

  // Delays: 32ms is about 32,650 cycles, 256ms about 261,000
  cpu.cycles += 2000;
  long base = timed('\r');
  drain();
  setHole(DELAYFLG, 0x10);
  cpu.cycles += 2000;
  expectAbout("1C", timed('\r') - base, 32650);
  drain();
  setHole(DELAYFLG, 0x20);
  cpu.cycles += 2000;
  expectAbout("2C", timed('\r') - base, 261000);
  drain();
  setHole(DELAYFLG, 0x04);
  cpu.cycles += 2000;
  expectAbout("1L", timed('\r') - base, 32650);
  drain();
  setHole(DELAYFLG, 0x01);
  cpu.cycles += 2000;
  long ff0 = timed('A');
  drain();
  cpu.cycles += 2000;
  expectAbout("1F", timed('\x0C') - ff0, 32650);
  drain();
  setHole(DELAYFLG, 0);
  rec->clear();

  // CH near the right edge: 9 columns left, 8, and past the width
  setHole(BUFBYTE, 70);
  mmu->write(0x24, 0);
  cout('Z');
  if (mmu->read(0x24) != 0) fail("CH, 9 left", "%d, expected 0", mmu->read(0x24));
  cout('Z');
  if (mmu->read(0x24) != 32) fail("CH, 8 left", "%d, expected 32", mmu->read(0x24));
  setHole(BUFBYTE, 85);
  mmu->write(0x24, 0);
  cout('Z');
  if (mmu->read(0x24) != 0) fail("CH past the width", "%d, expected 0", mmu->read(0x24));
  cout('\r');
  drain();
  rec->clear();

  // The prompt's left arrow restarts prompt
  kswToCard();
  setHole(STSBYTE, 0);
  keyq = "\t7\x08L D\r";
  expectA("prompt with a left arrow", cin(0xA0, "prompt"), 0x8D);
  expectBits("L D after a left arrow", MISCFLG, 0x01, 0x00);
  expectHole("no error after a left arrow", STSBYTE, 0);
  keyq = NULL;
  drain();
  expectSent("nothing sent from the prompt", "");

  // The translate option on the echo (40 columns, so the echo is on).
  // Under option 3, A to Z show as inverse and everything else normal.
  static const uint8_t in[] = { 0xE1, 0xC1, 0xE0, 0xC0, 0xFF, 0xDA, 0xDB, 0xDF, 0xFA, 0xFB };
  static const uint8_t want[4][10] = {
    { 0xC1, 0xC1, 0xC0, 0xC0, 0xDF, 0xDA, 0xDB, 0xDF, 0xDA, 0xDB },
    { 0xE1, 0xC1, 0xE0, 0xC0, 0xFF, 0xDA, 0xDB, 0xDF, 0xFA, 0xFB },
    { 0x01, 0xC1, 0x00, 0xC0, 0x1F, 0xDA, 0xDB, 0xDF, 0x1A, 0x1B },
    { 0xC1, 0x01, 0xC0, 0xC0, 0xDF, 0x1A, 0xDB, 0xDF, 0xDA, 0xDB } };
  for (int opt = 0; opt < 4; opt++) {
    setup(SW1_PRINTER, 0x70);
    cout(' ');
    setHole(DELAYFLG, opt << 6);
    homeCursor();
    for (int i = 0; i < 10; i++) cout(in[i] & 0x7F);
    for (int i = 0; i < 10; i++)
      if (mmu->read(0x400 + i) != want[opt][i])
        fail("translate", "option %d: $%02X shows as $%02X, expected $%02X",
             opt, in[i], mmu->read(0x400 + i), want[opt][i]);
    drain();
  }
  rec->clear();

  // Terminal mode keys with special characters on: ESC goes to
  // lowercase, then escape, where 3 is [
  setup(SW1_COMM, SW2_DEFAULT);
  cout('A');
  say("\x01" "S E\r");
  drain();
  rec->clear();
  keyq = "A\x1B" "B\x1B" "3C\x1B" "D\x1B\x1B" "E\x01Q\r";
  say("\x01T");
  cout('\r');
  if (cpu.a != 0x8D) fail("terminal mode output call", "A is $%02X, expected $8D", cpu.a);
  keyq = NULL;
  drain();
  expectSent("terminal mode keys", "\xC1\xE2\xDB\xE3\xC4\xC5");
  expectBits("terminal mode is off", STATEFLG, 0x80, 0x00);

  // The break: Apple's is 233ms (238,146 cycles), and mine is 224ms,
  // so this only checks that it's roughly correct?
  cpu.cycles += 2000;
  int64_t c0 = cpu.cycles;
  say("\x01" "B\r");
  long brk = (long)(cpu.cycles - c0);
  if (brk < 220000 || brk > 260000) fail("the break", "%ld cycles", brk);
  drain();
  rec->clear();

  // P8A with the CR delay bits set: the ETX comes before the LF that
  // follows the return
  setup(SW1_P8A, SW2_DEFAULT);
  rec->reply = "\x01\x86\x86";
  cout('A');
  setHole(DELAYFLG, 0x10);
  cpu.cycles += 2000;
  cout('\r');
  cout('B');
  drain();
  expectSent("P8A after a return", "\x83\xC1\x8D\x83\x8A\xC2");

  // Pascal read after XOFF checking kept a character: it reads the
  // 6551, not the kept character
  setup(SW1_COMM, SW2_DEFAULT);
  pascal(0x0D, 0, "Pascal init");
  const char *xe = "\x01X E\r";
  for (const char *p = xe; *p; p++) pascal(0x0F, *p, "Pascal write");
  rec->reply = "QZ";
  cpu.cycles += 2000;
  pascal(0x0F, 'B', "Pascal write");
  expectHole("kept by XOFF checking", BUFBYTE, 0xD1);
  cpu.cycles += 2000;
  pascal(0x0E, 0, "Pascal read");
  expectA("Pascal read after XOFF checking", cpu.a, 'Z');
  drain();
  rec->clear();
}

static void romBehaviorSuite()
{
  initSuite();
  commandSuite();
  columnSuite();
  p8aSuite();
  xoffSuite();
  inputSuite();
  pascalSuite();
  moreSuite();
  card->sw1 = SW1_PRINTER;
  card->sw2 = SW2_DEFAULT;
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
    romBehaviorSuite();
  }

  if (failures) {
    printf("%d FAILURE%s\n", failures, failures == 1 ? "" : "S");
    return 1;
  }
  printf("all passed\n");
  return 0;
}
