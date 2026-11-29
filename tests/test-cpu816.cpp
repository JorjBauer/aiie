// test-cpu816: the 65C816 against the SingleStepTests suite.
//
// github.com/SingleStepTests/65816 (MIT, Thomas Harte et al) has a file
// per opcode per mode, <op>.e.json (emulation) and <op>.n.json (native),
// each of 10,000 tests (100 for MVN and MVP). A test gives the
// processor's registers and the RAM it touches, runs one instruction,
// and gives the registers and RAM after, and every bus cycle in between:
// address, data (null when nothing drove it) and the VDA, VPA, VPB, RWB,
// E, M, X and MLB lines. util/fetch-ss816.sh puts them, gzipped, in
// tests/ss816.
//
// A test passes a level if everything up to that level matches:
//   1 state   registers and RAM after the instruction
//   2 count   the number of bus cycles
//   3 bus     each cycle's address, direction and data
//   4 pins    each cycle's VDA, VPA, VPB, E, M, X and MLB too
//
// Two checks prove the harness rather than the processor, since a
// harness that compares nothing passes everything:
//   -z  don't run the instruction at all. Every test has to fail.
//   -t  for each test that passes, damage its expected result (PC, a RAM
//       byte, a cycle's address) and check that each one is caught.
// Each file must also hold exactly the number of tests it should.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include <string>
#include <vector>
#include <utility>

#include "cpu816.h"
#include "filemanager.h"

// For cpu816.cpp's Serialize()
FileManager *g_filemanager = NULL;

// ---- a JSON reader for this format ---------------------------------------
// (Just arrays, objects, integers, strings, and null)

struct JV {
  enum { NUL, NUM, STR, ARR, OBJ } t;
  long n;
  std::string s;
  std::vector<JV> a;
  std::vector<std::pair<std::string, JV> > o;
  JV() : t(NUL), n(0) {}
  const JV *get(const char *k) const {
    for (size_t i = 0; i < o.size(); i++)
      if (o[i].first == k) return &o[i].second;
    return NULL;
  }
};

class JParser {
public:
  JParser(const char *p, const char *e) : p(p), end(e), err(NULL) {}
  const char *p, *end;
  const char *err;

  void ws() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
  bool lit(char c) { ws(); if (p < end && *p == c) { p++; return true; } return false; }

  bool value(JV &v) {
    ws();
    if (p >= end) { err = "unexpected end"; return false; }
    if (*p == '{') {
      p++; v.t = JV::OBJ;
      if (lit('}')) return true;
      do {
        JV key;
        if (!value(key) || key.t != JV::STR) { err = "bad key"; return false; }
        if (!lit(':')) { err = "missing ':'"; return false; }
        v.o.push_back(std::make_pair(key.s, JV()));
        if (!value(v.o.back().second)) return false;
      } while (lit(','));
      if (!lit('}')) { err = "missing '}'"; return false; }
      return true;
    }
    if (*p == '[') {
      p++; v.t = JV::ARR;
      if (lit(']')) return true;
      do {
        v.a.push_back(JV());
        if (!value(v.a.back())) return false;
      } while (lit(','));
      if (!lit(']')) { err = "missing ']'"; return false; }
      return true;
    }
    if (*p == '"') {
      p++; v.t = JV::STR;
      while (p < end && *p != '"') v.s += *p++;
      if (p >= end) { err = "unterminated string"; return false; }
      p++;
      return true;
    }
    if (*p == 'n' && end - p >= 4 && !strncmp(p, "null", 4)) {
      p += 4; v.t = JV::NUL;
      return true;
    }
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
      char *q;
      v.t = JV::NUM;
      v.n = strtol(p, &q, 10);
      p = q;
      return true;
    }
    err = "unexpected character";
    return false;
  }
};

// ---- the tests -------------------------------------------------------------

struct Cyc {
  int32_t addr;     // -1: null
  int16_t val;      // -1: null
  char pins[9];
};

struct State {
  uint16_t pc, s, a, x, y, d;
  uint8_t p, dbr, pbr, e;
  std::vector<std::pair<uint32_t, uint8_t> > ram;
};

struct Test {
  std::string name;
  State init, fin;
  std::vector<Cyc> cycles;
};

static bool num(const JV *o, const char *k, long *out)
{
  const JV *v = o->get(k);
  if (!v || v->t != JV::NUM) return false;
  *out = v->n;
  return true;
}

static bool loadState(const JV *o, State *s)
{
  long pc, sp, p, a, x, y, dbr, d, pbr, e;
  if (!o || o->t != JV::OBJ) return false;
  if (!num(o, "pc", &pc) || !num(o, "s", &sp) || !num(o, "p", &p) ||
      !num(o, "a", &a) || !num(o, "x", &x) || !num(o, "y", &y) ||
      !num(o, "dbr", &dbr) || !num(o, "d", &d) || !num(o, "pbr", &pbr) ||
      !num(o, "e", &e))
    return false;
  s->pc = pc; s->s = sp; s->p = p; s->a = a; s->x = x; s->y = y;
  s->dbr = dbr; s->d = d; s->pbr = pbr; s->e = e;
  const JV *ram = o->get("ram");
  if (!ram || ram->t != JV::ARR) return false;
  for (size_t i = 0; i < ram->a.size(); i++) {
    const JV &pr = ram->a[i];
    if (pr.t != JV::ARR || pr.a.size() != 2 ||
        pr.a[0].t != JV::NUM || pr.a[1].t != JV::NUM)
      return false;
    s->ram.push_back(std::make_pair((uint32_t)pr.a[0].n, (uint8_t)pr.a[1].n));
  }
  return true;
}

static bool loadTest(const JV &v, Test *t)
{
  if (v.t != JV::OBJ) return false;
  const JV *name = v.get("name");
  if (!name || name->t != JV::STR) return false;
  t->name = name->s;
  if (!loadState(v.get("initial"), &t->init)) return false;
  if (!loadState(v.get("final"), &t->fin)) return false;
  const JV *cy = v.get("cycles");
  if (!cy || cy->t != JV::ARR) return false;
  for (size_t i = 0; i < cy->a.size(); i++) {
    const JV &c = cy->a[i];
    if (c.t != JV::ARR || c.a.size() != 3 || c.a[2].t != JV::STR ||
        c.a[2].s.size() != 8)
      return false;
    Cyc k;
    k.addr = (c.a[0].t == JV::NUM) ? (int32_t)c.a[0].n : -1;
    k.val = (c.a[1].t == JV::NUM) ? (int16_t)c.a[1].n : -1;
    memcpy(k.pins, c.a[2].s.c_str(), 9);
    t->cycles.push_back(k);
  }
  return true;
}

static bool loadFile(const char *path, std::vector<Test> *tests)
{
  gzFile gz = gzopen(path, "rb");
  if (!gz) return false;
  std::string buf;
  char chunk[1 << 16];
  int n;
  while ((n = gzread(gz, chunk, sizeof(chunk))) > 0)
    buf.append(chunk, n);
  gzclose(gz);
  if (n < 0) return false;

  JParser jp(buf.data(), buf.data() + buf.size());
  if (!jp.lit('[')) { fprintf(stderr, "%s: not a JSON array\n", path); return false; }
  if (jp.lit(']')) return true;
  do {
    JV v;
    if (!jp.value(v)) {
      fprintf(stderr, "%s: JSON error (%s) at byte %ld\n", path, jp.err,
              (long)(jp.p - buf.data()));
      return false;
    }
    tests->push_back(Test());
    if (!loadTest(v, &tests->back())) {
      fprintf(stderr, "%s: test %lu isn't in the expected form\n", path,
              (unsigned long)tests->size());
      return false;
    }
  } while (jp.lit(','));
  if (!jp.lit(']')) { fprintf(stderr, "%s: missing ']'\n", path); return false; }
  return true;
}

// ---- the bus ---------------------------------------------------------------

class TestBus : public Bus816 {
public:
  TestBus() : cpu(NULL) {
    mem = (uint8_t *)calloc(1 << 24, 1);
  }
  virtual ~TestBus() { free(mem); }

  // The suite's environment only drives the data bus when VDA, VPA or
  // VPB is up, so an internal read has a null value.
  virtual uint8_t read(uint32_t addr, uint8_t kind) {
    addr &= 0xFFFFFF;
    bool real = (kind & (B816_VDA | B816_VPA | B816_VPB)) != 0;
    uint8_t v = real ? mem[addr] : 0xFF;
    record(addr, real ? v : -1, kind, 'r');
    return v;
  }
  virtual void write(uint32_t addr, uint8_t val, uint8_t kind) {
    addr &= 0xFFFFFF;
    mem[addr] = val;
    touched.push_back(addr);
    record(addr, val, kind, 'w');
  }

  void record(uint32_t addr, int16_t v, uint8_t kind, char rw) {
    Cyc c;
    c.addr = addr;
    c.val = v;
    c.pins[0] = (kind & B816_VDA) ? 'd' : '-';
    c.pins[1] = (kind & B816_VPA) ? 'p' : '-';
    c.pins[2] = (kind & B816_VPB) ? 'v' : '-';
    c.pins[3] = rw;
    c.pins[4] = cpu->emulation ? 'e' : '-';
    c.pins[5] = cpu->m8() ? 'm' : '-';
    c.pins[6] = cpu->x8() ? 'x' : '-';
    c.pins[7] = (kind & B816_MLB) ? 'l' : '-';
    c.pins[8] = 0;
    log.push_back(c);
  }

  void clear(const Test &t) {
    for (size_t i = 0; i < t.init.ram.size(); i++) mem[t.init.ram[i].first] = 0;
    for (size_t i = 0; i < t.fin.ram.size(); i++) mem[t.fin.ram[i].first] = 0;
    for (size_t i = 0; i < touched.size(); i++) mem[touched[i]] = 0;
    touched.clear();
    log.clear();
  }

  uint8_t *mem;
  std::vector<uint32_t> touched;
  std::vector<Cyc> log;
  Cpu816 *cpu;
};

// ---- running and comparing -------------------------------------------------

static Cpu816 cpu;
static TestBus bus;

static int level = 4;
static bool noRun = false;

// The outcome of one test: what was run, ready to compare with any
// expected result (the real one, or a broken one for -t).
struct Got {
  State st;
  std::vector<Cyc> cycles;
};

static void run(const Test &t, uint8_t opcode, Got *g)
{
  bus.clear(t);
  for (size_t i = 0; i < t.init.ram.size(); i++)
    bus.mem[t.init.ram[i].first] = t.init.ram[i].second;

  cpu.pc = t.init.pc; cpu.sp = t.init.s; cpu.flags = t.init.p;
  cpu.a = t.init.a; cpu.x = t.init.x; cpu.y = t.init.y;
  cpu.dbr = t.init.dbr; cpu.d = t.init.d; cpu.pbr = t.init.pbr;
  cpu.emulation = t.init.e;
  cpu.waiting = cpu.stopped = false;
  cpu.irqPending = cpu.nmiPending = false;
  cpu.irqSources = 0;
  cpu.normalize();

  if (!noRun) {
    cpu.step();
    // MVN and MVP move a byte a step and don't change until the count
    // runs out; the suite's tests run the whole move
    if (opcode == 0x44 || opcode == 0x54) {
      while (cpu.pc == t.init.pc && cpu.pbr == t.init.pbr &&
             bus.log.size() < t.cycles.size() + 16)
        cpu.step();
    }
    // A waiting or stopped processor's next cycle drives nothing at all
    if (cpu.waiting || cpu.stopped) {
      Cyc c;
      c.addr = -1; c.val = -1;
      memcpy(c.pins, "--------", 9);
      bus.log.push_back(c);
    }
  }

  g->st.pc = cpu.pc; g->st.s = cpu.sp; g->st.p = cpu.flags;
  g->st.a = cpu.a; g->st.x = cpu.x; g->st.y = cpu.y;
  g->st.dbr = cpu.dbr; g->st.d = cpu.d; g->st.pbr = cpu.pbr;
  g->st.e = cpu.emulation ? 1 : 0;
  g->st.ram.clear();
  g->cycles = bus.log;
}

static std::string cycStr(const Cyc &c)
{
  char b[48];
  char a[12], v[8];
  if (c.addr < 0) strcpy(a, "null"); else snprintf(a, sizeof(a), "%02X:%04X", c.addr >> 16, c.addr & 0xFFFF);
  if (c.val < 0) strcpy(v, "--"); else snprintf(v, sizeof(v), "%02X", c.val);
  snprintf(b, sizeof(b), "%-7s %s %s", a, v, c.pins);
  return b;
}

// Compares one outcome against one expected result. With 'report', emits 
// what differs. Returns the level reached: 0 if the state is wrong, 4 if
// everything matches
static int compare(const Test &t, const Got &g, bool report)
{
  const State &w = t.fin;
  const State &s = g.st;
  bool ok = true;

#define REG(name, fmt) \
  if (w.name != s.name) { \
    ok = false; \
    if (report) printf("    %-4s want " fmt " got " fmt "\n", #name, w.name, s.name); \
  }
  REG(pc, "%04X"); REG(pbr, "%02X"); REG(s, "%04X"); REG(p, "%02X");
  REG(a, "%04X"); REG(x, "%04X"); REG(y, "%04X"); REG(d, "%04X");
  REG(dbr, "%02X"); REG(e, "%d");
#undef REG
  for (size_t i = 0; i < w.ram.size(); i++) {
    uint8_t have = bus.mem[w.ram[i].first];
    if (have != w.ram[i].second) {
      ok = false;
      if (report) printf("    ram  %02X:%04X want %02X got %02X\n",
                         w.ram[i].first >> 16, w.ram[i].first & 0xFFFF,
                         w.ram[i].second, have);
    }
  }
  if (!ok) {
    if (report) {
      printf("    cycles:  want                     got\n");
      size_t n = t.cycles.size() > g.cycles.size() ? t.cycles.size() : g.cycles.size();
      for (size_t i = 0; i < n; i++) {
        std::string a = i < t.cycles.size() ? cycStr(t.cycles[i]) : "";
        std::string b = i < g.cycles.size() ? cycStr(g.cycles[i]) : "";
        printf("      %2lu  %-24s %s\n", (unsigned long)i, a.c_str(), b.c_str());
      }
    }
    return 0;
  }
  if (level < 2) return 4;

  int reached = 4;
  size_t n = t.cycles.size() > g.cycles.size() ? t.cycles.size() : g.cycles.size();
  if (t.cycles.size() != g.cycles.size()) reached = 1;
  for (size_t i = 0; reached > 2 && i < t.cycles.size() && i < g.cycles.size(); i++) {
    const Cyc &a = t.cycles[i];
    const Cyc &b = g.cycles[i];
    if (a.addr != b.addr || a.val != b.val || a.pins[3] != b.pins[3])
      reached = 2;
    else if (strcmp(a.pins, b.pins))
      reached = 3;
  }
  if (reached >= level) return 4;
  if (report) {
    printf("    fails at level %d (%s)\n", reached + 1,
           reached == 1 ? "count" : reached == 2 ? "bus" : "pins");
    printf("    cycles:  want                     got\n");
    for (size_t i = 0; i < n; i++) {
      std::string a = i < t.cycles.size() ? cycStr(t.cycles[i]) : "";
      std::string b = i < g.cycles.size() ? cycStr(g.cycles[i]) : "";
      bool same = (i < t.cycles.size() && i < g.cycles.size() && a == b);
      printf("    %s %2lu  %-24s %s\n", same ? " " : "*", (unsigned long)i, a.c_str(), b.c_str());
    }
  }
  return reached;
}

// -t: mess up a passing test's expected result three ways and check the
// comparison. Returns the number it missed.
static int tamper(const Test &t, const Got &g)
{
  int missed = 0;
  Test bad = t;
  bad.fin.pc ^= 1;
  if (compare(bad, g, false) == 4) missed++;
  if (!t.fin.ram.empty()) {
    bad = t;
    bad.fin.ram[0].second ^= 1;
    if (compare(bad, g, false) == 4) missed++;
  }
  if (level >= 3 && !t.cycles.empty() && t.cycles[0].addr >= 0) {
    bad = t;
    bad.cycles[0].addr ^= 1;
    if (compare(bad, g, false) == 4) missed++;
  }
  return missed;
}

static void usage(const char *me)
{
  fprintf(stderr,
          "usage: %s [-d dir] [-o op[,op...]] [-m e|n] [-n count] [-l level]\n"
          "          [-f failures] [-q] [-z] [-t]\n"
          "  -d  where the suite is (default tests/ss816)\n"
          "  -o  only these opcodes, in hex\n"
          "  -m  only emulation (e) or native (n) mode\n"
          "  -n  only the first count tests of each file\n"
          "  -l  1 state, 2 count, 3 bus, 4 pins (default 4)\n"
          "  -f  failures to show in detail per file (default 1)\n"
          "  -q  no per-file lines, just the summary\n"
          "  -z  self-check: don't run anything; every test must fail\n"
          "  -t  self-check: break each passing result; ensure each is caught\n",
          me);
  exit(2);
}

int main(int argc, char *argv[])
{
  const char *dir = "tests/ss816";
  bool want[256];
  bool anyOp = false;
  char modes[3] = "en";
  long maxTests = 0;
  int showFails = 1;
  bool quiet = false;
  bool doTamper = false;
  int ch;

  memset(want, 0, sizeof(want));
  while ((ch = getopt(argc, argv, "d:o:m:n:l:f:qzt")) != -1) {
    switch (ch) {
    case 'd': dir = optarg; break;
    case 'o': {
      char *p = optarg;
      while (*p) {
        char *q;
        long op = strtol(p, &q, 16);
        if (q == p || op < 0 || op > 255) usage(argv[0]);
        want[op] = true;
        anyOp = true;
        p = (*q == ',') ? q + 1 : q;
        if (q == p && *p) usage(argv[0]);
      }
      break;
    }
    case 'm':
      if (strcmp(optarg, "e") && strcmp(optarg, "n")) usage(argv[0]);
      strcpy(modes, optarg);
      break;
    case 'n': maxTests = atol(optarg); break;
    case 'l': level = atoi(optarg); if (level < 1 || level > 4) usage(argv[0]); break;
    case 'f': showFails = atoi(optarg); break;
    case 'q': quiet = true; break;
    case 'z': noRun = true; break;
    case 't': doTamper = true; break;
    default: usage(argv[0]);
    }
  }
  if (!anyOp) for (int i = 0; i < 256; i++) want[i] = true;

  bus.cpu = &cpu;
  cpu.SetBus(&bus);

  long total = 0, passed = 0, files = 0, filesPassed = 0, missed = 0;
  long passedMode[2] = { 0, 0 }, filesMode[2] = { 0, 0 };
  bool broken = false;
  const char *levelName[] = { "", "state", "count", "bus", "pins" };

  for (int op = 0; op < 256; op++) {
    if (!want[op]) continue;
    for (const char *m = modes; *m; m++) {
      char path[1024];
      snprintf(path, sizeof(path), "%s/%02x.%c.json.gz", dir, op, *m);
      if (access(path, R_OK)) {
        snprintf(path, sizeof(path), "%s/%02x.%c.json", dir, op, *m);
        if (access(path, R_OK)) {
          fprintf(stderr, "missing %s/%02x.%c.json(.gz); run util/fetch-ss816.sh\n",
                  dir, op, *m);
          broken = true;
          continue;
        }
      }
      std::vector<Test> tests;
      if (!loadFile(path, &tests)) {
        fprintf(stderr, "can't read %s\n", path);
        broken = true;
        continue;
      }
      // Count the tests so a short or empty file can't pass quietly
      size_t expect = (op == 0x44 || op == 0x54) ? 100 : 10000;
      if (tests.size() != expect) {
        fprintf(stderr, "%s: %lu tests, expected %lu\n", path,
                (unsigned long)tests.size(), (unsigned long)expect);
        broken = true;
      }

      size_t n = tests.size();
      if (maxTests > 0 && (size_t)maxTests < n) n = maxTests;
      long ok = 0;
      int shown = 0;
      for (size_t i = 0; i < n; i++) {
        Got g;
        run(tests[i], op, &g);
        if (compare(tests[i], g, false) == 4) {
          ok++;
          if (doTamper) missed += tamper(tests[i], g);
        } else if (!noRun && shown < showFails) {
          shown++;
          printf("FAIL %s\n", tests[i].name.c_str());
          // again, saying what differs (the RAM is still as the run left it)
          compare(tests[i], g, true);
        }
      }
      total += n;
      passed += ok;
      files++;
      int mi = (*m == 'e') ? 0 : 1;
      filesMode[mi]++;
      if (ok == (long)n) { filesPassed++; passedMode[mi]++; }
      if (!quiet && (ok != (long)n || maxTests == 0 || anyOp))
        printf("%02x.%c  %ld/%lu%s\n", op, *m, ok, (unsigned long)n,
               ok == (long)n ? "" : "  FAIL");
    }
  }

  printf("level %d (%s): %ld of %ld tests passed; files passing: %ld/%ld "
         "(e %ld/%ld, n %ld/%ld)\n",
         level, levelName[level], passed, total, filesPassed, files,
         passedMode[0], filesMode[0], passedMode[1], filesMode[1]);

  if (broken) {
    printf("the suite itself is incomplete or unreadable (see above)\n");
    return 2;
  }
  if (noRun) {
    // The harness check: nothing ran, so YOU SHALL NOT PASS
    if (passed != 0 || total == 0) {
      printf("SELF-CHECK FAILED: %ld tests passed without running\n", passed);
      return 1;
    }
    printf("self-check ok: all %ld tests fail without running\n", total);
    return 0;
  }
  if (doTamper) {
    if (missed) {
      printf("SELF-CHECK FAILED: %ld damaged results went unnoticed\n", missed);
      return 1;
    }
    printf("self-check ok: every damaged result was caught\n");
  }
  return (passed == total) ? 0 : 1;
}
