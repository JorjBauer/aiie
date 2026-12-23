#ifndef __GSMMU_H
#define __GSMMU_H

#include <stdint.h>

#include "cpu816.h"
#include "mmu.h"
#include "adb.h"
#include "iwm.h"
#include "gsrtc.h"
#include "doc5503.h"
#include "scc8530.h"

// The IIgs memory map: fast RAM in banks $00 to $0F (ROM 3 has 1MB on
// the board), the Mega II's slow RAM in $E0 and $E1, and the ROM in
// $FC to $FF. Banks $00/$01 and $E0/$E1 also carry the //e: the I/O
// page, the internal slot ROMs, the language card, and the aux-memory
// switches.
//
// This is a first cut, so the ROM can run headless and we can see
// what hardware needs to be written next. Anything at $C0xx we don't
// handle yet goes to unhandledIO, so the harness can report it.
//
// FIXME: minimal implementation; slot cards get just their I/O and
// $Cn00 ROM page (no $C800 space) and can't interrupt. The ADB
// microcontroller answers only what the ROM requires, plus the
// keyboard and mouse.

// SHADOW ($C035): a set bit turns that shadowing off
#define SHAD_TXTPG1   0x01   // text page 1, banks $00 and $01
#define SHAD_HIRESPG1 0x02   // hi-res page 1, banks $00 and $01
#define SHAD_HIRESPG2 0x04   // hi-res page 2, banks $00 and $01
#define SHAD_SHR      0x08   // super hi-res, bank $01 $2000-$9FFF
#define SHAD_AUXHIRES 0x10   // the hi-res pages in bank $01
#define SHAD_TXTPG2   0x20   // text page 2 (ROM 3 only)
#define SHAD_IOLC     0x40   // I/O and language card in banks $00/$01

// CYAREG ($C036)
#define CYA_FAST      0x80   // 2.8MHz when set, 1MHz when clear

// INTEN ($C041) and INTFLAG ($C046), Firmware Reference pp. 286-288.
// Bits 0-2 of each are the Mega II's mouse, which nothing on a
// IIgs is wired to (its mouse is on the ADB), so we leave them 0.
#define INT_QSEC      0x10   // the quarter-second interrupt
#define INT_VBL       0x08   // the VBL interrupt
#define INTFLAG_AN3   0x20   // INTFLAG: annunciator 3
#define INTFLAG_IRQ   0x01   // INTFLAG: the IRQ line is asserted

// VGCINT ($C023), Hardware Reference p. 60, Table 4-1
#define VGC_INT       0x80   // a status bit and its enable are both set
#define VGC_SECOND    0x40   // one-second status
#define VGC_SCAN      0x20   // scan-line status
#define VGC_SECONDEN  0x04   // one-second enable
#define VGC_SCANEN    0x02   // scan-line enable

// What's holding the IRQ line, from irqSources()
#define GSIRQ_VBL     0x01
#define GSIRQ_QSEC    0x02
#define GSIRQ_SCAN    0x04
#define GSIRQ_SECOND  0x08
#define GSIRQ_ADBKEY  0x10
#define GSIRQ_ADBDATA 0x20
#define GSIRQ_ADBMOUSE 0x40
#define GSIRQ_DOC     0x80

// The source we use on the 65816's IRQ line
#define IRQ816SRC_GS  0x0002

class Slot;

class GSMMU : public Bus816 {
 public:
  GSMMU();
  virtual ~GSMMU();

  // A 256K ROM 3 image, banks $FC to $FF in that order. Returns false
  // for any other size.
  bool loadROM(const uint8_t *data, uint32_t len);

  // The machine's RESET line: the //e switches and the IIgs registers go
  // back to their power-on values. RAM is left alone.
  void Reset();

  // At cold start the RAM and DOCs need to lose their contents; every card
  // gets a power-on reset; and then we hit the RESET line itself. (Battery
  // RAM keeps its contents.)
  void coldStart();

  virtual uint8_t read(uint32_t addr, uint8_t kind);
  virtual void write(uint32_t addr, uint8_t val, uint8_t kind);

  // The 65816 whose IRQ line we drive
  void setCpu(Cpu816 *c) { cpu = c; }

  // Moves the clock forward with no bus cycles, while the 65816 is
  // stopped (STP) or waiting (WAI), up to the next line or to limit,
  // whichever is first. The interrupts that come due on the way are
  // raised, so a WAI wakes.
  void idle(int64_t limit);

  // For saved states: the memory and built-in IIgs peripherals. Not
  // the cards - so the front end plugs in the same ones we had before
  // a load, and loads the 65816 first. The game port isn't either,
  // since it's whatever the user is holding now. If a load fails
  // partway, then the machine is a mix of the two and needs a cold
  // start...
  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  // Every source holding the IRQ line now, as GSIRQ_ bits
  uint8_t irqSources();

  // Reads RAM or ROM by bank with no side effects, for the harness and
  // (later) the debugger. The I/O page reads as 0.
  uint8_t peek(uint32_t addr);

  // Plugs a card into slot n (1-7), copying its ROM in, or takes the
  // card out with NULL. The card is used when $C02D selects it (Hardware
  // Reference p. 183, Table 8-2); ROM 3 selects slot 7's by default.
  void insertCard(uint8_t n, Slot *card);

  // Memory as the CPU sees bank $00, for a card that copies blocks
  // itself. Neither one takes any time on the clock.
  uint8_t dmaRead(uint16_t a);
  void dmaWrite(uint16_t a, uint8_t v);

  // All unhandled $C0xx access: the register, whether it's a write,
  // and the value written.
  void (*unhandledIO)(uint8_t reg, bool isWrite, uint8_t val);

  // The 14.31818MHz master clock. A fast cycle is 5 ticks, a slow one
  // (the Mega II's 1.023MHz) is 14.
  //
  // FIXME: a slow cycle should also wait to line up with the Mega II's
  // clock, and fast RAM needs its refresh cycles. Neither is here yet.
  int64_t ticks;
  int64_t megaCycles() { return ticks / 14; }

  // The tick $C070 last reset the paddle timers at
  int64_t paddleStart;

  // The address of the last opcode fetch, i.e. the instruction running
  uint32_t lastOpcode;

  // The game I/O port (Hardware Reference pp. 165-168). A paddle is
  // 0-255 (or NO_PADDLE with nothing connected) and buttons are
  // switches 0-3. Does not reset on system reset.
  static const int16_t NO_PADDLE = -1;
  int16_t paddle[4];
  bool button[4];

  ADB adb;            // the keyboard, and $C026 and $C027
  IWM iwm;            // $C0E0-$C0EF
  GSRTC rtc;          // the clock chip, $C033 and $C034
  SCC8530 scc;        // the serial ports, $C038-$C03B

 public:
  // Memory
  uint8_t *fastRam;   // banks $00-$0F
  uint8_t *slowRam;   // banks $E0-$E1
  uint8_t *rom;       // banks $FC-$FF

  // The //e's switches (the Mega II's)
  bool store80, ramrd, ramwrt, intcxrom, altzp, slotc3rom;
  bool col80, altchar, text, mixed, page2, hires, dhires;

  // The language card
  bool lcRam;         // reads come from RAM, not ROM
  bool lcBank2;       // $D000-$DFFF is bank 2
  bool lcWrite;       // writes go to RAM
  bool lcPreWrite;    // one odd read so far (UTA2E p. 5-23)

  // The IIgs's own registers
  uint8_t shadow;     // $C035
  uint8_t cyareg;     // $C036
  uint8_t motorsOn;   // the Disk II motor-on addresses seen, slots 4-7 in bits 0-3
  uint8_t newvideo;   // $C029
  uint8_t textcol;    // $C022
  uint8_t border;     // $C034, low nibble
  uint8_t slotromsel; // $C02D
  uint8_t langsel;    // $C02B
  uint8_t inten;      // $C041
  uint8_t intflag;    // $C046: just INT_VBL and INT_QSEC are kept here
  uint8_t diskreg;    // $C031
  uint8_t vgcint;     // $C023
  uint8_t monochrome; // $C021

  // The sound GLU and the DOC's 64K of sound RAM
  uint8_t soundctl;
  uint16_t soundaddr;
  uint8_t sounddata;  // a read returns the last byte latched
  DOC5503 doc;

  // The cards in slots 1-7 (cards[0] is unused), and their ROM pages
  Slot *cards[8];
  uint8_t cardRom[8][256];

 protected:
  bool slowAccess(uint8_t bank, uint16_t a);
  bool slowSystem();
  void motorDetect(uint8_t reg);
  void tick(bool slow);

  uint8_t *ramFor(uint8_t bank, uint16_t a, bool isWrite);
  uint8_t *lcRamFor(uint8_t bank, uint16_t a);
  void shadowWrite(uint8_t physBank, uint16_t a, uint8_t v);

  bool cardHasIO(uint8_t n);

  // The timed interrupts, run once per video line
  void runEvents();
  void updateIrq();
  uint8_t readVgcint();

  Cpu816 *cpu;
  int64_t nextEvent;    // ticks when the next line starts
  int64_t line;         // lines since power-on
  int64_t nextSecond;   // ticks when the clock chip's next 1Hz tick is
  uint8_t vblCount;     // VBLs, for the quarter-second interrupt

  uint8_t ioRead(uint8_t reg);
  bool paddleTiming(uint8_t n);
  void ioWrite(uint8_t reg, uint8_t v);
  void lcSwitch(uint8_t reg, bool isWrite);
  uint8_t stateReg();
  uint8_t soundRead();
  void soundWrite(uint8_t v);

  uint16_t vertCount();
  bool inVBL();
};

// HD32 moves blocks through an MMU (the //e's interface). This gives it
// the IIgs's bank $00.
class GSSlotBus : public MMU {
 public:
  GSSlotBus(GSMMU *m) { gs = m; }
  virtual void Reset() {}
  virtual uint8_t read(uint16_t mem) { return gs->dmaRead(mem); }
  virtual void write(uint16_t mem, uint8_t val) { gs->dmaWrite(mem, val); }
  virtual uint8_t readDirect(uint16_t address, uint8_t fromPage) {
    return gs->dmaRead(address);
  }
  virtual bool Serialize(int8_t fd) { return true; }
  virtual bool Deserialize(int8_t fd) { return true; }

 protected:
  GSMMU *gs;
};

#endif
