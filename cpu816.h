#ifndef __CPU816_H
#define __CPU816_H

#include <stdlib.h>
#include <stdint.h>

// Major difference from cpu.cpp: every bus cycle must go through the bus,
// including internal ones, each marked with the cycle's VDA/VPA/VPB/MLB
// lines. The 65C02 core skips all that and counts cycles from  a table but
// the 65816 needs internal cycle handling as it puts arbitrary addresses
// on the bus (cf. W65C816S data sheet, section 8.5).

// Types of cycles: the W65C816S's VDA, VPA, VPB and MLB outputs. A cycle
// with neither VDA nor VPA is internal ("IO" in the data sheet):
// its address is on the bus but nothing answers
#define B816_VDA 0x01   // valid data address
#define B816_VPA 0x02   // valid program address
#define B816_VPB 0x04   // vector pull
#define B816_MLB 0x08   // memory lock (the read-modify-write cycles)

#define B816_IO     0
#define B816_OPCODE (B816_VDA | B816_VPA)
#define B816_PROG   B816_VPA
#define B816_DATA   B816_VDA
#define B816_VECTOR (B816_VDA | B816_VPB)

class Bus816 {
 public:
  virtual ~Bus816() {}

  // One bus cycle each. 'addr' is 24 bits. An internal cycle is a read
  // of kind B816_IO - its value is ignored. In emulation mode a
  // read-modify-write instruction writes the unmodified byte back on its
  // modify cycle (as an NMOS 6502 does) but with VDA low: that's a
  // write of kind B816_MLB.
  virtual uint8_t read(uint32_t addr, uint8_t kind) = 0;
  virtual void write(uint32_t addr, uint8_t val, uint8_t kind) = 0;
};

// Processor status bits. M and X are the native-mode width flags; in
// emulation mode bit 4 is B and bit 5 always reads 1.
#define F816_N (1<<7)
#define F816_V (1<<6)
#define F816_M (1<<5)
#define F816_X (1<<4)
#define F816_B (1<<4)
#define F816_D (1<<3)
#define F816_I (1<<2)
#define F816_Z (1<<1)
#define F816_C (1<<0)

// IRQ sources, as for the 65C02 (see Cpu::assertIrq). Wider, because a
// IIgs has more of them.
#define IRQ816SRC_OTHER 0x0001

class Cpu816 {
 public:
  Cpu816();
  ~Cpu816();

  bool Serialize(int8_t fd);
  bool Deserialize(int8_t fd);

  void SetBus(Bus816 *b) { bus = b; }

  // Cold start
  void Reset();
  void rst();

  // Interrupt lines. IRQ is level-triggered and wired-OR; NMI is
  // edge-triggered. Both are handled at the next instruction boundary
  void assertIrq(uint16_t source = IRQ816SRC_OTHER);
  void deassertIrq(uint16_t source = IRQ816SRC_OTHER);
  void triggerNmi();

  // Runs instructions until at least numSteps cycles have passed
  uint32_t Run(uint32_t numSteps);
  // Runs one instruction (or takes one interrupt) and returns its
  // cycle count. MVN and MVP move one byte per step and leave PC
  // until the count runs out. A stopped (STP) or waiting (WAI)
  // processor runs one idle cycle and returns 1.
  uint8_t step();

  // Width of the accumulator and of the index registers
  bool m8() { return emulation || (flags & F816_M); }
  bool x8() { return emulation || (flags & F816_X); }

  // Force the registers into the current mode: in emulation mode the
  // stack is on page 1 and M and X are set; with 8-bit index
  // registers their high bytes are 0. For anything that loads
  // registers from outside normal operation.
  void normalize();

 public:
  uint16_t pc;
  uint8_t pbr;       // program bank
  uint8_t dbr;       // data bank
  uint16_t d;        // direct page
  uint16_t sp;
  uint16_t a;        // C: B is the high byte, A the low
  uint16_t x;
  uint16_t y;
  uint8_t flags;
  bool emulation;    // E

  bool waiting;      // WAI: until an interrupt line falls
  bool stopped;      // STP: until RESET

  int64_t cycles;

  bool irqPending;
  uint16_t irqSources;
  bool nmiPending;

 protected:
  uint8_t cyclesThisStep;    // bus cycles in the step being run

  // The bus, one cycle each
  uint8_t opFetch();                 // VDA+VPA at PBR:PC, PC++
  uint8_t progFetch();               // VPA at PBR:PC, PC++
  void io(uint32_t addr);            // an internal cycle
  uint8_t rd(uint32_t addr, uint8_t kind = B816_DATA);
  void wr(uint32_t addr, uint8_t v, uint8_t kind = B816_DATA);

  // Stack, one byte each. The "N" forms don't wrap at page 1 in
  // emulation mode: the instructions the 65816 added (PEA, PEI, PER, PHD,
  // PLD, PLB, JSL, RTL, JSR (a,X)) address the stack with all 16 bits
  // and only put S back on page 1 at the end.
  void push8(uint8_t v);
  uint8_t pull8();
  void pushN8(uint8_t v);
  uint8_t pullN8();
  void fixStack();

  // Direct page: wraps within the page in emulation mode with DL = 0,
  // like the 6502's zero page. readDirectN never wraps ([dp]).
  uint32_t direct(uint16_t offset);
  uint32_t directN(uint16_t offset);
  void directPenalty(uint16_t pcOfOperand);

  // Effective addresses. Each runs its own cycles, and sets 'wrap16'
  // if the second byte of a 16-bit operand wraps within bank 0
  // (direct page and stack) rather than carrying into the next bank.
  uint32_t ea(uint8_t mode, uint8_t access);
  bool wrap16;
  uint32_t next(uint32_t addr);

  // Operands, 8 or 16 bits
  uint16_t readOperand(uint8_t mode, bool wide);
  void writeOperand(uint32_t addr, uint16_t v, bool wide);

  // Instruction bodies
  void setNZ(uint16_t v, bool wide);
  void setP(uint8_t p);
  uint16_t doALU(uint8_t op, uint16_t v, bool wide);
  uint16_t doRMW(uint8_t op, uint16_t v, bool wide);
  void branch(bool taken);
  void interrupt(uint16_t nativeVector, uint16_t emulationVector,
                 bool fromSoftware, uint16_t pushPC);

  Bus816 *bus;
};

#endif
