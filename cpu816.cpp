#ifdef TEENSYDUINO
#include <Arduino.h>
#endif
#include "cpu816.h"
#include <stdio.h>
#include <string.h>

#include "filemanager.h"
#include "serialize.h"

extern FileManager *g_filemanager;

// WDC 65C816, per the W65C816S data sheet table 5-7 (the addresses
// each cycle puts on the bus), verified ith the SingleStepTests
// suite (cf. tests/test-cpu816.cpp)

// serialize suspend/restore token
#define CPU816MAGIC 0x16

// Instructions
enum op816 {
  P_ADC, P_AND, P_ASL, P_BCC, P_BCS, P_BEQ, P_BIT, P_BMI, P_BNE, P_BPL,
  P_BRA, P_BRK, P_BRL, P_BVC, P_BVS, P_CLC, P_CLD, P_CLI, P_CLV, P_CMP,
  P_COP, P_CPX, P_CPY, P_DEC, P_DEX, P_DEY, P_EOR, P_INC, P_INX, P_INY,
  P_JML, P_JMP, P_JSL, P_JSR, P_LDA, P_LDX, P_LDY, P_LSR, P_MVN, P_MVP,
  P_NOP, P_ORA, P_PEA, P_PEI, P_PER, P_PHA, P_PHB, P_PHD, P_PHK, P_PHP,
  P_PHX, P_PHY, P_PLA, P_PLB, P_PLD, P_PLP, P_PLX, P_PLY, P_REP, P_ROL,
  P_ROR, P_RTI, P_RTL, P_RTS, P_SBC, P_SEC, P_SED, P_SEI, P_SEP, P_STA,
  P_STP, P_STX, P_STY, P_STZ, P_TAX, P_TAY, P_TCD, P_TCS, P_TDC, P_TRB,
  P_TSB, P_TSC, P_TSX, P_TXA, P_TXS, P_TXY, P_TYA, P_TYX, P_WAI, P_WDM,
  P_XBA, P_XCE
};

// Addressing modes
enum mode816 {
  AM_IMP,   // implied, or the instruction sorts out its own operands
  AM_ACC,   // A
  AM_IMM,   // #, 8 or 16 bits by the register's width
  AM_ABS,   // a
  AM_ABX,   // a,X
  AM_ABY,   // a,Y
  AM_ABL,   // al
  AM_ALX,   // al,X
  AM_DP,    // d
  AM_DPX,   // d,X
  AM_DPY,   // d,Y
  AM_DPI,   // (d)
  AM_DIX,   // (d,X)
  AM_DIY,   // (d),Y
  AM_DIL,   // [d]
  AM_DLY,   // [d],Y
  AM_SR,    // d,S
  AM_SIY,   // (d,S),Y
  AM_REL,   // r
  AM_RLL,   // rl
  AM_ABI,   // (a)
  AM_AIX,   // (a,X)
  AM_AIL,   // [a]
  AM_BLK,   // xyc (MVN, MVP)
  AM_STK    // stack, or a byte that's a signature rather than an operand
};

// Kinds of access, for the cycles an indexed mode adds
enum {
  ACC_R,
  ACC_W,
  ACC_RMW
};

typedef struct {
  uint8_t op;
  uint8_t mode;
} optype816_t;

optype816_t opcodes816[256] = {
  { P_BRK, AM_STK }, // 0x00
  { P_ORA, AM_DIX }, // 0x01
  { P_COP, AM_STK }, // 0x02
  { P_ORA, AM_SR  }, // 0x03
  { P_TSB, AM_DP  }, // 0x04
  { P_ORA, AM_DP  }, // 0x05
  { P_ASL, AM_DP  }, // 0x06
  { P_ORA, AM_DIL }, // 0x07
  { P_PHP, AM_STK }, // 0x08
  { P_ORA, AM_IMM }, // 0x09
  { P_ASL, AM_ACC }, // 0x0A
  { P_PHD, AM_STK }, // 0x0B
  { P_TSB, AM_ABS }, // 0x0C
  { P_ORA, AM_ABS }, // 0x0D
  { P_ASL, AM_ABS }, // 0x0E
  { P_ORA, AM_ABL }, // 0x0F
  { P_BPL, AM_REL }, // 0x10
  { P_ORA, AM_DIY }, // 0x11
  { P_ORA, AM_DPI }, // 0x12
  { P_ORA, AM_SIY }, // 0x13
  { P_TRB, AM_DP  }, // 0x14
  { P_ORA, AM_DPX }, // 0x15
  { P_ASL, AM_DPX }, // 0x16
  { P_ORA, AM_DLY }, // 0x17
  { P_CLC, AM_IMP }, // 0x18
  { P_ORA, AM_ABY }, // 0x19
  { P_INC, AM_ACC }, // 0x1A
  { P_TCS, AM_IMP }, // 0x1B
  { P_TRB, AM_ABS }, // 0x1C
  { P_ORA, AM_ABX }, // 0x1D
  { P_ASL, AM_ABX }, // 0x1E
  { P_ORA, AM_ALX }, // 0x1F
  { P_JSR, AM_ABS }, // 0x20
  { P_AND, AM_DIX }, // 0x21
  { P_JSL, AM_ABL }, // 0x22
  { P_AND, AM_SR  }, // 0x23
  { P_BIT, AM_DP  }, // 0x24
  { P_AND, AM_DP  }, // 0x25
  { P_ROL, AM_DP  }, // 0x26
  { P_AND, AM_DIL }, // 0x27
  { P_PLP, AM_STK }, // 0x28
  { P_AND, AM_IMM }, // 0x29
  { P_ROL, AM_ACC }, // 0x2A
  { P_PLD, AM_STK }, // 0x2B
  { P_BIT, AM_ABS }, // 0x2C
  { P_AND, AM_ABS }, // 0x2D
  { P_ROL, AM_ABS }, // 0x2E
  { P_AND, AM_ABL }, // 0x2F
  { P_BMI, AM_REL }, // 0x30
  { P_AND, AM_DIY }, // 0x31
  { P_AND, AM_DPI }, // 0x32
  { P_AND, AM_SIY }, // 0x33
  { P_BIT, AM_DPX }, // 0x34
  { P_AND, AM_DPX }, // 0x35
  { P_ROL, AM_DPX }, // 0x36
  { P_AND, AM_DLY }, // 0x37
  { P_SEC, AM_IMP }, // 0x38
  { P_AND, AM_ABY }, // 0x39
  { P_DEC, AM_ACC }, // 0x3A
  { P_TSC, AM_IMP }, // 0x3B
  { P_BIT, AM_ABX }, // 0x3C
  { P_AND, AM_ABX }, // 0x3D
  { P_ROL, AM_ABX }, // 0x3E
  { P_AND, AM_ALX }, // 0x3F
  { P_RTI, AM_STK }, // 0x40
  { P_EOR, AM_DIX }, // 0x41
  { P_WDM, AM_IMP }, // 0x42
  { P_EOR, AM_SR  }, // 0x43
  { P_MVP, AM_BLK }, // 0x44
  { P_EOR, AM_DP  }, // 0x45
  { P_LSR, AM_DP  }, // 0x46
  { P_EOR, AM_DIL }, // 0x47
  { P_PHA, AM_STK }, // 0x48
  { P_EOR, AM_IMM }, // 0x49
  { P_LSR, AM_ACC }, // 0x4A
  { P_PHK, AM_STK }, // 0x4B
  { P_JMP, AM_ABS }, // 0x4C
  { P_EOR, AM_ABS }, // 0x4D
  { P_LSR, AM_ABS }, // 0x4E
  { P_EOR, AM_ABL }, // 0x4F
  { P_BVC, AM_REL }, // 0x50
  { P_EOR, AM_DIY }, // 0x51
  { P_EOR, AM_DPI }, // 0x52
  { P_EOR, AM_SIY }, // 0x53
  { P_MVN, AM_BLK }, // 0x54
  { P_EOR, AM_DPX }, // 0x55
  { P_LSR, AM_DPX }, // 0x56
  { P_EOR, AM_DLY }, // 0x57
  { P_CLI, AM_IMP }, // 0x58
  { P_EOR, AM_ABY }, // 0x59
  { P_PHY, AM_STK }, // 0x5A
  { P_TCD, AM_IMP }, // 0x5B
  { P_JML, AM_ABL }, // 0x5C
  { P_EOR, AM_ABX }, // 0x5D
  { P_LSR, AM_ABX }, // 0x5E
  { P_EOR, AM_ALX }, // 0x5F
  { P_RTS, AM_STK }, // 0x60
  { P_ADC, AM_DIX }, // 0x61
  { P_PER, AM_STK }, // 0x62
  { P_ADC, AM_SR  }, // 0x63
  { P_STZ, AM_DP  }, // 0x64
  { P_ADC, AM_DP  }, // 0x65
  { P_ROR, AM_DP  }, // 0x66
  { P_ADC, AM_DIL }, // 0x67
  { P_PLA, AM_STK }, // 0x68
  { P_ADC, AM_IMM }, // 0x69
  { P_ROR, AM_ACC }, // 0x6A
  { P_RTL, AM_STK }, // 0x6B
  { P_JMP, AM_ABI }, // 0x6C
  { P_ADC, AM_ABS }, // 0x6D
  { P_ROR, AM_ABS }, // 0x6E
  { P_ADC, AM_ABL }, // 0x6F
  { P_BVS, AM_REL }, // 0x70
  { P_ADC, AM_DIY }, // 0x71
  { P_ADC, AM_DPI }, // 0x72
  { P_ADC, AM_SIY }, // 0x73
  { P_STZ, AM_DPX }, // 0x74
  { P_ADC, AM_DPX }, // 0x75
  { P_ROR, AM_DPX }, // 0x76
  { P_ADC, AM_DLY }, // 0x77
  { P_SEI, AM_IMP }, // 0x78
  { P_ADC, AM_ABY }, // 0x79
  { P_PLY, AM_STK }, // 0x7A
  { P_TDC, AM_IMP }, // 0x7B
  { P_JMP, AM_AIX }, // 0x7C
  { P_ADC, AM_ABX }, // 0x7D
  { P_ROR, AM_ABX }, // 0x7E
  { P_ADC, AM_ALX }, // 0x7F
  { P_BRA, AM_REL }, // 0x80
  { P_STA, AM_DIX }, // 0x81
  { P_BRL, AM_RLL }, // 0x82
  { P_STA, AM_SR  }, // 0x83
  { P_STY, AM_DP  }, // 0x84
  { P_STA, AM_DP  }, // 0x85
  { P_STX, AM_DP  }, // 0x86
  { P_STA, AM_DIL }, // 0x87
  { P_DEY, AM_IMP }, // 0x88
  { P_BIT, AM_IMM }, // 0x89
  { P_TXA, AM_IMP }, // 0x8A
  { P_PHB, AM_STK }, // 0x8B
  { P_STY, AM_ABS }, // 0x8C
  { P_STA, AM_ABS }, // 0x8D
  { P_STX, AM_ABS }, // 0x8E
  { P_STA, AM_ABL }, // 0x8F
  { P_BCC, AM_REL }, // 0x90
  { P_STA, AM_DIY }, // 0x91
  { P_STA, AM_DPI }, // 0x92
  { P_STA, AM_SIY }, // 0x93
  { P_STY, AM_DPX }, // 0x94
  { P_STA, AM_DPX }, // 0x95
  { P_STX, AM_DPY }, // 0x96
  { P_STA, AM_DLY }, // 0x97
  { P_TYA, AM_IMP }, // 0x98
  { P_STA, AM_ABY }, // 0x99
  { P_TXS, AM_IMP }, // 0x9A
  { P_TXY, AM_IMP }, // 0x9B
  { P_STZ, AM_ABS }, // 0x9C
  { P_STA, AM_ABX }, // 0x9D
  { P_STZ, AM_ABX }, // 0x9E
  { P_STA, AM_ALX }, // 0x9F
  { P_LDY, AM_IMM }, // 0xA0
  { P_LDA, AM_DIX }, // 0xA1
  { P_LDX, AM_IMM }, // 0xA2
  { P_LDA, AM_SR  }, // 0xA3
  { P_LDY, AM_DP  }, // 0xA4
  { P_LDA, AM_DP  }, // 0xA5
  { P_LDX, AM_DP  }, // 0xA6
  { P_LDA, AM_DIL }, // 0xA7
  { P_TAY, AM_IMP }, // 0xA8
  { P_LDA, AM_IMM }, // 0xA9
  { P_TAX, AM_IMP }, // 0xAA
  { P_PLB, AM_STK }, // 0xAB
  { P_LDY, AM_ABS }, // 0xAC
  { P_LDA, AM_ABS }, // 0xAD
  { P_LDX, AM_ABS }, // 0xAE
  { P_LDA, AM_ABL }, // 0xAF
  { P_BCS, AM_REL }, // 0xB0
  { P_LDA, AM_DIY }, // 0xB1
  { P_LDA, AM_DPI }, // 0xB2
  { P_LDA, AM_SIY }, // 0xB3
  { P_LDY, AM_DPX }, // 0xB4
  { P_LDA, AM_DPX }, // 0xB5
  { P_LDX, AM_DPY }, // 0xB6
  { P_LDA, AM_DLY }, // 0xB7
  { P_CLV, AM_IMP }, // 0xB8
  { P_LDA, AM_ABY }, // 0xB9
  { P_TSX, AM_IMP }, // 0xBA
  { P_TYX, AM_IMP }, // 0xBB
  { P_LDY, AM_ABX }, // 0xBC
  { P_LDA, AM_ABX }, // 0xBD
  { P_LDX, AM_ABY }, // 0xBE
  { P_LDA, AM_ALX }, // 0xBF
  { P_CPY, AM_IMM }, // 0xC0
  { P_CMP, AM_DIX }, // 0xC1
  { P_REP, AM_IMP }, // 0xC2
  { P_CMP, AM_SR  }, // 0xC3
  { P_CPY, AM_DP  }, // 0xC4
  { P_CMP, AM_DP  }, // 0xC5
  { P_DEC, AM_DP  }, // 0xC6
  { P_CMP, AM_DIL }, // 0xC7
  { P_INY, AM_IMP }, // 0xC8
  { P_CMP, AM_IMM }, // 0xC9
  { P_DEX, AM_IMP }, // 0xCA
  { P_WAI, AM_IMP }, // 0xCB
  { P_CPY, AM_ABS }, // 0xCC
  { P_CMP, AM_ABS }, // 0xCD
  { P_DEC, AM_ABS }, // 0xCE
  { P_CMP, AM_ABL }, // 0xCF
  { P_BNE, AM_REL }, // 0xD0
  { P_CMP, AM_DIY }, // 0xD1
  { P_CMP, AM_DPI }, // 0xD2
  { P_CMP, AM_SIY }, // 0xD3
  { P_PEI, AM_STK }, // 0xD4
  { P_CMP, AM_DPX }, // 0xD5
  { P_DEC, AM_DPX }, // 0xD6
  { P_CMP, AM_DLY }, // 0xD7
  { P_CLD, AM_IMP }, // 0xD8
  { P_CMP, AM_ABY }, // 0xD9
  { P_PHX, AM_STK }, // 0xDA
  { P_STP, AM_IMP }, // 0xDB
  { P_JML, AM_AIL }, // 0xDC
  { P_CMP, AM_ABX }, // 0xDD
  { P_DEC, AM_ABX }, // 0xDE
  { P_CMP, AM_ALX }, // 0xDF
  { P_CPX, AM_IMM }, // 0xE0
  { P_SBC, AM_DIX }, // 0xE1
  { P_SEP, AM_IMP }, // 0xE2
  { P_SBC, AM_SR  }, // 0xE3
  { P_CPX, AM_DP  }, // 0xE4
  { P_SBC, AM_DP  }, // 0xE5
  { P_INC, AM_DP  }, // 0xE6
  { P_SBC, AM_DIL }, // 0xE7
  { P_INX, AM_IMP }, // 0xE8
  { P_SBC, AM_IMM }, // 0xE9
  { P_NOP, AM_IMP }, // 0xEA
  { P_XBA, AM_IMP }, // 0xEB
  { P_CPX, AM_ABS }, // 0xEC
  { P_SBC, AM_ABS }, // 0xED
  { P_INC, AM_ABS }, // 0xEE
  { P_SBC, AM_ABL }, // 0xEF
  { P_BEQ, AM_REL }, // 0xF0
  { P_SBC, AM_DIY }, // 0xF1
  { P_SBC, AM_DPI }, // 0xF2
  { P_SBC, AM_SIY }, // 0xF3
  { P_PEA, AM_STK }, // 0xF4
  { P_SBC, AM_DPX }, // 0xF5
  { P_INC, AM_DPX }, // 0xF6
  { P_SBC, AM_DLY }, // 0xF7
  { P_SED, AM_IMP }, // 0xF8
  { P_SBC, AM_ABY }, // 0xF9
  { P_PLX, AM_STK }, // 0xFA
  { P_XCE, AM_IMP }, // 0xFB
  { P_JSR, AM_AIX }, // 0xFC
  { P_SBC, AM_ABX }, // 0xFD
  { P_INC, AM_ABX }, // 0xFE
  { P_SBC, AM_ALX }, // 0xFF
};

// Vectors
#define V_COP_N   0xFFE4
#define V_BRK_N   0xFFE6
#define V_ABORT_N 0xFFE8
#define V_NMI_N   0xFFEA
#define V_IRQ_N   0xFFEE
#define V_COP_E   0xFFF4
#define V_ABORT_E 0xFFF8
#define V_NMI_E   0xFFFA
#define V_RESET   0xFFFC
#define V_IRQ_E   0xFFFE

#define PB(addr) (((uint32_t)pbr << 16) | (uint16_t)(addr))

#define FLAG(bit, condition) { if (condition) {flags |= bit;} else {flags &= ~bit;} }

Cpu816::Cpu816()
{
  bus = NULL;
  Reset();
}

Cpu816::~Cpu816()
{
  bus = NULL;
}

bool Cpu816::Serialize(int8_t fd)
{
  serializeMagic(CPU816MAGIC);
  serialize16(pc);
  serialize8(pbr);
  serialize8(dbr);
  serialize16(d);
  serialize16(sp);
  serialize16(a);
  serialize16(x);
  serialize16(y);
  serialize8(flags);
  serialize8(emulation ? 1 : 0);
  serialize8(waiting ? 1 : 0);
  serialize8(stopped ? 1 : 0);
  serialize64(cycles);
  serialize8(irqPending ? 1 : 0);
  serializeMagic(CPU816MAGIC);
  return true;

 err:
  return false;
}

bool Cpu816::Deserialize(int8_t fd)
{
  deserializeMagic(CPU816MAGIC);
  deserialize16(pc);
  deserialize8(pbr);
  deserialize8(dbr);
  deserialize16(d);
  deserialize16(sp);
  deserialize16(a);
  deserialize16(x);
  deserialize16(y);
  deserialize8(flags);
  deserialize8(emulation);
  deserialize8(waiting);
  deserialize8(stopped);
  deserialize64(cycles);
  deserialize8(irqPending);
  // As for the 65C02: the sources aren't saved, so a held line stays
  // held by the generic source until its card lets go
  irqSources = irqPending ? IRQ816SRC_OTHER : 0;
  nmiPending = false;
  deserializeMagic(CPU816MAGIC);
  return true;

 err:
  return false;
}

void Cpu816::normalize()
{
  if (emulation) {
    flags |= (F816_M | F816_X);
    sp = 0x0100 | (sp & 0xFF);
  }
  if (x8()) {
    x &= 0xFF;
    y &= 0xFF;
  }
}

// cf. data sheet, section 2.25
void Cpu816::Reset()
{
  emulation = true;
  flags = F816_M | F816_X | F816_I;
  d = 0;
  dbr = 0;
  pbr = 0;
  sp = 0x01FF;
  a = 0;
  x = 0;
  y = 0;
  waiting = false;
  stopped = false;
  irqPending = false;
  irqSources = 0;
  nmiPending = false;
  cycles = 0;
  pc = 0;
  if (bus) rst();
}

// The reset sequence on the bus: two internal cycles, three stack cycles
// to read where an interrupt would push, then the vector
void Cpu816::rst()
{
  emulation = true;
  flags = (flags | F816_M | F816_X | F816_I) & ~F816_D;
  d = 0;
  dbr = 0;
  pbr = 0;
  sp = 0x0100 | (sp & 0xFF);
  x &= 0xFF;
  y &= 0xFF;
  waiting = false;
  stopped = false;

  io(PB(pc));
  io(PB(pc));
  for (int i = 0; i < 3; i++) {
    rd(sp, B816_IO);
    sp = 0x0100 | ((sp - 1) & 0xFF);
  }
  uint8_t lo = rd(V_RESET, B816_VECTOR);
  uint8_t hi = rd(V_RESET + 1, B816_VECTOR);
  pc = lo | (hi << 8);
}

void Cpu816::assertIrq(uint16_t source)
{
  irqSources |= source;
  irqPending = true;
}

void Cpu816::deassertIrq(uint16_t source)
{
  irqSources &= ~source;
  irqPending = (irqSources != 0);
}

void Cpu816::triggerNmi()
{
  nmiPending = true;
}

// ---- the bus ---------------------------------------------------------------

uint8_t Cpu816::rd(uint32_t addr, uint8_t kind)
{
  cycles++;
  cyclesThisStep++;
  return bus->read(addr & 0xFFFFFF, kind);
}

void Cpu816::wr(uint32_t addr, uint8_t v, uint8_t kind)
{
  cycles++;
  cyclesThisStep++;
  bus->write(addr & 0xFFFFFF, v, kind);
}

void Cpu816::io(uint32_t addr)
{
  rd(addr, B816_IO);
}

uint8_t Cpu816::opFetch()
{
  uint8_t v = rd(PB(pc), B816_OPCODE);
  pc++;
  return v;
}

uint8_t Cpu816::progFetch()
{
  uint8_t v = rd(PB(pc), B816_PROG);
  pc++;
  return v;
}

// ---- the stack -------------------------------------------------------------

void Cpu816::push8(uint8_t v)
{
  wr(sp, v);
  if (emulation)
    sp = 0x0100 | ((sp - 1) & 0xFF);
  else
    sp--;
}

uint8_t Cpu816::pull8()
{
  if (emulation)
    sp = 0x0100 | ((sp + 1) & 0xFF);
  else
    sp++;
  return rd(sp);
}

void Cpu816::pushN8(uint8_t v)
{
  wr(sp, v);
  sp--;
}

uint8_t Cpu816::pullN8()
{
  sp++;
  return rd(sp);
}

void Cpu816::fixStack()
{
  if (emulation)
    sp = 0x0100 | (sp & 0xFF);
}

// ---- addressing ------------------------------------------------------------

uint32_t Cpu816::direct(uint16_t offset)
{
  if (emulation && (d & 0xFF) == 0)
    return d | (offset & 0xFF);
  return (uint16_t)(d + offset);
}

uint32_t Cpu816::directN(uint16_t offset)
{
  return (uint16_t)(d + offset);
}

// The cycle a direct-page mode spends adding a D that isn't page aligned
void Cpu816::directPenalty(uint16_t pcOfOperand)
{
  if (d & 0xFF)
    io(PB(pcOfOperand));
}

// The byte after addr, for the high half of a 16-bit operand
uint32_t Cpu816::next(uint32_t addr)
{
  if (wrap16)
    return (addr & 0xFF0000) | ((addr + 1) & 0xFFFF);
  return (addr + 1) & 0xFFFFFF;
}

// Runs the operand fetch and address cycles of a memory mode and returns
// the 24-bit address
uint32_t Cpu816::ea(uint8_t mode, uint8_t access)
{
  uint16_t aa;
  uint8_t lo, hi, bank, off;
  uint32_t base, eff;

  wrap16 = false;
  switch (mode) {
  case AM_ABS:
    lo = progFetch();
    hi = progFetch();
    return ((uint32_t)dbr << 16) | (lo | (hi << 8));

  case AM_ABX:
  case AM_ABY: {
    lo = progFetch();
    hi = progFetch();
    aa = lo | (hi << 8);
    uint16_t idx = (mode == AM_ABX) ? x : y;
    base = ((uint32_t)dbr << 16) | aa;
    eff = (base + idx) & 0xFFFFFF;
    if (access != ACC_R || !x8() || ((base ^ eff) & 0xFFFF00))
      io(((uint32_t)dbr << 16) | (aa & 0xFF00) | ((aa + idx) & 0xFF));
    return eff;
  }

  case AM_ABL:
  case AM_ALX:
    lo = progFetch();
    hi = progFetch();
    bank = progFetch();
    base = ((uint32_t)bank << 16) | lo | (hi << 8);
    if (mode == AM_ALX)
      base = (base + x) & 0xFFFFFF;
    return base;

  case AM_DP:
    off = progFetch();
    directPenalty(pc - 1);
    wrap16 = true;
    return direct(off);

  case AM_DPX:
  case AM_DPY:
    off = progFetch();
    directPenalty(pc - 1);
    io(PB(pc - 1));
    wrap16 = true;
    return direct(off + ((mode == AM_DPX) ? x : y));

  case AM_DPI:
    off = progFetch();
    directPenalty(pc - 1);
    lo = rd(direct(off));
    hi = rd(direct(off + 1));
    return ((uint32_t)dbr << 16) | lo | (hi << 8);

  case AM_DIX:
    off = progFetch();
    directPenalty(pc - 1);
    io(PB(pc - 1));
    lo = rd(direct(off + x));
    hi = rd(direct(off + x + 1));
    return ((uint32_t)dbr << 16) | lo | (hi << 8);

  case AM_DIY:
    off = progFetch();
    directPenalty(pc - 1);
    lo = rd(direct(off));
    hi = rd(direct(off + 1));
    aa = lo | (hi << 8);
    base = ((uint32_t)dbr << 16) | aa;
    eff = (base + y) & 0xFFFFFF;
    if (access != ACC_R || !x8() || ((base ^ eff) & 0xFFFF00))
      io(((uint32_t)dbr << 16) | (aa & 0xFF00) | ((aa + y) & 0xFF));
    return eff;

  case AM_DIL:
  case AM_DLY:
    off = progFetch();
    directPenalty(pc - 1);
    lo = rd(directN(off));
    hi = rd(directN(off + 1));
    bank = rd(directN(off + 2));
    base = ((uint32_t)bank << 16) | lo | (hi << 8);
    if (mode == AM_DLY)
      base = (base + y) & 0xFFFFFF;
    return base;

  case AM_SR:
    off = progFetch();
    io(PB(pc - 1));
    wrap16 = true;
    return (uint16_t)(sp + off);

  case AM_SIY:
    off = progFetch();
    io(PB(pc - 1));
    lo = rd((uint16_t)(sp + off));
    hi = rd((uint16_t)(sp + off + 1));
    io((uint16_t)(sp + off + 1));
    base = ((uint32_t)dbr << 16) | lo | (hi << 8);
    return (base + y) & 0xFFFFFF;
  }

  // Not a memory mode: the table and step() disagree?
  return 0;
}

uint16_t Cpu816::readOperand(uint8_t mode, bool wide)
{
  uint16_t v;
  if (mode == AM_IMM) {
    v = progFetch();
    if (wide) v |= progFetch() << 8;
    return v;
  }
  uint32_t addr = ea(mode, ACC_R);
  v = rd(addr);
  if (wide) v |= rd(next(addr)) << 8;
  return v;
}

void Cpu816::writeOperand(uint32_t addr, uint16_t v, bool wide)
{
  wr(addr, v & 0xFF);
  if (wide) wr(next(addr), v >> 8);
}

// ---- instruction bodies ----------------------------------------------------

void Cpu816::setNZ(uint16_t v, bool wide)
{
  if (wide) {
    FLAG(F816_N, v & 0x8000);
    FLAG(F816_Z, v == 0);
  } else {
    FLAG(F816_N, v & 0x80);
    FLAG(F816_Z, (v & 0xFF) == 0);
  }
}

// Normalize every write to P
void Cpu816::setP(uint8_t p)
{
  if (emulation) p |= (F816_M | F816_X);
  flags = p;
  if (x8()) {
    x &= 0xFF;
    y &= 0xFF;
  }
}

// The accumulator's arithmetic and logic, 8 or 16 bits. Returns the new
// value for the register the instruction loads (A, X or Y); the compares
// and BIT return their register (unchanged).
uint16_t Cpu816::doALU(uint8_t op, uint16_t v, bool wide)
{
  uint16_t mask = wide ? 0xFFFF : 0xFF;
  uint16_t acc = a & mask;
  int r;
  bool c = flags & F816_C;

  switch (op) {
  case P_ORA: acc |= v; setNZ(acc, wide); return acc;
  case P_AND: acc &= v; setNZ(acc, wide); return acc;
  case P_EOR: acc ^= v; setNZ(acc, wide); return acc;
  case P_LDA:
  case P_LDX:
  case P_LDY:
    setNZ(v, wide);
    return v;

  case P_ADC:
    if (!(flags & F816_D)) {
      r = acc + v + c;
    } else if (!wide) {
      r = (acc & 0x0F) + (v & 0x0F) + c;
      if (r > 0x09) r += 0x06;
      c = r > 0x0F;
      r = (acc & 0xF0) + (v & 0xF0) + (c << 4) + (r & 0x0F);
    } else {
      r = (acc & 0x000F) + (v & 0x000F) + c;
      if (r > 0x0009) r += 0x0006;
      c = r > 0x000F;
      r = (acc & 0x00F0) + (v & 0x00F0) + (c << 4) + (r & 0x000F);
      if (r > 0x009F) r += 0x0060;
      c = r > 0x00FF;
      r = (acc & 0x0F00) + (v & 0x0F00) + (c << 8) + (r & 0x00FF);
      if (r > 0x09FF) r += 0x0600;
      c = r > 0x0FFF;
      r = (acc & 0xF000) + (v & 0xF000) + (c << 12) + (r & 0x0FFF);
    }
    if (wide) {
      FLAG(F816_V, ~(acc ^ v) & (acc ^ r) & 0x8000);
      if ((flags & F816_D) && r > 0x9FFF) r += 0x6000;
      FLAG(F816_C, r > 0xFFFF);
    } else {
      FLAG(F816_V, ~(acc ^ v) & (acc ^ r) & 0x80);
      if ((flags & F816_D) && r > 0x9F) r += 0x60;
      FLAG(F816_C, r > 0xFF);
    }
    setNZ(r & mask, wide);
    return r & mask;

  case P_SBC:
    v = ~v & mask;
    if (!(flags & F816_D)) {
      r = acc + v + c;
    } else if (!wide) {
      r = (acc & 0x0F) + (v & 0x0F) + c;
      if (r <= 0x0F) r -= 0x06;
      c = r > 0x0F;
      r = (acc & 0xF0) + (v & 0xF0) + (c << 4) + (r & 0x0F);
    } else {
      r = (acc & 0x000F) + (v & 0x000F) + c;
      if (r <= 0x000F) r -= 0x0006;
      c = r > 0x000F;
      r = (acc & 0x00F0) + (v & 0x00F0) + (c << 4) + (r & 0x000F);
      if (r <= 0x00FF) r -= 0x0060;
      c = r > 0x00FF;
      r = (acc & 0x0F00) + (v & 0x0F00) + (c << 8) + (r & 0x00FF);
      if (r <= 0x0FFF) r -= 0x0600;
      c = r > 0x0FFF;
      r = (acc & 0xF000) + (v & 0xF000) + (c << 12) + (r & 0x0FFF);
    }
    if (wide) {
      FLAG(F816_V, ~(acc ^ v) & (acc ^ r) & 0x8000);
      if ((flags & F816_D) && r <= 0xFFFF) r -= 0x6000;
      FLAG(F816_C, r > 0xFFFF);
    } else {
      FLAG(F816_V, ~(acc ^ v) & (acc ^ r) & 0x80);
      if ((flags & F816_D) && r <= 0xFF) r -= 0x60;
      FLAG(F816_C, r > 0xFF);
    }
    setNZ(r & mask, wide);
    return r & mask;
  }
  return acc;
}

// Compares: register minus operand, flags only
static inline void compare816(uint8_t &flags, uint16_t reg, uint16_t v, bool wide)
{
  uint16_t mask = wide ? 0xFFFF : 0xFF;
  reg &= mask;
  uint16_t r = (reg - v) & mask;
  FLAG(F816_C, reg >= v);
  FLAG(F816_Z, r == 0);
  FLAG(F816_N, r & (wide ? 0x8000 : 0x80));
}

// The read-modify-write bodies (TSB and TRB are in step(): their flag
// comes from A, not the result)
uint16_t Cpu816::doRMW(uint8_t op, uint16_t v, bool wide)
{
  uint16_t mask = wide ? 0xFFFF : 0xFF;
  uint16_t top = wide ? 0x8000 : 0x80;
  uint16_t r = v;
  switch (op) {
  case P_ASL:
    FLAG(F816_C, v & top);
    r = (v << 1) & mask;
    break;
  case P_LSR:
    FLAG(F816_C, v & 1);
    r = v >> 1;
    break;
  case P_ROL:
    r = ((v << 1) | ((flags & F816_C) ? 1 : 0)) & mask;
    FLAG(F816_C, v & top);
    break;
  case P_ROR:
    r = (v >> 1) | ((flags & F816_C) ? top : 0);
    FLAG(F816_C, v & 1);
    break;
  case P_INC:
    r = (v + 1) & mask;
    break;
  case P_DEC:
    r = (v - 1) & mask;
    break;
  }
  setNZ(r, wide);
  return r;
}

void Cpu816::branch(bool taken)
{
  int8_t off = (int8_t)progFetch();
  if (!taken) return;
  io(PB(pc - 1));
  uint16_t dest = pc + off;
  // Emulation mode keeps the 6502's extra cycle for crossing a page
  if (emulation && ((dest ^ pc) & 0xFF00))
    io(PB(pc - 1));
  pc = dest;
}

// BRK, COP and the interrupt lines: push, then the vector
void Cpu816::interrupt(uint16_t nativeVector, uint16_t emulationVector,
                       bool fromSoftware, uint16_t pushPC)
{
  if (!emulation)
    push8(pbr);
  push8(pushPC >> 8);
  push8(pushPC & 0xFF);
  if (emulation)
    push8(fromSoftware ? (flags | F816_B) : (flags & ~F816_B));
  else
    push8(flags);
  flags |= F816_I;
  flags &= ~F816_D;
  pbr = 0;
  uint16_t v = emulation ? emulationVector : nativeVector;
  uint8_t lo = rd(v, B816_VECTOR);
  uint8_t hi = rd(v + 1, B816_VECTOR);
  pc = lo | (hi << 8);
}

uint32_t Cpu816::Run(uint32_t numSteps)
{
  uint32_t runtime = 0;
  while (runtime < numSteps)
    runtime += step();
  return runtime;
}

uint8_t Cpu816::step()
{
  cyclesThisStep = 0;

  if (stopped) {
    cycles++;
    return 1;
  }

  // An interrupt line wakes WAI whether or not I masks it; a masked IRQ
  // continues with the next instruction
  if (waiting) {
    if (!nmiPending && !irqPending) {
      cycles++;
      return 1;
    }
    waiting = false;
  }

  if (nmiPending || (irqPending && !(flags & F816_I))) {
    // The opcode fetch then an internal cycle
    rd(PB(pc), B816_IO);
    io(PB(pc));
    if (nmiPending) {
      nmiPending = false;
      interrupt(V_NMI_N, V_NMI_E, false, pc);
    } else {
      interrupt(V_IRQ_N, V_IRQ_E, false, pc);
    }
    return cyclesThisStep;
  }

  uint8_t opc = opFetch();
  optype816_t o = opcodes816[opc];
  bool mw = !m8();   // 16-bit accumulator and memory
  bool xw = !x8();   // 16-bit index registers

  switch (o.op) {
  // -- loads, logic and arithmetic --
  case P_ORA: case P_AND: case P_EOR: case P_ADC: case P_SBC: case P_LDA: {
    uint16_t v = readOperand(o.mode, mw);
    uint16_t r = doALU(o.op, v, mw);
    a = mw ? r : ((a & 0xFF00) | (r & 0xFF));
    break;
  }
  case P_LDX:
    x = doALU(P_LDX, readOperand(o.mode, xw), xw);
    break;
  case P_LDY:
    y = doALU(P_LDY, readOperand(o.mode, xw), xw);
    break;
  case P_CMP:
    compare816(flags, a, readOperand(o.mode, mw), mw);
    break;
  case P_CPX:
    compare816(flags, x, readOperand(o.mode, xw), xw);
    break;
  case P_CPY:
    compare816(flags, y, readOperand(o.mode, xw), xw);
    break;
  case P_BIT: {
    uint16_t v = readOperand(o.mode, mw);
    uint16_t acc = a & (mw ? 0xFFFF : 0xFF);
    FLAG(F816_Z, (acc & v) == 0);
    // BIT # sets only Z
    if (o.mode != AM_IMM) {
      FLAG(F816_N, v & (mw ? 0x8000 : 0x80));
      FLAG(F816_V, v & (mw ? 0x4000 : 0x40));
    }
    break;
  }

  // -- stores --
  case P_STA: writeOperand(ea(o.mode, ACC_W), a, mw); break;
  case P_STX: writeOperand(ea(o.mode, ACC_W), x, xw); break;
  case P_STY: writeOperand(ea(o.mode, ACC_W), y, xw); break;
  case P_STZ: writeOperand(ea(o.mode, ACC_W), 0, mw); break;

  // -- read-modify-write --
  case P_ASL: case P_LSR: case P_ROL: case P_ROR: case P_INC: case P_DEC:
  case P_TSB: case P_TRB: {
    if (o.mode == AM_ACC) {
      io(PB(pc));
      uint16_t r = doRMW(o.op, a & (mw ? 0xFFFF : 0xFF), mw);
      a = mw ? r : ((a & 0xFF00) | (r & 0xFF));
      break;
    }
    uint32_t addr = ea(o.mode, ACC_RMW);
    uint16_t v = rd(addr, B816_DATA | B816_MLB);
    uint32_t last = addr;
    if (mw) {
      last = next(addr);
      v |= rd(last, B816_DATA | B816_MLB) << 8;
    }
    // The modify cycle: emulation mode writes the old byte back, as the
    // NMOS 6502 did, with VDA low
    if (emulation)
      wr(last, v & 0xFF, B816_MLB);
    else
      rd(last, B816_MLB);
    uint16_t r;
    if (o.op == P_TSB || o.op == P_TRB) {
      uint16_t acc = a & (mw ? 0xFFFF : 0xFF);
      FLAG(F816_Z, (acc & v) == 0);
      r = (o.op == P_TSB) ? (v | acc) : (v & ~acc);
    } else {
      r = doRMW(o.op, v, mw);
    }
    if (mw)
      wr(last, r >> 8, B816_DATA | B816_MLB);
    wr(addr, r & 0xFF, B816_DATA | B816_MLB);
    break;
  }

  // -- index registers --
  case P_INX: io(PB(pc)); x = (x + 1) & (xw ? 0xFFFF : 0xFF); setNZ(x, xw); break;
  case P_INY: io(PB(pc)); y = (y + 1) & (xw ? 0xFFFF : 0xFF); setNZ(y, xw); break;
  case P_DEX: io(PB(pc)); x = (x - 1) & (xw ? 0xFFFF : 0xFF); setNZ(x, xw); break;
  case P_DEY: io(PB(pc)); y = (y - 1) & (xw ? 0xFFFF : 0xFF); setNZ(y, xw); break;

  // -- transfers --
  case P_TAX: io(PB(pc)); x = a & (xw ? 0xFFFF : 0xFF); setNZ(x, xw); break;
  case P_TAY: io(PB(pc)); y = a & (xw ? 0xFFFF : 0xFF); setNZ(y, xw); break;
  case P_TXY: io(PB(pc)); y = x; setNZ(y, xw); break;
  case P_TYX: io(PB(pc)); x = y; setNZ(x, xw); break;
  case P_TSX: io(PB(pc)); x = sp & (xw ? 0xFFFF : 0xFF); setNZ(x, xw); break;
  case P_TXA:
    io(PB(pc));
    a = mw ? x : ((a & 0xFF00) | (x & 0xFF));
    setNZ(a, mw);
    break;
  case P_TYA:
    io(PB(pc));
    a = mw ? y : ((a & 0xFF00) | (y & 0xFF));
    setNZ(a, mw);
    break;
  case P_TXS:
    io(PB(pc));
    sp = emulation ? (0x0100 | (x & 0xFF)) : x;
    break;
  case P_TCS:
    io(PB(pc));
    sp = emulation ? (0x0100 | (a & 0xFF)) : a;
    break;
  case P_TSC: io(PB(pc)); a = sp; setNZ(a, true); break;
  case P_TCD: io(PB(pc)); d = a; setNZ(d, true); break;
  case P_TDC: io(PB(pc)); a = d; setNZ(a, true); break;
  case P_XBA:
    io(PB(pc));
    io(PB(pc));
    a = (a >> 8) | (a << 8);
    setNZ(a & 0xFF, false);
    break;

  // -- flags --
  case P_CLC: io(PB(pc)); flags &= ~F816_C; break;
  case P_SEC: io(PB(pc)); flags |= F816_C; break;
  case P_CLI: io(PB(pc)); flags &= ~F816_I; break;
  case P_SEI: io(PB(pc)); flags |= F816_I; break;
  case P_CLD: io(PB(pc)); flags &= ~F816_D; break;
  case P_SED: io(PB(pc)); flags |= F816_D; break;
  case P_CLV: io(PB(pc)); flags &= ~F816_V; break;
  case P_REP: {
    uint8_t v = progFetch();
    io(PB(pc - 1));
    setP(flags & ~v);
    break;
  }
  case P_SEP: {
    uint8_t v = progFetch();
    io(PB(pc - 1));
    setP(flags | v);
    break;
  }
  case P_XCE: {
    io(PB(pc));
    bool c = flags & F816_C;
    FLAG(F816_C, emulation);
    emulation = c;
    if (emulation) {
      flags |= (F816_M | F816_X);
      sp = 0x0100 | (sp & 0xFF);
    }
    setP(flags);
    break;
  }

  // -- branches and jumps --
  case P_BPL: branch(!(flags & F816_N)); break;
  case P_BMI: branch(flags & F816_N); break;
  case P_BVC: branch(!(flags & F816_V)); break;
  case P_BVS: branch(flags & F816_V); break;
  case P_BCC: branch(!(flags & F816_C)); break;
  case P_BCS: branch(flags & F816_C); break;
  case P_BNE: branch(!(flags & F816_Z)); break;
  case P_BEQ: branch(flags & F816_Z); break;
  case P_BRA: branch(true); break;
  case P_BRL: {
    uint8_t lo = progFetch();
    uint8_t hi = progFetch();
    io(PB(pc - 1));
    pc += (uint16_t)(lo | (hi << 8));
    break;
  }

  case P_JMP:
    if (o.mode == AM_ABS) {
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      pc = lo | (hi << 8);
    } else if (o.mode == AM_ABI) {
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      uint16_t aa = lo | (hi << 8);
      lo = rd(aa);
      hi = rd((uint16_t)(aa + 1));
      pc = lo | (hi << 8);
    } else { // AM_AIX
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      io(PB(pc - 1));
      uint16_t aa = (lo | (hi << 8)) + x;
      lo = rd(PB(aa));
      hi = rd(PB(aa + 1));
      pc = lo | (hi << 8);
    }
    break;

  case P_JML:
    if (o.mode == AM_ABL) {
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      uint8_t bank = progFetch();
      pc = lo | (hi << 8);
      pbr = bank;
    } else { // AM_AIL
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      uint16_t aa = lo | (hi << 8);
      lo = rd(aa);
      hi = rd((uint16_t)(aa + 1));
      uint8_t bank = rd((uint16_t)(aa + 2));
      pc = lo | (hi << 8);
      pbr = bank;
    }
    break;

  case P_JSR:
    if (o.mode == AM_ABS) {
      uint8_t lo = progFetch();
      uint8_t hi = progFetch();
      io(PB(pc - 1));
      uint16_t ret = pc - 1;
      push8(ret >> 8);
      push8(ret & 0xFF);
      pc = lo | (hi << 8);
    } else { // AM_AIX: pushes before it has the whole address
      uint8_t lo = progFetch();
      pushN8(pc >> 8);
      pushN8(pc & 0xFF);
      uint8_t hi = progFetch();
      io(PB(pc - 1));
      uint16_t aa = (lo | (hi << 8)) + x;
      lo = rd(PB(aa));
      hi = rd(PB(aa + 1));
      pc = lo | (hi << 8);
      fixStack();
    }
    break;

  case P_JSL: {
    uint8_t lo = progFetch();
    uint8_t hi = progFetch();
    pushN8(pbr);
    io((uint16_t)(sp + 1));
    uint8_t bank = progFetch();
    uint16_t ret = pc - 1;
    pushN8(ret >> 8);
    pushN8(ret & 0xFF);
    pc = lo | (hi << 8);
    pbr = bank;
    fixStack();
    break;
  }

  case P_RTS: {
    io(PB(pc));
    io(PB(pc));
    uint8_t lo = pull8();
    uint8_t hi = pull8();
    io(sp);
    pc = (lo | (hi << 8)) + 1;
    break;
  }
  case P_RTL: {
    io(PB(pc));
    io(PB(pc));
    uint8_t lo = pullN8();
    uint8_t hi = pullN8();
    uint8_t bank = pullN8();
    pc = (lo | (hi << 8)) + 1;
    pbr = bank;
    fixStack();
    break;
  }
  case P_RTI: {
    io(PB(pc));
    io(PB(pc));
    // The new P takes effect at the end: the M and X lines keep the old
    // widths through the pulls that follow it
    uint8_t p = pull8();
    uint8_t lo = pull8();
    uint8_t hi = pull8();
    pc = lo | (hi << 8);
    if (!emulation)
      pbr = pull8();
    setP(p);
    break;
  }

  case P_BRK:
    progFetch();
    interrupt(V_BRK_N, V_IRQ_E, true, pc);
    break;
  case P_COP:
    progFetch();
    interrupt(V_COP_N, V_COP_E, true, pc);
    break;

  // -- the stack --
  case P_PHA:
    io(PB(pc));
    if (mw) push8(a >> 8);
    push8(a & 0xFF);
    break;
  case P_PHX:
    io(PB(pc));
    if (xw) push8(x >> 8);
    push8(x & 0xFF);
    break;
  case P_PHY:
    io(PB(pc));
    if (xw) push8(y >> 8);
    push8(y & 0xFF);
    break;
  case P_PHP: io(PB(pc)); push8(flags); break;
  case P_PHB: io(PB(pc)); push8(dbr); break;
  case P_PHK: io(PB(pc)); push8(pbr); break;
  case P_PHD:
    io(PB(pc));
    pushN8(d >> 8);
    pushN8(d & 0xFF);
    fixStack();
    break;

  case P_PLA: {
    io(PB(pc));
    io(PB(pc));
    uint16_t v = pull8();
    if (mw) v |= pull8() << 8;
    a = mw ? v : ((a & 0xFF00) | v);
    setNZ(v, mw);
    break;
  }
  case P_PLX: {
    io(PB(pc));
    io(PB(pc));
    uint16_t v = pull8();
    if (xw) v |= pull8() << 8;
    x = v;
    setNZ(v, xw);
    break;
  }
  case P_PLY: {
    io(PB(pc));
    io(PB(pc));
    uint16_t v = pull8();
    if (xw) v |= pull8() << 8;
    y = v;
    setNZ(v, xw);
    break;
  }
  case P_PLP:
    io(PB(pc));
    io(PB(pc));
    setP(pull8());
    break;
  case P_PLB:
    io(PB(pc));
    io(PB(pc));
    dbr = pullN8();
    setNZ(dbr, false);
    fixStack();
    break;
  case P_PLD: {
    io(PB(pc));
    io(PB(pc));
    uint16_t v = pullN8();
    v |= pullN8() << 8;
    d = v;
    setNZ(d, true);
    fixStack();
    break;
  }

  case P_PEA: {
    uint8_t lo = progFetch();
    uint8_t hi = progFetch();
    pushN8(hi);
    pushN8(lo);
    fixStack();
    break;
  }
  case P_PEI: {
    uint8_t off = progFetch();
    directPenalty(pc - 1);
    // A 65816 instruction: its pointer doesn't wrap at the page, even
    // in emulation mode with DL = 0
    uint8_t lo = rd(directN(off));
    uint8_t hi = rd(directN(off + 1));
    pushN8(hi);
    pushN8(lo);
    fixStack();
    break;
  }
  case P_PER: {
    uint8_t lo = progFetch();
    uint8_t hi = progFetch();
    io(PB(pc - 1));
    uint16_t v = pc + (uint16_t)(lo | (hi << 8));
    pushN8(v >> 8);
    pushN8(v & 0xFF);
    fixStack();
    break;
  }

  // -- block moves: one byte a step, refetching the instruction --
  case P_MVN:
  case P_MVP: {
    uint8_t dst = progFetch();
    uint8_t src = progFetch();
    dbr = dst;
    uint8_t v = rd(((uint32_t)src << 16) | x);
    uint32_t to = ((uint32_t)dst << 16) | y;
    wr(to, v);
    io(to);
    io(to);
    uint16_t mask = xw ? 0xFFFF : 0xFF;
    if (o.op == P_MVN) {
      x = (x + 1) & mask;
      y = (y + 1) & mask;
    } else {
      x = (x - 1) & mask;
      y = (y - 1) & mask;
    }
    a--;
    if (a != 0xFFFF)
      pc -= 3;
    break;
  }

  // -- the rest --
  case P_NOP: io(PB(pc)); break;
  case P_WDM:
    // A reserved two-byte NOP. Its second byte goes by as an internal
    // cycle, not an operand fetch.
    io(PB(pc));
    pc++;
    break;
  case P_WAI:
    io(PB(pc));
    io(PB(pc));
    waiting = true;
    break;
  case P_STP:
    io(PB(pc));
    io(PB(pc));
    stopped = true;
    break;
  }

  return cyclesThisStep;
}
