// test-gsrtc: the IIgs's clock chip and its battery RAM.
//
// Runs ROM-less. We talk to the chip through CLOCKDATA ($C033) and
// CLOCKCTL ($C034) the way ROM 3 does (see iigs/gsrtc.h), and check the
// seconds, battery RAM, the write-protect register, the control bits,
// and that the border color in CLOCKCTL's low nibble is left alone.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "iigs/gsmmu.h"
#include "iigs/gsbram.h"

static GSMMU mmu;
static int failures = 0;
static int unhandled = 0;
static uint8_t lastUnhandled = 0;

static void check(const char *what, bool ok)
{
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static void checkByte(const char *what, uint8_t got, uint8_t want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: $%02X, wanted $%02X\n", what, got, want);
    failures++;
  }
}

static void checkLong(const char *what, uint32_t got, uint32_t want)
{
  if (got == want) {
    printf("ok   %s\n", what);
  } else {
    printf("FAIL %s: $%08X, wanted $%08X\n", what, got, want);
    failures++;
  }
}

static void logRTC(uint8_t cmd)
{
  unhandled++;
  lastUnhandled = cmd;
}

static uint8_t io(uint8_t reg)
{
  return mmu.read(0xE0C000 | reg, B816_DATA);
}

static void setIO(uint8_t reg, uint8_t v)
{
  mmu.write(0xE0C000 | reg, v, B816_DATA);
}

// One byte each way, keeping the border color as the ROM does
static void send(uint8_t b)
{
  setIO(0x33, b);
  setIO(0x34, (io(0x34) & 0x0F) | RTC_START | RTC_SELECT);
}

static uint8_t recv()
{
  setIO(0x34, (io(0x34) & 0x0F) | RTC_START | RTC_READ | RTC_SELECT);
  return io(0x33);
}

static void endTx()
{
  setIO(0x34, io(0x34) & 0x0F);
}

static uint8_t readSecondsByte(int n)
{
  send(0x81 | (n << 2));
  uint8_t v = recv();
  endTx();
  return v;
}

static uint32_t readSeconds()
{
  uint32_t s = 0;
  for (int n = 0; n < 4; n++)
    s |= (uint32_t)readSecondsByte(n) << (8 * n);
  return s;
}

static void writeSeconds(uint32_t s)
{
  for (int n = 0; n < 4; n++) {
    send(0x01 | (n << 2));
    send(s >> (8 * n));
    endTx();
  }
}

static uint8_t readBram(uint8_t a)
{
  send(0xB8 | (a >> 5));
  send((a & 0x1F) << 2);
  uint8_t v = recv();
  endTx();
  return v;
}

static void writeBram(uint8_t a, uint8_t v)
{
  send(0x38 | (a >> 5));
  send((a & 0x1F) << 2);
  send(v);
  endTx();
}

static void setWriteProtect(bool on)
{
  send(0x37);    // what ROM 3 uses
  send(on ? 0x80 : 0x00);
  endTx();
}

static void testPowerOn()
{
  check("power-on: battery RAM is set to the ROM's defaults",
        !memcmp(mmu.rtc.bram, gsDefaultBram, 256));
  checkByte("power-on: CLOCKCTL", io(0x34), 0x00);
  check("power-on: not write protected", !mmu.rtc.writeProtect);

  // The host clock, counted from 1904 in local time
  mmu.rtc.testNow = -1;
  time_t t = time(NULL);
  int64_t want = (int64_t)t + 2082844800LL;
  int64_t got = mmu.rtc.hostSeconds();
  check("host time: within 14 hours of UTC, counted from 1904",
        got >= want - 14 * 3600 && got <= want + 14 * 3600);
  struct tm lt;
  localtime_r(&t, &lt);
  check("host time: in local time",
        got - want >= lt.tm_gmtoff && got - want <= lt.tm_gmtoff + 2);
}

static void testSeconds()
{
  mmu.rtc.testNow = 3000000000LL;
  mmu.rtc.setSeconds(0x12345678);
  checkByte("seconds: byte 0", readSecondsByte(0), 0x78);
  checkByte("seconds: byte 1", readSecondsByte(1), 0x56);
  checkByte("seconds: byte 2", readSecondsByte(2), 0x34);
  checkByte("seconds: byte 3", readSecondsByte(3), 0x12);

  mmu.rtc.testNow += 5;
  checkLong("seconds: the clock runs with the host", readSeconds(), 0x1234567D);

  writeSeconds(0xA1B2C3D4);
  checkLong("seconds: written", readSeconds(), 0xA1B2C3D4);
  mmu.rtc.testNow += 61;
  checkLong("seconds: and still running", readSeconds(), 0xA1B2C3D4 + 61);

  // One byte at a time, as the ROM writes them
  uint32_t s = readSeconds();
  send(0x09);
  send(0x00);
  endTx();
  checkLong("seconds: just byte 2 written", readSeconds(), s & 0xFF00FFFF);
}

static void testBram()
{
  // Addresses that need every bit of both address bytes
  static const uint8_t addrs[] = { 0x00, 0x01, 0x1F, 0x20, 0x7E, 0xA5, 0xE0, 0xFF };
  for (size_t i = 0; i < sizeof(addrs); i++)
    writeBram(addrs[i], 0x5A ^ addrs[i] ^ (uint8_t)(i * 17));
  bool ok = true;
  for (size_t i = 0; i < sizeof(addrs); i++) {
    uint8_t want = 0x5A ^ addrs[i] ^ (uint8_t)(i * 17);
    if (readBram(addrs[i]) != want || mmu.rtc.bram[addrs[i]] != want) {
      printf("     address $%02X: $%02X, wanted $%02X\n", addrs[i],
             mmu.rtc.bram[addrs[i]], want);
      ok = false;
    }
  }
  check("battery RAM: written and read back at 8 addresses", ok);

  int changed = 0;
  for (int a = 0; a < 256; a++) {
    bool written = false;
    for (size_t i = 0; i < sizeof(addrs); i++)
      if (addrs[i] == a) written = true;
    if (!written && mmu.rtc.bram[a] != gsDefaultBram[a]) changed++;
  }
  check("battery RAM: nothing else changed", changed == 0);
}

static void testSlotSetting()
{
  uint8_t b[256];
  memcpy(b, gsDefaultBram, 256);
  gsBramChecksum(b);
  check("battery RAM: the checksum of the defaults is the ROM's", !memcmp(b, gsDefaultBram, 256));
  gsBramSetSlot(b, 1, GSBRAM_YOURCARD);
  check("battery RAM: slot 1 is set at $21 and $58", b[0x21] == 1 && b[0x58] == 1);
  uint16_t s = b[252] | (b[253] << 8), c = b[254] | (b[255] << 8);
  check("battery RAM: and its checksum changes, with its complement", s != 0x2D36 && (s ^ 0xAAAA) == c);
}

static void testWriteProtect()
{
  mmu.rtc.testNow = 3000000000LL;
  mmu.rtc.setSeconds(1000);
  writeBram(0x40, 0x11);

  setWriteProtect(true);
  check("write protect: on", mmu.rtc.writeProtect);
  writeBram(0x40, 0x22);
  checkByte("write protect: battery RAM unchanged", readBram(0x40), 0x11);
  writeSeconds(2000);
  checkLong("write protect: seconds unchanged", readSeconds(), 1000);

  setWriteProtect(false);
  check("write protect: off", !mmu.rtc.writeProtect);
  writeBram(0x40, 0x33);
  checkByte("write protect: battery RAM written again", readBram(0x40), 0x33);

  // We take $35 to be the same register (see gsrtc.h)
  send(0x35);
  send(0x80);
  endTx();
  check("write protect: $35 works too", mmu.rtc.writeProtect);
  setWriteProtect(false);
}

static void testControl()
{
  setIO(0x34, 0x0B);
  checkByte("control: just the border", io(0x34), 0x0B);
  checkByte("control: the border register", mmu.border, 0x0B);

  setIO(0x33, 0xB8);
  setIO(0x34, 0x0B | RTC_START | RTC_SELECT);
  checkByte("control: the start bit reads 0 when it's done", io(0x34),
            0x0B | RTC_SELECT);
  setIO(0x34, 0x0B | RTC_START | RTC_READ | RTC_SELECT);
  checkByte("control: after a read", io(0x34), 0x0B | RTC_READ | RTC_SELECT);
  endTx();
  checkByte("control: deselected", io(0x34), 0x0B);

  // Deselecting partway through starts over with a new command
  mmu.rtc.testNow = 3000000000LL;
  mmu.rtc.setSeconds(0xCAFEF00D);
  send(0xB8);
  endTx();
  checkByte("control: a new command after a deselect", readSecondsByte(0), 0x0D);

  // A transfer the wrong way does nothing
  send(0x81);
  send(0x99);
  checkByte("control: a write in a read is ignored", recv(), 0x0D);
  endTx();
  writeBram(0x50, 0x44);
  send(0x38 | (0x50 >> 5));
  send((0x50 & 0x1F) << 2);
  checkByte("control: a read in a write leaves CLOCKDATA alone", recv(),
            (0x50 & 0x1F) << 2);
  checkByte("control: and the battery RAM", mmu.rtc.bram[0x50], 0x44);
  send(0x55);
  endTx();
  checkByte("control: the write after it still lands", mmu.rtc.bram[0x50], 0x55);

  // Just one data byte for each command
  send(0x38 | (0x51 >> 5));
  send((0x51 & 0x1F) << 2);
  send(0x66);
  send(0x77);
  endTx();
  checkByte("control: just the first data byte", mmu.rtc.bram[0x51], 0x66);
  checkByte("control: and not the next address", mmu.rtc.bram[0x52],
            gsDefaultBram[0x52]);
  setIO(0x34, 0);
}

static void testReset()
{
  mmu.rtc.testNow = 3000000000LL;
  mmu.rtc.setSeconds(0x01020304);
  writeBram(0x60, 0x99);
  send(0xB8);
  mmu.Reset();
  checkByte("reset: CLOCKCTL", io(0x34), 0x00);
  checkByte("reset: battery RAM kept", readBram(0x60), 0x99);
  checkLong("reset: the time kept", readSeconds(), 0x01020304);
}

static void testUnhandled()
{
  mmu.rtc.unhandledCommand = logRTC;
  unhandled = 0;
  uint8_t b0 = mmu.rtc.bram[0];
  send(0x41);    // short battery RAM, address 0
  send(0x12);
  endTx();
  check("unhandled: reported", unhandled == 1 && lastUnhandled == 0x41);
  checkByte("unhandled: battery RAM unchanged", mmu.rtc.bram[0], b0);
  unhandled = 0;
  readSeconds();
  writeBram(0x61, 1);
  send(0x31);    // the test register, as ROM 3 writes it
  send(0x00);
  endTx();
  check("unhandled: nothing else reported", unhandled == 0);
}

int main()
{
  testPowerOn();
  testSeconds();
  testBram();
  testSlotSetting();
  testWriteProtect();
  testControl();
  testReset();
  testUnhandled();

  if (failures) {
    printf("%d FAILED\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
