// test-gsprinter: the IIgs's printer port. Three parts:
//
// 1. The SCC (iigs/scc8530.cpp): its WR0 register pointer, the status
//    bits in RR0, and bytes going to and from the device.
// 2. The ImageWriter II (apple/imagewriter.cpp): text, line spacing,
//    the left margin, graphics (bit order and column pitch),
//    repeats, and its ID string.
// 3. With a ROM 3 image (ROM=, as test-gsrom): the firmware's PR#1,
//    sending a PRINT through the SCC to a printer.
//
//   make test-gsprinter [ROM=/path/to/rom3.bin]

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

#include "cpu816.h"
#include "globals.h"
#include "physicalprinter.h"
#include "serialdevice.h"
#include "iigs/gsmmu.h"
#include "apple/imagewriter.h"

static int failures = 0;

static void check(const char *what, bool ok)
{
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok)
    failures++;
}

// What reached the "paper": each line of dots, and each paper move
class CapturePrinter : public PhysicalPrinter {
 public:
  std::vector<std::vector<uint8_t> > lines;
  std::vector<int> moves;
  virtual void addLine(uint8_t *rowOfBits) {
    lines.push_back(std::vector<uint8_t>(rowOfBits, rowOfBits + 120 * 9));
  }
  virtual void update() {}
  virtual void moveDownPixels(uint8_t p) { moves.push_back(p); }
  bool dot(size_t line, int x, int row) {
    if (line >= lines.size())
      return false;
    return lines[line][row * 120 + x / 8] & (0x80 >> (x % 8));
  }
  int dotsInRow(size_t line, int row, int from, int to) {
    int n = 0;
    for (int x = from; x < to; x++)
      if (dot(line, x, row)) n++;
    return n;
  }
};
PhysicalPrinter *g_printer = NULL;

class CaptureDevice : public SerialDevice {
 public:
  std::string got;
  std::string reply;
  bool isReady = true;
  virtual void receive(uint8_t b) { got.push_back((char)b); }
  virtual int send() {
    if (reply.empty()) return -1;
    int c = (uint8_t)reply[0];
    reply.erase(0, 1);
    return c;
  }
  virtual bool ready() { return isReady; }
};

static void feed(ImageWriter &iw, const char *s, size_t n = 0)
{
  if (!n) n = strlen(s);
  for (size_t i = 0; i < n; i++)
    iw.input((uint8_t)s[i]);
}

static void testSCC()
{
  SCC8530 scc;
  CaptureDevice dev;
  scc.attach(0, &dev);

  scc.write(0x39, 12);
  scc.write(0x39, 0x0A);
  scc.write(0x39, 12);
  check("SCC: WR12 reads back through RR12", scc.read(0x39) == 0x0A);
  // "Point high" (command 1) adds 8: register 4 becomes 12
  scc.write(0x39, 0x08 | 4);
  check("SCC: point high reaches RR12", scc.read(0x39) == 0x0A);

  uint8_t rr0 = scc.read(0x39);
  check("SCC: RR0 says transmit empty, CTS and DCD on a ready device",
        (rr0 & 0x2C) == 0x2C && !(rr0 & 0x01));
  dev.isReady = false;
  check("SCC: CTS and DCD drop when the device isn't ready", !(scc.read(0x39) & 0x28));
  dev.isReady = true;

  scc.write(0x3B, 0xC8);
  scc.write(0x3B, 0xC9);
  check("SCC: data written to A goes to its device", dev.got == "\xC8\xC9");
  scc.write(0x3A, 0x41);
  check("SCC: channel B's data doesn't", dev.got.size() == 2);

  // The receiver: no data flows until WR3 turns it on
  dev.reply = "IW";
  check("SCC: receiver off, nothing waiting", !(scc.read(0x39) & 0x01));
  scc.write(0x39, 3);
  scc.write(0x39, 0xC1);
  check("SCC: receiver on, a byte waiting", scc.read(0x39) & 0x01);
  check("SCC: RR8 is the byte", scc.read(0x3B) == 'I' && scc.read(0x3B) == 'W');
  check("SCC: and then nothing", !(scc.read(0x39) & 0x01));

  // WR9's channel A reset clears its registers
  scc.write(0x39, 9);
  scc.write(0x39, 0x80);
  scc.write(0x39, 12);
  check("SCC: WR9's A reset clears WR12", scc.read(0x39) == 0);
}

static void testImageWriter()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;

  // Text, with bit 7 set; CR then LF
  feed(iw, "\xC8\xC9\x8D\x8A");
  check("IW: one line printed, at the line feed", cap.lines.size() == 1);
  check("IW: has data, in the first two characters (24 dots at pica)",
        cap.dotsInRow(0, 1, 0, 24) > 0 && cap.dotsInRow(0, 1, 24, 960) == 0);
  check("IW: a 1/6\" line feed is 12 dots", cap.moves.size() == 1 && cap.moves[0] == 12);

  // ESC T16: 16/144" is 8 dots; ESC T01 twice is one dot (the half carries)
  cap.lines.clear(); cap.moves.clear();
  feed(iw, "\x1BT16\n\x1BT01\n\n");
  check("IW: ESC T16 feeds 8 dots", cap.moves.size() >= 1 && cap.moves[0] == 8);
  check("IW: two 1/144\" feeds make one dot", cap.moves.size() == 2 && cap.moves[1] == 1);

  // ESC L005 (a 5-column margin at pica, 60 dots), then a character
  cap.lines.clear(); cap.moves.clear();
  feed(iw, "\x1BL005H\n");
  check("IW: ESC L005 starts the line 60 dots in",
        cap.dotsInRow(0, 1, 0, 60) == 0 && cap.dotsInRow(0, 1, 60, 72) > 0);
  feed(iw, "\x1BL000\r");   // the carriage goes to the new margin at the CR

  // Graphics, ESC G0003: bit 0 is the top dot, bit 7 the bottom, all 8
  // bits used even though characters ignore bit 7; at pica, 80 dpi, a
  // column is 1.5 of our dots
  cap.lines.clear(); cap.moves.clear();
  const char gfx[] = "\x1BG0003\x01\x80\xFF\n";
  feed(iw, gfx, sizeof(gfx) - 1);
  check("IW: graphics bit 0 is the top dot", cap.dot(0, 0, 0) && !cap.dot(0, 0, 7));
  // (column 1 covers dots 1 and 2; dot 1 is shared with column 0)
  check("IW: graphics bit 7 is the bottom dot", cap.dot(0, 2, 7) && !cap.dot(0, 2, 0));
  int full = 0;
  for (int r = 0; r < 8; r++) full += cap.dot(0, 3, r);
  check("IW: $FF is the whole column, at 1.5 dots a column", full == 8);
  check("IW: nothing printed after the three columns", cap.dotsInRow(0, 0, 6, 960) == 0);

  // ESC V0010 c: ten copies of a column, and the next byte is text again
  cap.lines.clear(); cap.moves.clear();
  feed(iw, "\x1Bq\x1BV0010\x01X\n");   // 15 cpi: 120 dpi
  check("IW: ESC V0010 is ten columns at 120 dpi", cap.dotsInRow(0, 0, 0, 10) == 10 &&
        !cap.dot(0, 10, 0));
  check("IW: the byte after the repeat is a character", cap.dotsInRow(0, 1, 10, 960) > 0);
  feed(iw, "\x1BN");

  // An ID request/reply
  feed(iw, "\x1B?");
  std::string id;
  for (int c; (c = iw.send()) >= 0;)
    id.push_back((char)c);
  check("IW: ESC ? answers IW10", id == "IW10");

  // Parameters don't lose step: ESC D and ESC Z take two raw bytes each
  // and ESC D with A-8 makes CR feed a line
  cap.lines.clear(); cap.moves.clear();
  const char sw[] = "\x1B" "D\x80\x00" "A\r";
  feed(iw, sw, sizeof(sw) - 1);
  check("IW: ESC D $80 $00 turns on line feed after CR", cap.lines.size() == 1 &&
        cap.dotsInRow(0, 1, 0, 12) > 0);
  const char sw2[] = "\x1BZ\x80\x00";
  feed(iw, sw2, sizeof(sw2) - 1);

  g_printer = NULL;
}

static void testFirmware(const char *romPath)
{
  FILE *f = fopen(romPath, "rb");
  if (!f) {
    printf("skip the firmware test: no ROM at %s (ROM=)\n", romPath);
    return;
  }
  static GSMMU mmu;
  static Cpu816 cpu;
  std::vector<uint8_t> img(0x40001);
  size_t len = fread(&img[0], 1, img.size(), f);
  fclose(f);
  if (!mmu.loadROM(&img[0], len)) {
    printf("FAIL %s isn't a ROM 3 image\n", romPath);
    failures++;
    return;
  }
  CaptureDevice port1;
  mmu.scc.attach(0, &port1);
  cpu.SetBus(&mmu);
  mmu.setCpu(&cpu);
  cpu.Reset();

  auto run = [&](int64_t cycles, bool (*until)(GSMMU &)) {
    int64_t limit = cpu.cycles + cycles;
    while (cpu.cycles < limit && !cpu.stopped && !(until && until(mmu))) {
      if (cpu.waiting && !cpu.irqPending && !cpu.nmiPending)
        mmu.idle(INT64_MAX);
      cpu.step();
    }
  };
  // Boot (there's no disk), then Control-Reset into Applesoft
  run(20000000, NULL);
  mmu.adb.setModifiers(ADBMOD_CONTROL);
  mmu.Reset();
  cpu.Reset();
  mmu.adb.setModifiers(0);
  run(8000000, NULL);

  const char *keys = "PR#1\rPRINT \"HI\"\r";
  for (const char *k = keys; *k; k++) {
    mmu.adb.keyDown((uint8_t)*k, false);
    run(2800000, [](GSMMU &m) { return !m.adb.keyWaiting(); });
    mmu.adb.keyUp();
    run(100000, NULL);
  }
  run(8000000, NULL);

  // CR LF ]PRINT "HI" CR LF HI CR LF CR LF ], with bit 7 set: the firmware
  // adds the line feeds
  const char want[] = "\x8D\x8A\xDD\xD0\xD2\xC9\xCE\xD4\xA0\xA2\xC8\xC9\xA2\x8D\x8A"
                      "\xC8\xC9\x8D\x8A\x8D\x8A\xDD";
  check("firmware: PR#1 prints through the SCC's port 1", port1.got == std::string(want));
  if (port1.got != std::string(want)) {
    printf("     got %zu bytes:", port1.got.size());
    for (unsigned char c : port1.got) printf(" %02X", c);
    printf("\n");
  }
}

int main(int argc, char *argv[])
{
  testSCC();
  testImageWriter();
  testFirmware(argc > 1 ? argv[1] : "iigs-rom3.rom");
  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
