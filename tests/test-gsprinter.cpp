// test-gsprinter: the IIgs's printer port. Three parts:
//
// 1. The SCC (iigs/scc8530.cpp): its WR0 register pointer, the status
//    bits in RR0, and bytes going to and from the device.
// 2. The ImageWriter II (apple/imagewriter.cpp): text, line spacing,
//    the left margin, graphics (bit order and column pitch),
//    repeats, and its ID string; its fonts and when it changes from
//    draft to correspondence.
//   NLQ, and the 1/144" rows the printer hands the paper; custom
//   characters, reverse line feeds, and color.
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
#include "apple/iw-font.h"
#include "apple/iw-corr-font.h"
#include "apple/iw-nlq-font.h"
#include "iigs/gsbram.h"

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
  std::vector<std::vector<uint8_t> > lines144;
  std::vector<int> moves144;
  virtual void addLine144(uint8_t *rows18) {
    lines144.push_back(std::vector<uint8_t>(rows18, rows18 + 120 * 18));
    PhysicalPrinter::addLine144(rows18);
  }
  virtual void moveDown144(uint16_t n) {
    moves144.push_back(n);
    PhysicalPrinter::moveDown144(n);
  }
  // As a color printer: each ink's line, and which ink it was
  bool color = false;
  std::vector<int> inks;
  virtual bool printsColor() { return color; }
  virtual void addLine144Ink(uint8_t *rows18, uint8_t ink) {
    inks.push_back(ink);
    lines144.push_back(std::vector<uint8_t>(rows18, rows18 + 120 * 18));
  }
  virtual void moveUp144(uint16_t n) {
    moves144.push_back(-(int)n);
    PhysicalPrinter::moveUp144(n);
  }
  bool dot(size_t line, int x, int row) {
    if (line >= lines.size())
      return false;
    return lines[line][row * 120 + x / 8] & (0x80 >> (x % 8));
  }
  bool dot144(size_t line, int x, int row) {
    if (line >= lines144.size())
      return false;
    return lines144[line][row * 120 + x / 8] & (0x80 >> (x % 8));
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

// A string literal with NULs in it
#define FEEDLIT(iw, s) feed(iw, s, sizeof(s) - 1)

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

// Does the first character on a captured line match draft glyph g? At
// pica a font column is one of our dots, and a dot is two wide.
static bool printedGlyph(CapturePrinter &cap, size_t line, int g)
{
  const uint8_t *glyph = &IwDraftFont[g * IW_GLYPH_BYTES];
  for (int r = 0; r < 9; r++) {
    uint16_t row = (glyph[2 * r] << 8) | glyph[2 * r + 1];
    for (int x = 0; x < 12; x++) {
      bool want = (row & (0x8000 >> x)) || (x > 0 && (row & (0x8000 >> (x - 1))));
      if (cap.dot(line, x, r) != want)
        return false;
    }
  }
  return true;
}

static void testDraftFont()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;

  feed(iw, "A\n");
  check("draft: A is the manual's A", printedGlyph(cap, 0, IW_DRAFT_ASCII + 'A' - 0x20));

  // ESC Z 07 00 then ESC D 03 00: British (Table 4-3), where # is the
  // pound sign, the third language's first character
  cap.lines.clear();
  const char brit[] = "\x1BZ\x07\x00\x1B" "D\x03\x00#\n";
  feed(iw, brit, sizeof(brit) - 1);
  check("draft: British # is the pound sign", printedGlyph(cap, 0, IW_DRAFT_LANG + 2 * 10));
  cap.lines.clear();
  const char span[] = "\x1B" "D\x07\x00~\n";
  feed(iw, span, sizeof(span) - 1);
  check("draft: Spanish ~ is its last replacement", printedGlyph(cap, 0, IW_DRAFT_LANG + 6 * 10 + 9));
  cap.lines.clear();
  const char usa[] = "\x1BZ\x07\x00#\n";
  feed(iw, usa, sizeof(usa) - 1);
  check("draft: back to American #", printedGlyph(cap, 0, IW_DRAFT_ASCII + '#' - 0x20));

  // MouseText: ESC & maps $40-$5F until ESC $
  cap.lines.clear();
  feed(iw, "\x1B&@\n\x1B$@\n");
  check("draft: ESC & @ is MouseText $C0", printedGlyph(cap, 0, IW_DRAFT_MOUSETEXT));
  check("draft: ESC $ @ is @ again", printedGlyph(cap, 1, IW_DRAFT_ASCII + '@' - 0x20));

  // and with the high bit included (ESC Z with B-6), $DF is MouseText
  cap.lines.clear();
  const char hi[] = "\x1BZ\x00\x20\xDF\xC1\n";
  feed(iw, hi, sizeof(hi) - 1);
  check("draft: $DF with the 8th bit is MouseText $DF", printedGlyph(cap, 0, IW_DRAFT_MOUSETEXT + 31));
  cap.lines.clear();
  const char lo[] = "\x1B" "D\x00\x20\xDF\n";
  feed(iw, lo, sizeof(lo) - 1);
  check("draft: $DF without the 8th bit is _", printedGlyph(cap, 0, IW_DRAFT_ASCII + '_' - 0x20));

  // With the high bit included, $8D isn't a character (or a CR): it
  // prints nothing and doesn't move the carriage
  cap.lines.clear();
  const char ctl[] = "\x1BZ\x00\x20\x8D\xFF" "A\n\x1B" "D\x00\x20";
  feed(iw, ctl, sizeof(ctl) - 1);
  check("draft: $8D and $FF with the 8th bit print nothing", printedGlyph(cap, 0, IW_DRAFT_ASCII + 'A' - 0x20));

  g_printer = NULL;
}

// A correspondence glyph's rows, with bit 23 as the left column
static void corrRows(int g, uint32_t rows[9])
{
  for (int r = 0; r < 9; r++)
    rows[r] = (uint32_t)IwCorrFont[g * IW_CORR_GLYPH_BYTES + r] << 16;
}

static int propRows(int g, uint32_t rows[9])
{
  const uint8_t *p = &IwPropFont[g * IW_PROP_GLYPH_BYTES];
  for (int r = 0; r < 9; r++)
    rows[r] = (p[3 * r] << 16) | (p[3 * r + 1] << 8) | p[3 * r + 2];
  return IwPropWidth[g];
}

// Do a captured line's dots from x0 to x0 + span match these rows,
// drawn cw of our dots a column, a dot dotW wide, with font row r on
// the line's row (top144 + r * step144) / 2?
static bool printedRows(CapturePrinter &cap, size_t line, const uint32_t rows[9], int cols,
                        float x0, float cw, int dotW, int top144, int step144, int span)
{
  static uint8_t want[9][960];
  memset(want, 0, sizeof(want));
  for (int r = 0; r < 9; r++)
    for (int c = 0; c < cols; c++)
      if (rows[r] & (0x800000UL >> c)) {
        int x = (int)(x0 + cw * c + 0.5f);
        for (int d = 0; d < dotW; d++)
          want[(top144 + r * step144) / 2][x + d] = 1;
      }
  for (int r = 0; r < 9; r++)
    for (int x = (int)x0; x < (int)(x0 + span); x++)
      if (cap.dot(line, x, r) != (bool)want[r][x])
        return false;
  return true;
}

static void testCorrespondence()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;
  uint32_t a[9], b[9];
  corrRows('A' - 0x20, a);

  // ESC a 0: 8 columns at 80 per inch, 1.5 of our dots apart at pica
  feed(iw, "\x1B" "a0A\n");
  check("corr: ESC a 0 prints the correspondence A", printedRows(cap, 0, a, 8, 0, 1.5f, 2, 0, 2, 14));
  cap.lines.clear();
  feed(iw, "\x1B" "a1A\n");
  check("corr: ESC a 1 is draft again", printedGlyph(cap, 0, IW_DRAFT_ASCII + 'A' - 0x20));
  cap.lines.clear();
  feed(iw, "\x1BmA\n\x1B" "cA\n");
  check("corr: ESC m is correspondence", printedRows(cap, 0, a, 8, 0, 1.5f, 2, 0, 2, 14));
  check("corr: ESC c goes back to draft", printedGlyph(cap, 1, IW_DRAFT_ASCII + 'A' - 0x20));

  // Boldface in draft switches to correspondence, printed twice a dot
  // apart, and back to draft when it's off
  cap.lines.clear();
  feed(iw, "\x1B!A\n\x1B\"A\n");
  check("corr: draft boldface is correspondence boldface", printedRows(cap, 0, a, 8, 0, 1.5f, 3, 0, 2, 14));
  check("corr: and draft after ESC \"", printedGlyph(cap, 1, IW_DRAFT_ASCII + 'A' - 0x20));

  // Half height, superscript, and subscript: 1/144" a row, in wires 4
  // to 8, 1 to 5, and 5 to 9
  cap.lines.clear();
  feed(iw, "\x1BwA\n\x1BW\x1BxA\n\x1ByA\n\x1Bz");
  check("corr: ESC w is half height, from wire 4", printedRows(cap, 0, a, 8, 0, 1.5f, 2, 6, 1, 14));
  check("corr: ESC x is a superscript, from wire 1", printedRows(cap, 1, a, 8, 0, 1.5f, 2, 0, 1, 14));
  check("corr: ESC y is a subscript, from wire 5", printedRows(cap, 2, a, 8, 0, 1.5f, 2, 8, 1, 14));

  // ESC p: proportional, 144 columns per inch; A is 16 columns, so B
  // starts 16 * 120/144 of our dots along
  cap.lines.clear();
  int wa = propRows('A' - 0x20, a);
  int wb = propRows('B' - 0x20, b);
  feed(iw, "\x1BpAB\n");
  float cw = 120.0f / 144.0f;
  check("corr: ESC p A is the proportional A, 16 columns",
        wa == 16 && printedRows(cap, 0, a, wa, 0, cw, 2, 0, 2, 13));
  check("corr: and B follows at its width", printedRows(cap, 0, b, wb, wa * cw, cw, 2, 0, 2, 12));
  // ESC s 2: two more columns after each
  cap.lines.clear();
  feed(iw, "\x1Bs2AB\n\x1Bs0");
  check("corr: ESC s 2 adds two columns", printedRows(cap, 0, b, wb, (wa + 2) * cw, cw, 2, 0, 2, 12));
  // There's no proportional MouseText, so it prints fixed width at pica
  cap.lines.clear();
  corrRows(IW_CORR_MOUSETEXT, a);
  feed(iw, "\x1B&@A\n\x1B$\x1BN");
  check("corr: proportional MouseText is the fixed glyph at pica", printedRows(cap, 0, a, 8, 0, 1.5f, 2, 0, 2, 12));

  g_printer = NULL;
}

// An NLQ glyph's 18 rows, with bit 23 as the left column
static void nlqRows(int g, uint32_t rows[18])
{
  const uint8_t *p = &IwNlqFont[g * IW_NLQ_GLYPH_BYTES];
  for (int r = 0; r < 18; r++)
    rows[r] = (p[2 * r] << 16) | (p[2 * r + 1] << 8);
}

static int nlqPropRows(int g, uint32_t rows[18])
{
  const uint8_t *p = &IwNlqPropFont[g * IW_NLQ_PROP_GLYPH_BYTES];
  for (int r = 0; r < 18; r++)
    rows[r] = (p[3 * r] << 16) | (p[3 * r + 1] << 8) | p[3 * r + 2];
  return IwPropWidth[g];
}

// printedRows for the 18-row lines: font row r is on 1/144" row
// top + r * step, and its dots are 'tall' rows high
static bool printed144(CapturePrinter &cap, size_t line, const uint32_t *rows, int nrows, int cols,
                       float x0, float cw, int dotW, int top, int step, int tall, int span)
{
  static uint8_t want[18][960];
  memset(want, 0, sizeof(want));
  for (int r = 0; r < nrows; r++)
    for (int c = 0; c < cols; c++)
      if (rows[r] & (0x800000UL >> c)) {
        int x = (int)(x0 + cw * c + 0.5f);
        for (int t = 0; t < tall; t++)
          for (int d = 0; d < dotW; d++)
            want[top + r * step + t][x + d] = 1;
      }
  for (int r = 0; r < 18; r++)
    for (int x = (int)x0; x < (int)(x0 + span); x++)
      if (cap.dot144(line, x, r) != (bool)want[r][x])
        return false;
  return true;
}

static void testNLQ()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;
  uint32_t a[18], b[18], c9[9];
  nlqRows('A' - 0x20, a);

  // A one-pass line: each wire's dot covers two 1/144" rows
  feed(iw, "A\n");
  bool twoRows = cap.lines144.size() == 1;
  for (int r = 0; r < 9 && twoRows; r++)
    twoRows = !memcmp(&cap.lines144[0][2 * r * 120], &cap.lines144[0][(2 * r + 1) * 120], 120);
  check("paper: a draft dot covers two 1/144\" rows", twoRows && cap.dotsInRow(0, 0, 0, 960) > 0);

  // ESC T 01
  cap.moves144.clear();
  feed(iw, "\x1BT01\n\x1BT24");
  check("paper: ESC T 01 feeds 1/144\"", cap.moves144.size() == 1 && cap.moves144[0] == 1);

  // ESC a 2: 16 columns at 160 per inch, 0.75 of our dots apart at
  // pica, 18 rows 1/144" apart
  cap.lines144.clear();
  feed(iw, "\x1B" "a2A\n");
  check("nlq: ESC a 2 prints the NLQ A", printed144(cap, 0, a, 18, 16, 0, 0.75f, 2, 0, 1, 1, 12));
  cap.lines144.clear();
  feed(iw, "\x1B" "a1\x1BMA\n");
  check("nlq: ESC M is NLQ", printed144(cap, 0, a, 18, 16, 0, 0.75f, 2, 0, 1, 1, 12));

  // Boldface and double width stay in NLQ (where draft would switch)
  cap.lines144.clear();
  feed(iw, "\x1B!A\n\x1B\"\x0E" "A\n\x0F");
  check("nlq: boldface stays NLQ", printed144(cap, 0, a, 18, 16, 0, 0.75f, 3, 0, 1, 1, 12));
  check("nlq: double width stays NLQ", printed144(cap, 1, a, 18, 16, 0, 1.5f, 3, 0, 1, 1, 24));

  // Half height and superscripts switch to correspondence, on their own
  // 1/144" rows, and back to NLQ after
  cap.lines144.clear();
  corrRows('A' - 0x20, c9);
  feed(iw, "\x1BwA\n\x1BW\x1BxA\n\x1BzA\n");
  check("nlq: half height is correspondence, from wire 4", printed144(cap, 0, c9, 9, 8, 0, 1.5f, 2, 6, 1, 1, 14));
  check("nlq: superscript is correspondence, from wire 1", printed144(cap, 1, c9, 9, 8, 0, 1.5f, 2, 0, 1, 1, 14));
  check("nlq: and NLQ after", printed144(cap, 2, a, 18, 16, 0, 0.75f, 2, 0, 1, 1, 12));

  // ESC p: NLQ proportional, with the correspondence widths
  cap.lines144.clear();
  int wa = nlqPropRows('A' - 0x20, a);
  int wb = nlqPropRows('B' - 0x20, b);
  feed(iw, "\x1BpAB\n\x1BN");
  float cw = 120.0f / 144.0f;
  check("nlq: ESC p A is the NLQ proportional A", printed144(cap, 0, a, 18, wa, 0, cw, 2, 0, 1, 1, 13));
  check("nlq: and B follows at its width", printed144(cap, 0, b, 18, wb, wa * cw, cw, 2, 0, 1, 1, 12));

  // Correspondence at 144: a wire is two rows, as draft
  cap.lines144.clear();
  feed(iw, "\x1B" "a0A\n\x1B" "a1");
  check("paper: a correspondence dot covers two 1/144\" rows", printed144(cap, 0, c9, 9, 8, 0, 1.5f, 2, 0, 2, 2, 14));

  g_printer = NULL;
}

// A custom character's columns as font rows (bit 23 the left column),
// bit 0 of a column on font row 'top'
static void customRows(const uint8_t *cols, int w, int top, uint32_t rows[9])
{
  memset(rows, 0, 9 * sizeof(uint32_t));
  for (int c = 0; c < w; c++)
    for (int b = 0; b < 8; b++)
      if (cols[c] & (1 << b))
        rows[top + b] |= 0x800000UL >> c;
}

static void testCustom()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;
  uint32_t rows[9];

  // The manual's example (chapter 7): ESC - ESC I A E Z Z Z ^@ ^@ ^D, five
  // columns on wires 1 to 8, printed after ESC ', at pica's 80 dots per
  // inch; the next character is five columns further
  const uint8_t ex[5] = { 'Z', 'Z', 'Z', 0, 0 };
  customRows(ex, 5, 0, rows);
  FEEDLIT(iw, "\x1B-\x1BIAEZZZ\0\0\x04");
  cap.lines.clear();
  feed(iw, "\x1B'AA\x1B$A\n");
  check("custom: ESC ' prints the loaded character", printedRows(cap, 0, rows, 5, 0, 1.5f, 2, 0, 2, 7));
  check("custom: and the next one is spaced out 5 columns", printedRows(cap, 0, rows, 5, 7.5f, 1.5f, 2, 0, 2, 7));
  check("custom: ESC $ is the standard A again", cap.dotsInRow(0, 1, 15, 27) > 0 && cap.dotsInRow(0, 1, 15, 27) != 0 &&
        !printedRows(cap, 0, rows, 5, 15.0f, 1.5f, 2, 0, 2, 7));

  // Wires 2 to 9 (a lowercase width code), and a key with nothing loaded
  // prints the standard character in correspondence
  const uint8_t lo[3] = { 0x81, 0xFF, 0 };
  customRows(lo, 3, 1, rows);
  FEEDLIT(iw, "\x1BIBc\x81\xFF\0\x04");
  cap.lines.clear();
  feed(iw, "\x1B'B\x1B$\n");
  check("custom: a lowercase width code uses wires 2 to 9", printedRows(cap, 0, rows, 3, 0, 1.5f, 2, 0, 2, 5));
  cap.lines.clear();
  feed(iw, "\x1B'C\x1B$\n\x1B" "a0C\n\x1B" "a1");
  check("custom: a key with none loaded prints the default character",
        cap.lines.size() == 2 && cap.lines[0] == cap.lines[1]);

  // ESC *: the high keys ($A0 to $EF), loaded with high bits set as 
  // Applesoft would send them, fetched with A
  const uint8_t hi[2] = { 0xFF, 0x80 };
  customRows(hi, 2, 0, rows);
  FEEDLIT(iw, "\x1BI\xC1\xC2\xFF\x80\x84");
  cap.lines.clear();
  feed(iw, "\x1B*A\x1B$\n");
  check("custom: ESC * A prints the character loaded at $C1", printedRows(cap, 0, rows, 2, 0, 1.5f, 2, 0, 2, 4));

  // ESC c leaves them loaded but goes back to the standard font; ESC +
  // 3 clears them
  cap.lines.clear();
  feed(iw, "\x1B" "cA\n\x1B'A\x1B$\n");
  customRows(ex, 5, 0, rows);
  check("custom: ESC c goes back to the standard font", !printedRows(cap, 0, rows, 5, 0, 1.5f, 2, 0, 2, 7));
  check("custom: but keeps the characters", printedRows(cap, 1, rows, 5, 0, 1.5f, 2, 0, 2, 7));
  uint8_t wide[16];
  for (int i = 0; i < 16; i++) wide[i] = (i < 15) ? (uint8_t)(1 << (i % 8)) : 0;
  std::string load = "\x1B+\x1BIAP";
  load.append((const char *)wide, 16);
  load += "\x04";
  feed(iw, load.data(), load.size());
  customRows(wide, 16, 0, rows);
  cap.lines.clear();
  feed(iw, "\x1B'A\x1B$\n");
  check("custom: ESC + loads a 16-column character", printedRows(cap, 0, rows, 16, 0, 1.5f, 2, 0, 2, 24));
  cap.lines.clear();
  feed(iw, "\x1B*A\x1B$\n\x1B" "a0A\n\x1B" "a1");
  check("custom: and erased the high keys", cap.lines.size() == 2 && cap.lines[0] == cap.lines[1]);

  // In draft they print like correspondence characters (boldface
  // is a dot wider)
  cap.lines.clear();
  feed(iw, "\x1B!\x1B'A\x1B$\x1B\"\n");
  check("custom: boldface", printedRows(cap, 0, rows, 16, 0, 1.5f, 3, 0, 2, 24));

  g_printer = NULL;
}

static void testReverse()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;

  // ESC r: line feeds back up the paper until ESC f
  feed(iw, "\x1Br\n\x1F" "2\x1B" "f\n");
  check("reverse: ESC r backs up a line, and US 2 two",
        cap.moves144.size() == 4 && cap.moves144[0] == -24 && cap.moves144[1] == -24 &&
        cap.moves144[2] == -24 && cap.moves144[3] == 24);
  // A printer that can't back up takes it out of the forward feeds:
  // back 3 lines and forward 1 makes it skip the next 2 forward
  check("reverse: the 1/72\" paper doesn't move until the difference is resolved", cap.moves.empty());
  feed(iw, "\n\n\n");
  check("reverse: then moves forward again", cap.moves.size() == 1 && cap.moves[0] == 12);
  // ESC c goes back to forward feeds
  cap.moves144.clear();
  feed(iw, "\x1Br\x1B" "c\n");
  check("reverse: ESC c feeds forward", cap.moves144.size() == 1 && cap.moves144[0] == 24);

  g_printer = NULL;
}

static void testColor()
{
  CapturePrinter cap;
  g_printer = &cap;
  ImageWriter iw;

  feed(iw, "A\n");
  std::vector<uint8_t> black = cap.lines144[0];
  cap.lines144.clear();

  cap.color = true;
  feed(iw, "\x1BK1A\n");
  check("color: ESC K 1 prints in yellow",
        cap.inks.size() == 2 && cap.inks[0] == PhysicalPrinter::INK_BLACK &&
        cap.inks[1] == PhysicalPrinter::INK_YELLOW && cap.lines144[1] == black);
  check("color: and black's line is empty",
        cap.lines144[0] == std::vector<uint8_t>(120 * 18, 0));
  cap.inks.clear(); cap.lines144.clear();
  feed(iw, "\x1BK4A\n");
  check("color: ESC K 4 (orange) is yellow and magenta",
        cap.inks.size() == 3 && cap.inks[1] == PhysicalPrinter::INK_YELLOW &&
        cap.inks[2] == PhysicalPrinter::INK_MAGENTA && cap.lines144[1] == black && cap.lines144[2] == black);

  // Mixed colors per the manual: use CR to restrike the line.
  cap.inks.clear(); cap.lines144.clear();
  feed(iw, "\x1BK1A\r\x1BK3A\n");
  check("color: yellow, CR, then cyan over it",
        cap.inks.size() == 3 && cap.inks[1] == PhysicalPrinter::INK_YELLOW &&
        cap.inks[2] == PhysicalPrinter::INK_CYAN && cap.lines144[1] == black && cap.lines144[2] == black);
  cap.inks.clear(); cap.lines144.clear();
  feed(iw, "\x1B" "cA\n");
  check("color: ESC c is black again", cap.inks.size() == 1 && cap.lines144[0] == black);

  cap.color = false;
  cap.lines144.clear();
  feed(iw, "\x1BK2A\x1BK3\r\x1BK0\n");
  check("color: a black-only printer gets magenta as black", cap.lines144.size() == 1 && cap.lines144[0] == black);

  g_printer = NULL;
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
  feed(iw, "\x1Bq\x1BV0010\x01o\n");   // 15 cpi: 120 dpi (o's top row is empty)
  check("IW: ESC V0010 is ten columns at 120 dpi", cap.dotsInRow(0, 0, 0, 10) == 10 &&
        !cap.dot(0, 10, 0));
  int after = 0;
  for (int r = 0; r < 9; r++) after += cap.dotsInRow(0, r, 10, 960);
  check("IW: the byte after the repeat is a character", after > 0);
  feed(iw, "\x1BN");

  // An ID request/reply
  feed(iw, "\x1B?");
  std::string id;
  for (int c; (c = iw.send()) >= 0;)
    id.push_back((char)c);
  check("IW: ESC ? answers IW10C (a color ribbon)", id == "IW10C");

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

  // The BIOS's slot setting: slot 1 on "Your Card" in battery RAM
  // ($21 and ROM 3's copy at $58) turns on its bit in $C02D at the next
  // cold start (a warm reset doesn't read it)
  gsBramSetSlot(mmu.rtc.bram, 1, GSBRAM_YOURCARD);
  mmu.Reset();
  cpu.Reset();
  run(20000000, NULL);
  check("firmware: a warm reset leaves $C02D alone", !(mmu.slotromsel & 0x02));
  mmu.coldStart();
  cpu.Reset();
  run(20000000, NULL);
  check("firmware: a cold start puts slot 1's Your Card in $C02D",
        (mmu.slotromsel & 0x02) && mmu.rtc.bram[0x21] == 1);
}

int main(int argc, char *argv[])
{
  testSCC();
  testImageWriter();
  testDraftFont();
  testCorrespondence();
  testNLQ();
  testCustom();
  testReverse();
  testColor();
  testFirmware(argc > 1 ? argv[1] : "iigs-rom3.rom");
  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
