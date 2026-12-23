#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gsmmu.h"
#include "globals.h"
#include "physicalspeaker.h"
#include "slot.h"
#include "gsalloc.h"
#include "serialize.h"

#define GSMMUMAGIC 0x65

// bank selector offsets
#define ROM_BANK_FF 0x30000   // bank $FF's offset in rom[]
#define BANK1       0x10000   // bank $01 in fastRam[], $E1 in slowRam[]

GSMMU::GSMMU()
{
  fastRam = (uint8_t *)gsCalloc(16, 0x10000);
  slowRam = (uint8_t *)gsCalloc(2, 0x10000);
  rom = (uint8_t *)gsCalloc(4, 0x10000);
  unhandledIO = NULL;
  memset(cards, 0, sizeof(cards));
  memset(cardRom, 0xFF, sizeof(cardRom));
  ticks = 0;
  lastOpcode = 0;
  cpu = NULL;
  line = 0;
  nextEvent = 65 * 14;
  nextSecond = 14318180;
  vblCount = 0;
  iwm.clock = &ticks;
  for (int i = 0; i < 4; i++) {
    paddle[i] = NO_PADDLE;
    button[i] = false;
  }
  paddleStart = 0;
  Reset();
}

GSMMU::~GSMMU()
{
  gsFree(fastRam);
  gsFree(slowRam);
  gsFree(rom);
}

bool GSMMU::loadROM(const uint8_t *data, uint32_t len)
{
  if (len != 4 * 0x10000)
    return false;
  memcpy(rom, data, len);
  return true;
}

void GSMMU::Reset()
{
  store80 = ramrd = ramwrt = intcxrom = altzp = slotc3rom = false;
  col80 = altchar = mixed = page2 = hires = dhires = false;
  text = true;

  // As on the //e: ROM reads, RAM writes, bank 2
  lcRam = false;
  lcBank2 = true;
  lcWrite = true;
  lcPreWrite = false;

  shadow = 0;
  cyareg = CYA_FAST;
  motorsOn = 0;
  newvideo = 0;
  textcol = 0xF0;
  border = 0;
  slotromsel = 0;
  langsel = 0;
  inten = 0;
  intflag = 0;
  diskreg = 0;
  vgcint = 0;
  monochrome = 0;

  soundctl = 0;
  soundaddr = 0;
  sounddata = 0;
  doc.Reset();

  adb.Reset();
  rtc.Reset();
  iwm.Reset();
  iwm.setDiskReg(diskreg);
  for (uint8_t n = 1; n < 8; n++)
    if (cards[n]) cards[n]->busReset();
  updateIrq();
}

void GSMMU::coldStart()
{
  memset(fastRam, 0, 16 * 0x10000);
  memset(slowRam, 0, 2 * 0x10000);
  memset(doc.ram, 0, 0x10000);
  for (uint8_t n = 1; n < 8; n++)
    if (cards[n]) cards[n]->Reset();
  scc.Reset();
  Reset();
}

void GSMMU::insertCard(uint8_t n, Slot *card)
{
  if (n < 1 || n > 7)
    return;
  cards[n] = card;
  memset(cardRom[n], 0xFF, 256);
  if (card && card->hasRom())
    card->loadROM(cardRom[n]);
}

// The card's I/O follows its ROM in slots 1, 2, 5, 6, and 7, and is
// always the card's in slots 3 and 4 (p. 183)
bool GSMMU::cardHasIO(uint8_t n)
{
  if (n == 3 || n == 4) return true;
  return slotromsel & (1 << n);
}

uint8_t GSMMU::dmaRead(uint16_t a)
{
  int64_t t = ticks;
  uint8_t v = read(a, B816_DATA);
  ticks = t;
  return v;
}

void GSMMU::dmaWrite(uint16_t a, uint8_t v)
{
  int64_t t = ticks;
  write(a, v, B816_DATA);
  ticks = t;
}

uint8_t GSMMU::peek(uint32_t addr)
{
  uint8_t bank = addr >> 16;
  if (bank <= 0x0F) return fastRam[addr];
  if (bank == 0xE0 || bank == 0xE1) return slowRam[addr & 0x1FFFF];
  if (bank >= 0xFC) return rom[addr - 0xFC0000];
  return 0xFF;
}

// ---- timing ----------------------------------------------------------------

// The CPU slows to the Mega II's 1MHz for slow RAM, for the I/O page,
// for everything when CYAREG's speed bit is off, and while a Disk II's
// motor is on in a slot whose motor detector is on (CYAREG bits 0-3)
bool GSMMU::slowAccess(uint8_t bank, uint16_t a)
{
  if (slowSystem()) return true;
  if (bank == 0xE0 || bank == 0xE1) return true;
  if (bank <= 0x01 && !(shadow & SHAD_IOLC) && a >= 0xC000 && a < 0xC100)
    return true;
  return false;
}

// The whole machine is at 1MHz, internal cycles and all
bool GSMMU::slowSystem()
{
  return !(cyareg & CYA_FAST) || (cyareg & motorsOn & 0x0F);
}

void GSMMU::tick(bool slow)
{
  ticks += slow ? 14 : 5;
  if (ticks >= nextEvent)
    runEvents();
}

void GSMMU::idle(int64_t limit)
{
  int64_t t = nextEvent < limit ? nextEvent : limit;
  if (t > ticks)
    ticks = t;
  if (ticks >= nextEvent)
    runEvents();
}

// ---- interrupts ------------------------------------------------------------

// The timed interrupts, as each line starts (lines are 65 Mega II
// cycles; see vertCount())
void GSMMU::runEvents()
{
  while (ticks >= nextEvent) {
    line++;
    nextEvent += 65 * 14;
    int l = line % 262;

    // The scan-line interrupt happens when the right-hand border
    // starts (p. 58), which is the end of the line, since the picture
    // is the last 40 cycles of each line. So we raise it for SHR line
    // l-1 as line l starts. Only in super hires, and from the line's
    // SCB.
    if (l >= 1 && l <= 200 && (newvideo & 0x80) &&
        (slowRam[BANK1 + 0x9D00 + l - 1] & 0x40))
      vgcint |= VGC_SCAN;

    // The quarter-second interrupt is every 16 VBLs: the
    // Firmware Reference gives 0.26667 seconds (p. 180), and calls
    // $C047 "Clear the VBL/3.75Hz interrupt flags" (p. 288).
    if (l == 192) {
      vblCount++;
      if (inten & INT_VBL)
        intflag |= INT_VBL;
      if (!(vblCount & 15) && (inten & INT_QSEC))
        intflag |= INT_QSEC;
      adb.vbl();
      iwm.maintenance();
    }
  }

  doc.run(ticks);

  // The clock chip's 1Hz, through the VGC (Firmware Reference p. 176)
  if (ticks >= nextSecond) {
    nextSecond += 14318180;
    vgcint |= VGC_SECOND;
  }

  updateIrq();
}

uint8_t GSMMU::irqSources()
{
  uint8_t s = 0;
  // The VBL and quarter-second flags only hold the IRQ line while their
  // enables are on. System 6's loader clears the flags ($C047) and then
  // turns the enables off ($C041), and a VBL that fires between the two
  // would otherwise leave an IRQ the ROM's handler won't handle (it drops
  // into the monitor and beeps forever).
  //
  // FIXME: the Firmware Reference (pp. 286-288) doesn't say whether
  // clearing an enable drops the line while its flag is set; this is my
  // interpretation that keeps the firmware's handler working
  uint8_t on = intflag & inten;
  if (on & INT_VBL) s |= GSIRQ_VBL;
  if (on & INT_QSEC) s |= GSIRQ_QSEC;
  if ((vgcint & VGC_SCAN) && (vgcint & VGC_SCANEN)) s |= GSIRQ_SCAN;
  if ((vgcint & VGC_SECOND) && (vgcint & VGC_SECONDEN)) s |= GSIRQ_SECOND;
  uint8_t a = adb.irq();
  if (a & ADBST_KEYFULL) s |= GSIRQ_ADBKEY;
  if (a & ADBST_DATAFULL) s |= GSIRQ_ADBDATA;
  if (a & ADBST_MOUSEFULL) s |= GSIRQ_ADBMOUSE;
  if (doc.irq()) s |= GSIRQ_DOC;
  return s;
}

void GSMMU::updateIrq()
{
  if (!cpu)
    return;
  if (irqSources())
    cpu->assertIrq(IRQ816SRC_GS);
  else
    cpu->deassertIrq(IRQ816SRC_GS);
}

// Bit 7 is set while a status bit and its enable are both set (p. 60)
uint8_t GSMMU::readVgcint()
{
  bool any = (irqSources() & (GSIRQ_SCAN | GSIRQ_SECOND)) != 0;
  return vgcint | (any ? VGC_INT : 0);
}

uint16_t GSMMU::vertCount()
{
  // 262 lines of 65 Mega II cycles. The counter runs $100 to $1FF and
  // then $0FA to $0FF; the picture is $100 to $1BF.
  int line = (megaCycles() / 65) % 262;
  if (line < 256) return 0x100 + line;
  return 0xFA + (line - 256);
}

bool GSMMU::inVBL()
{
  return ((megaCycles() / 65) % 262) >= 192;
}

// ---- the //e's RAM ---------------------------------------------------------

// RAM in banks $00/$01/$E0/$E1 below the I/O page (and above it, when
// banks $00/$01 have the I/O and language card turned off). In banks $00
// and $E0 the //e's aux switches pick main or aux memory, as on a //e;
// banks $01 and $E1 are always aux.
uint8_t *GSMMU::ramFor(uint8_t bank, uint16_t a, bool isWrite)
{
  uint8_t *base = (bank >= 0xE0) ? slowRam : fastRam;
  if (bank & 1)
    return base + BANK1 + a;

  bool aux;
  if (a >= 0xC000)
    aux = false;
  else if (a < 0x0200)
    aux = altzp;
  else if (store80 && a >= 0x0400 && a < 0x0800)
    aux = page2;
  else if (store80 && hires && a >= 0x2000 && a < 0x4000)
    aux = page2;
  else
    aux = isWrite ? ramwrt : ramrd;
  return base + (aux ? BANK1 : 0) + a;
}

// The language card's RAM. As on the //e, its $D000 bank 2 is the RAM
// under $C000-$CFFF, and ALTZP moves banks $00 and $E0 to aux.
uint8_t *GSMMU::lcRamFor(uint8_t bank, uint16_t a)
{
  uint8_t *base = (bank >= 0xE0) ? slowRam : fastRam;
  bool aux = (bank & 1) || altzp;
  uint16_t off = a;
  if (a < 0xE000 && lcBank2)
    off = a - 0x1000;
  return base + (aux ? BANK1 : 0) + off;
}

// A write to bank $00 or $01 also lands in $E0 or $E1 if SHADOW says that
// part of memory is shadowed: that's where the video comes from
void GSMMU::shadowWrite(uint8_t physBank, uint16_t a, uint8_t v)
{
  bool sh = false;
  if (a >= 0x0400 && a < 0x0800)
    sh = !(shadow & SHAD_TXTPG1);
  else if (a >= 0x0800 && a < 0x0C00)
    sh = !(shadow & SHAD_TXTPG2);
  else if (a >= 0x2000 && a < 0x4000)
    sh = physBank == 0 ? !(shadow & SHAD_HIRESPG1)
      : ((!(shadow & SHAD_HIRESPG1) && !(shadow & SHAD_AUXHIRES)) ||
         !(shadow & SHAD_SHR));
  else if (a >= 0x4000 && a < 0x6000)
    sh = physBank == 0 ? !(shadow & SHAD_HIRESPG2)
      : ((!(shadow & SHAD_HIRESPG2) && !(shadow & SHAD_AUXHIRES)) ||
         !(shadow & SHAD_SHR));
  else if (a >= 0x6000 && a < 0xA000)
    sh = (physBank == 1) && !(shadow & SHAD_SHR);
  if (sh)
    slowRam[(physBank ? BANK1 : 0) + a] = v;
}

// ---- the bus ---------------------------------------------------------------

uint8_t GSMMU::read(uint32_t addr, uint8_t kind)
{
  uint8_t bank = addr >> 16;
  uint16_t a = addr & 0xFFFF;

  // An internal cycle: nothing answers it, so it can't touch a switch
  if (!(kind & (B816_VDA | B816_VPA | B816_VPB))) {
    tick(slowSystem());
    return 0xFF;
  }
  if ((kind & B816_OPCODE) == B816_OPCODE)
    lastOpcode = addr;

  tick(slowAccess(bank, a));

  if (bank <= 0x01 || bank == 0xE0 || bank == 0xE1) {
    bool mega = bank >= 0xE0;
    bool iolc = mega || !(shadow & SHAD_IOLC);
    if (iolc && a >= 0xC000) {
      // With the I/O and language card on, the interrupt vectors always
      // come from ROM, whatever the language card is set to
      if ((kind & B816_VPB) && a >= 0xFFE0)
        return rom[ROM_BANK_FF + a];
      if (a < 0xC100) {
        uint8_t v = ioRead(a & 0xFF);
        updateIrq();
        return v;
      }
      if (a < 0xD000) {
        // Slot ROMs. Reads 0xFF for no card.
        // FIXME: that should be the floating bus, and there's no $C800
        // space for the cards yet
        if (!intcxrom && a < 0xC800) {
          uint8_t slot = (a >> 8) & 7;
          bool card = (slot == 3) ? slotc3rom : (slotromsel & (1 << slot));
          if (card) return cardRom[slot][a & 0xFF];
        }
        return rom[ROM_BANK_FF + a];
      }
      if (lcRam)
        return *lcRamFor(bank, a);
      return rom[ROM_BANK_FF + a];
    }
    return *ramFor(bank, a, false);
  }
  if (bank <= 0x0F) return fastRam[addr];
  if (bank >= 0xFC) return rom[addr - 0xFC0000];
  // Nothing in this bank
  return 0xFF;
}

void GSMMU::write(uint32_t addr, uint8_t val, uint8_t kind)
{
  uint8_t bank = addr >> 16;
  uint16_t a = addr & 0xFFFF;

  // The emulation-mode read-modify-write cycle writes the old byte back
  // with VDA low. We let it go by, as with any cycle without VDA.
  // FIXME: check on a real IIgs whether INC $C030 clicks twice
  if (!(kind & B816_VDA)) {
    tick(slowSystem());
    return;
  }

  tick(slowAccess(bank, a));

  if (bank <= 0x01 || bank == 0xE0 || bank == 0xE1) {
    bool mega = bank >= 0xE0;
    bool iolc = mega || !(shadow & SHAD_IOLC);
    if (iolc && a >= 0xC000) {
      if (a < 0xC100) {
        ioWrite(a & 0xFF, val);
        updateIrq();
      } else if (a >= 0xD000 && lcWrite)
        *lcRamFor(bank, a) = val;
      return;
    }
    uint8_t *p = ramFor(bank, a, true);
    *p = val;
    if (!mega)
      shadowWrite((p - fastRam) >> 16, a, val);
    return;
  }
  // FIXME: CYAREG bit 4 shadows every bank, not only $00 and $01
  if (bank <= 0x0F) fastRam[addr] = val;
}

// ---- the I/O page ----------------------------------------------------------

#define BIT7(x) ((x) ? 0x80 : 0x00)

// The Disk II motor-on detectors (Table 2-2, p. 23): $C0n9 for slots
// 4-7 turns the slot's on, and $C0n8 turns it off. Slot 6 is the IWM.
void GSMMU::motorDetect(uint8_t reg)
{
  if (reg < 0xC0 || (reg & 0x0E) != 0x08)
    return;
  uint8_t bit = 1 << ((reg >> 4) - 0x0C);
  if (reg & 1) motorsOn |= bit;
  else motorsOn &= ~bit;
}

uint8_t GSMMU::ioRead(uint8_t reg)
{
  motorDetect(reg);
  // The //e's status reads put the keyboard latch in the low 7 bits
  uint8_t key = adb.keyCode();

  if (reg >= 0x90 && cardHasIO((reg >> 4) - 8)) {
    Slot *c = cards[(reg >> 4) - 8];
    return c ? c->readSwitches(reg & 0x0F) : 0xFF;   // FIXME: floating bus
  }

  if (reg < 0x10)
    return adb.readKeyData();
  if (reg >= 0x80 && reg < 0x90) {
    lcSwitch(reg, false);
    return 0;
  }
  if (reg >= 0xE0 && reg < 0xF0)
    return iwm.access(reg, false, 0);
  if (reg >= 0x50 && reg < 0x60) {
    ioWrite(reg, 0);   // the video switches answer reads *and* writes
    return 0;
  }
  // The ROM's interrupt vectors point into $C071-$C07F, so those read
  // from the ROM under them
  if (reg >= 0x71 && reg < 0x80)
    return rom[ROM_BANK_FF + 0xC000 + reg];

  switch (reg) {
  case 0x10: return adb.clearStrobe();
  case 0x11: return BIT7(lcBank2) | key;
  case 0x12: return BIT7(lcRam) | key;
  case 0x13: return BIT7(ramrd) | key;
  case 0x14: return BIT7(ramwrt) | key;
  case 0x15: return BIT7(intcxrom) | key;
  case 0x16: return BIT7(altzp) | key;
  case 0x17: return BIT7(slotc3rom) | key;
  case 0x18: return BIT7(store80) | key;
  // On the IIgs bit 7 is set during the blank (the opposite of a //e)
  case 0x19: return BIT7(inVBL()) | key;
  case 0x1A: return BIT7(text) | key;
  case 0x1B: return BIT7(mixed) | key;
  case 0x1C: return BIT7(page2) | key;
  case 0x1D: return BIT7(hires) | key;
  case 0x1E: return BIT7(altchar) | key;
  case 0x1F: return BIT7(col80) | key;

  case 0x21: return monochrome;
  case 0x22: return textcol;
  case 0x23: return readVgcint();
  case 0x24: return adb.readMouse();
  case 0x25: return adb.readModifiers();
  case 0x26: return adb.readData();
  case 0x27: return adb.readStatus();
  case 0x29: return newvideo;
  case 0x2B: return langsel;
  case 0x2D: return slotromsel;
  case 0x38: case 0x39: case 0x3A: case 0x3B:
    return scc.read(reg);
  case 0x2E: return vertCount() >> 1;
  case 0x2F: {
    int h = megaCycles() % 65;
    return ((vertCount() & 1) ? 0x80 : 0) | (h ? 0x3F + h : 0);
  }
  case 0x30:
    if (g_speaker) g_speaker->toggle(megaCycles());
    return 0;
  case 0x31: return diskreg;
  case 0x33: return rtc.readData();
  case 0x34: return rtc.readControl() | border;
  case 0x35: return shadow;
  case 0x36: return cyareg;
  case 0x3C: return soundctl;   // bit 7 (DOC busy) is never set
  case 0x3D: return soundRead();
  case 0x3E: return soundaddr & 0xFF;
  case 0x3F: return soundaddr >> 8;
  case 0x41: return inten;
  // INTFLAG. AN3 is the double hires switch: $C05E clears it and turns
  // double hires on.
  case 0x46:
    return (dhires ? 0 : INTFLAG_AN3) | intflag |
      ((cpu && cpu->irqPending) ? INTFLAG_IRQ : 0);
  case 0x47:
    intflag &= ~(INT_VBL | INT_QSEC);
    return 0;
  // The switch inputs, Table 7-15 (p. 168): $C060 is switch 3 (which
  // is new to the IIgs) and $C061-$C063 are switches 0-2. The Command
  // and Option keys are the //e's Open Apple and Closed Apple keys
  // (Hardware Reference glossary, pp. 283 and 291), which also work
  // as switches 0 and 1.
  case 0x60: return BIT7(button[3]);
  case 0x61: return BIT7(button[0] || (adb.readModifiers() & ADBMOD_COMMAND));
  case 0x62: return BIT7(button[1] || (adb.readModifiers() & ADBMOD_OPTION));
  case 0x63: return BIT7(button[2]);
  case 0x64: case 0x65: case 0x66: case 0x67:
    return BIT7(paddleTiming(reg - 0x64));
  case 0x70:
    paddleStart = ticks;
    return 0;
  case 0x68: return stateReg();
  }

  if (unhandledIO) unhandledIO(reg, false, 0);
  return 0;
}

void GSMMU::ioWrite(uint8_t reg, uint8_t v)
{
  motorDetect(reg);
  if (reg >= 0x90 && cardHasIO((reg >> 4) - 8)) {
    Slot *c = cards[(reg >> 4) - 8];
    if (c) c->writeSwitches(reg & 0x0F, v);
    return;
  }
  if (reg >= 0x10 && reg < 0x20) {
    adb.clearStrobe();
    return;
  }
  if (reg >= 0x80 && reg < 0x90) {
    lcSwitch(reg, true);
    return;
  }
  if (reg >= 0xE0 && reg < 0xF0) {
    iwm.access(reg, true, v);
    return;
  }

  switch (reg) {
  case 0x00: store80 = false; return;
  case 0x01: store80 = true; return;
  case 0x02: ramrd = false; return;
  case 0x03: ramrd = true; return;
  case 0x04: ramwrt = false; return;
  case 0x05: ramwrt = true; return;
  case 0x06: intcxrom = false; return;
  case 0x07: intcxrom = true; return;
  case 0x08: altzp = false; return;
  case 0x09: altzp = true; return;
  case 0x0A: slotc3rom = false; return;
  case 0x0B: slotc3rom = true; return;
  case 0x0C: col80 = false; return;
  case 0x0D: col80 = true; return;
  case 0x0E: altchar = false; return;
  case 0x0F: altchar = true; return;

  case 0x21: monochrome = v; return;
  case 0x22: textcol = v; return;
  case 0x23:
    vgcint = (vgcint & (VGC_SECOND | VGC_SCAN)) |
      (v & (VGC_SECONDEN | VGC_SCANEN));
    return;
  case 0x26: adb.writeCommand(v); return;
  case 0x27: adb.writeStatus(v); return;
  case 0x29: newvideo = v; return;
  case 0x2B: langsel = v; return;
  case 0x2D: slotromsel = v & 0xF6; return;
  case 0x38: case 0x39: case 0x3A: case 0x3B:
    scc.write(reg, v);
    return;
  case 0x30:
    if (g_speaker) g_speaker->toggle(megaCycles());
    return;
  case 0x31:
    diskreg = v;
    iwm.setDiskReg(v);
    return;
  case 0x32:
    // A 0 clears that status bit; a 1 changes nothing (p. 61)
    vgcint &= ~(~v & (VGC_SECOND | VGC_SCAN));
    return;
  case 0x33: rtc.writeData(v); return;
  case 0x34:
    border = v & 0x0F;
    rtc.writeControl(v);
    return;
  case 0x35: shadow = v; return;
  case 0x36: cyareg = v; return;
  case 0x3C:
    soundctl = v & 0x7F;
    doc.setVolume(v);
    return;
  case 0x3D: soundWrite(v); return;
  case 0x3E: soundaddr = (soundaddr & 0xFF00) | v; return;
  case 0x3F: soundaddr = (soundaddr & 0x00FF) | (v << 8); return;
  case 0x41: inten = v & 0x1F; return;
  case 0x47:   // clears the VBL and quarter-second interrupts
    intflag &= ~(INT_VBL | INT_QSEC);
    return;

  case 0x50: text = false; return;
  case 0x51: text = true; return;
  case 0x52: mixed = false; return;
  case 0x53: mixed = true; return;
  case 0x54: page2 = false; return;
  case 0x55: page2 = true; return;
  case 0x56: hires = false; return;
  case 0x57: hires = true; return;
  case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D:
    return;   // annunciators 0-2
  case 0x5E: dhires = true; return;
  case 0x5F: dhires = false; return;

  case 0x68: {
    altzp = v & 0x80;
    page2 = v & 0x40;
    ramrd = v & 0x20;
    ramwrt = v & 0x10;
    lcRam = !(v & 0x08);
    lcBank2 = v & 0x04;
    intcxrom = v & 0x01;
    return;
  }
  case 0x70: paddleStart = ticks; return;
  }

  if (unhandledIO) unhandledIO(reg, true, v);
}

// A paddle's timer is still running. $C070 starts all four, and each
// one runs for some period up to about 3ms (p. 167).
//
// The time is in slow cycles to match ROM 3's PREAD (FF/9C0B), which
// runs at 1MHz: its first $C064,X read is 10 cycles after the $C070,
// and then one every 11. So a paddle at n runs for 11n + 5 cycles, which
// puts the end halfway between two of PREAD's reads and it counts n.
bool GSMMU::paddleTiming(uint8_t n)
{
  if (paddle[n] == NO_PADDLE)
    return true;
  return ticks - paddleStart < (11 * paddle[n] + 5) * 14;
}

// STATEREG ($C068): the //e state the IIgs firmware saves and restores.
// Bit 1 (ROMBANK) is always 0.
uint8_t GSMMU::stateReg()
{
  return BIT7(altzp) | (page2 ? 0x40 : 0) | (ramrd ? 0x20 : 0) |
    (ramwrt ? 0x10 : 0) | (lcRam ? 0 : 0x08) | (lcBank2 ? 0x04 : 0) |
    (intcxrom ? 0x01 : 0);
}

// $C080-$C08F, as on the //e (UTA2E pp. 5-23). Two odd reads in a row
// turn on writes; an even access turns them off; a write in between
// starts the count over.
void GSMMU::lcSwitch(uint8_t reg, bool isWrite)
{
  if (!(reg & 1)) {
    lcPreWrite = false;
    lcWrite = false;
  }
  if (isWrite) {
    lcPreWrite = false;
  } else if (reg & 1) {
    if (lcPreWrite)
      lcWrite = true;
    else
      lcPreWrite = true;
  }
  lcRam = ((reg & 3) == 0 || (reg & 3) == 3);
  lcBank2 = !(reg & 8);
}

// The sound GLU. SOUNDCTL bit 6 picks the DOC's RAM over its
// registers and bit 5 increments the address after each access. A
// read returns what the previous read latched, so the first read
// after setting the address is a dummy. Looks the same for the DOC's
// registers too: ROM 3 reads $E0 twice and keeps the second (FC/D54A,
// FF/BDC5)?
uint8_t GSMMU::soundRead()
{
  uint8_t v = sounddata;
  doc.run(ticks);
  if (soundctl & 0x40) {
    sounddata = doc.ram[soundaddr];
  } else {
    sounddata = doc.read(soundaddr & 0xFF);
    updateIrq();   // reading $E0 clears an interrupt
  }
  if (soundctl & 0x20)
    soundaddr++;
  return v;
}

void GSMMU::soundWrite(uint8_t v)
{
  doc.run(ticks);
  if (soundctl & 0x40) {
    doc.ram[soundaddr] = v;
  } else {
    doc.write(soundaddr & 0xFF, v);
    updateIrq();   // an interrupt enable may have changed
  }
  if (soundctl & 0x20)
    soundaddr++;
}

bool GSMMU::Serialize(int8_t fd)
{
  serializeMagic(GSMMUMAGIC);
  serialize8(store80);
  serialize8(ramrd);
  serialize8(ramwrt);
  serialize8(intcxrom);
  serialize8(altzp);
  serialize8(slotc3rom);
  serialize8(col80);
  serialize8(altchar);
  serialize8(text);
  serialize8(mixed);
  serialize8(page2);
  serialize8(hires);
  serialize8(dhires);
  serialize8(lcRam);
  serialize8(lcBank2);
  serialize8(lcWrite);
  serialize8(lcPreWrite);
  serialize8(shadow);
  serialize8(cyareg);
  serialize8(motorsOn);
  serialize8(newvideo);
  serialize8(textcol);
  serialize8(border);
  serialize8(slotromsel);
  serialize8(langsel);
  serialize8(inten);
  serialize8(intflag);
  serialize8(diskreg);
  serialize8(vgcint);
  serialize8(monochrome);
  serialize8(soundctl);
  serialize8(sounddata);
  serialize8(vblCount);
  serialize16(soundaddr);
  serialize32(lastOpcode);
  serialize64(ticks);
  serialize64(paddleStart);
  serialize64(nextEvent);
  serialize64(line);
  serialize64(nextSecond);
  if (g_filemanager->write(fd, fastRam, 16 * 0x10000) != 16 * 0x10000 ||
      g_filemanager->write(fd, slowRam, 2 * 0x10000) != 2 * 0x10000)
    goto err;
  if (!adb.Serialize(fd) || !rtc.Serialize(fd) || !scc.Serialize(fd) ||
      !doc.Serialize(fd) || !iwm.Serialize(fd))
    goto err;
  serializeMagic(GSMMUMAGIC);
  return true;

 err:
  return false;
}

bool GSMMU::Deserialize(int8_t fd)
{
  deserializeMagic(GSMMUMAGIC);
  deserialize8(store80);
  deserialize8(ramrd);
  deserialize8(ramwrt);
  deserialize8(intcxrom);
  deserialize8(altzp);
  deserialize8(slotc3rom);
  deserialize8(col80);
  deserialize8(altchar);
  deserialize8(text);
  deserialize8(mixed);
  deserialize8(page2);
  deserialize8(hires);
  deserialize8(dhires);
  deserialize8(lcRam);
  deserialize8(lcBank2);
  deserialize8(lcWrite);
  deserialize8(lcPreWrite);
  deserialize8(shadow);
  deserialize8(cyareg);
  deserialize8(motorsOn);
  deserialize8(newvideo);
  deserialize8(textcol);
  deserialize8(border);
  deserialize8(slotromsel);
  deserialize8(langsel);
  deserialize8(inten);
  deserialize8(intflag);
  deserialize8(diskreg);
  deserialize8(vgcint);
  deserialize8(monochrome);
  deserialize8(soundctl);
  deserialize8(sounddata);
  deserialize8(vblCount);
  deserialize16(soundaddr);
  deserialize32(lastOpcode);
  deserialize64(ticks);
  deserialize64(paddleStart);
  deserialize64(nextEvent);
  deserialize64(line);
  deserialize64(nextSecond);
  if (g_filemanager->read(fd, fastRam, 16 * 0x10000) != 16 * 0x10000 ||
      g_filemanager->read(fd, slowRam, 2 * 0x10000) != 2 * 0x10000)
    goto err;
  if (!adb.Deserialize(fd) || !rtc.Deserialize(fd) || !scc.Deserialize(fd) ||
      !doc.Deserialize(fd) || !iwm.Deserialize(fd))
    goto err;
  deserializeMagic(GSMMUMAGIC);

  // The 65816 doesn't save who was holding its IRQ line, so it loads as
  // held by IRQ816SRC_OTHER. Nothing here would ever let go of that, and we
  // do know what's really holding it...
  if (cpu)
    cpu->deassertIrq(IRQ816SRC_OTHER);
  updateIrq();
  return true;

 err:
  return false;
}
