#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "cpu816.h"
#include "iigs/gsmmu.h"
#include "apple/uthernet2.h"

static GSMMU mmu;
static GSSlotBus slotBus(&mmu);
static Uthernet2 card(&slotBus);
static int failures = 0;

static void checkByte(const char *what, uint8_t got, uint8_t want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: $%02X, wanted $%02X\n", what, got, want);
    failures++;
  }
}

static uint8_t io(uint8_t reg)
{
  return mmu.read(0xE0C000 | reg, B816_DATA);
}

static void setIO(uint8_t reg, uint8_t v)
{
  mmu.write(0xE0C000 | reg, v, B816_DATA);
}

// The card's register at W5100 address a, via slot n
static uint8_t w5100Read(uint8_t n, uint16_t a)
{
  uint8_t base = (uint8_t)(0x80 + n * 16);
  setIO(base + 1, a >> 8);
  setIO(base + 2, a & 0xFF);
  return io(base + 3);
}

static void w5100Write(uint8_t n, uint16_t a, uint8_t v)
{
  uint8_t base = (uint8_t)(0x80 + n * 16);
  setIO(base + 1, a >> 8);
  setIO(base + 2, a & 0xFF);
  setIO(base + 3, v);
}

int main()
{
  // Slot 3: always the card's I/O, whatever $C02D says
  mmu.insertCard(3, &card);
  setIO(0x2D, 0x00);
  checkByte("slot 3: RTR reads its reset value's high byte", w5100Read(3, 0x0017), 0x07);
  checkByte("slot 3: and its low byte", w5100Read(3, 0x0018), 0xD0);
  w5100Write(3, 0x0001, 0x5A);   // the gateway address's first byte
  checkByte("slot 3: a register written reads back", w5100Read(3, 0x0001), 0x5A);
  checkByte("slot 3: the registers mirror every 4 bytes", io(0xB7), 0x5A);
  mmu.insertCard(3, NULL);

  // Slot 1: $C02D bit 1 set
  card.Reset();
  mmu.insertCard(1, &card);
  setIO(0x2D, 0x00);
  w5100Write(1, 0x0001, 0xA5);   // goes to the built-in port, not the card
  setIO(0x2D, 0x02);
  checkByte("slot 1, built in: the write didn't reach the card", w5100Read(1, 0x0001), 0x00);
  w5100Write(1, 0x0001, 0xA5);
  checkByte("slot 1, \"Your Card\": a register written reads back", w5100Read(1, 0x0001), 0xA5);
  checkByte("slot 1, \"Your Card\": RTR", w5100Read(1, 0x0017), 0x07);

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
