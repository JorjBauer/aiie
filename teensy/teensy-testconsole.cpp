#ifdef AIIE_TEST_CONSOLE

#include <Arduino.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

#include "teensy-testconsole.h"
#include "teensy-hangwatch.h"
#include "teensy-gs.h"
#include "biosmachine.h"
#include "physicalkeyboard.h"
#include "globals.h"

extern const char *g_fwVersion;

// The keys waiting to be sent. The //e's keyboard holds one key until
// the program reads it, and we send one at a time: down, up 40ms later,
// and the next 40ms after that. The BIOS reads a key at most every
// 100ms (on the IIgs), so its keys are 150ms apart.
#define KEYQ 256
#define KEY_HOLD_MS 40
#define KEY_GAP_MS 80
#define BIOS_GAP_MS 150
#define BIOS_OPEN_MS 300   // before the first key, while the BIOS opens

struct QueuedKey {
  uint8_t code;
  bool bios;
};
DMAMEM static QueuedKey keyq[KEYQ];   // RAM2: RAM1 is tight
static uint16_t keyHead = 0, keyTail = 0;
static bool keyIsDown = false;
static uint32_t nextKeyAt = 0;

static const TestConsoleHooks *hooks = NULL;
DMAMEM static char line[200];
static uint8_t lineLen = 0;

FLASHMEM void testConsoleSetHooks(const TestConsoleHooks *h)
{
  hooks = h;
}

FLASHMEM static uint16_t queued()
{
  return (uint16_t)((keyHead - keyTail + KEYQ) % KEYQ);
}

FLASHMEM static void reply(const char *fmt, ...)
{
  char buf[200];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print("tc ");
  Serial.println(buf);
}

FLASHMEM static void replyLine(const char *s)
{
  reply("%s", s);
}

FLASHMEM static int hexDigit(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Queues the keys in s (with the escapes in teensy-testconsole.h)
FLASHMEM static uint16_t queueKeys(const char *s, bool bios)
{
  uint16_t n = 0;
  while (*s) {
    uint8_t c = (uint8_t)*s++;
    if (c == '\\' && *s) {
      char e = *s++;
      switch (e) {
      case 'r': case 'n': c = PK_RET; break;
      case 'e': c = PK_ESC; break;
      case 't': c = PK_TAB; break;
      case 'd': c = PK_DEL; break;
      case 'U': c = PK_UARR; break;
      case 'D': c = PK_DARR; break;
      case 'L': c = PK_LARR; break;
      case 'R': c = PK_RARR; break;
      case 'x':
        if (hexDigit(s[0]) >= 0 && hexDigit(s[1]) >= 0) {
          c = (uint8_t)(hexDigit(s[0]) * 16 + hexDigit(s[1]));
          s += 2;
        } else
          c = 'x';
        break;
      default: c = (uint8_t)e; break;
      }
    }
    uint16_t next = (uint16_t)((keyHead + 1) % KEYQ);
    if (next == keyTail)
      break;
    keyq[keyHead].code = c;
    keyq[keyHead].bios = bios;
    keyHead = next;
    n++;
  }
  return n;
}

// Sends the next key when it's time
FLASHMEM static void sendKeys()
{
  if (keyTail == keyHead || (int32_t)(millis() - nextKeyAt) < 0)
    return;
  QueuedKey &k = keyq[keyTail];
  if (k.bios) {
    // A BIOS key waits for the BIOS
    if (!g_biosInterrupt)
      return;
    hooks->biosKey(k.code);
    keyTail = (uint16_t)((keyTail + 1) % KEYQ);
    nextKeyAt = millis() + BIOS_GAP_MS;
    return;
  }
  if (g_biosInterrupt)
    return;   // the machine's keys wait until the BIOS has closed
  if (!keyIsDown) {
    hooks->keyDown(k.code);
    keyIsDown = true;
    nextKeyAt = millis() + KEY_HOLD_MS;
  } else {
    hooks->keyUp(k.code);
    keyIsDown = false;
    keyTail = (uint16_t)((keyTail + 1) % KEYQ);
    nextKeyAt = millis() + KEY_GAP_MS;
  }
}

FLASHMEM static void doText()
{
  DMAMEM static char screen[24][80];
  uint8_t cols = hooks->textScreen(screen);
  reply("T %d", cols);
  char row[84];
  for (int r = 0; r < 24; r++) {
    row[0] = '|';
    for (int c = 0; c < cols; c++) {
      char ch = screen[r][c];
      row[1 + c] = (ch >= 0x20 && ch < 0x7F) ? ch : '.';
    }
    row[1 + cols] = '|';
    row[2 + cols] = 0;
    reply("%s", row);
  }
}

FLASHMEM static void doCommand(char *cmd)
{
  char *args = cmd + 1;
  while (*args == ' ') args++;

  if (!strcmp(cmd, "ping")) {
    reply("pong %s %s", hooks->machine, g_fwVersion ? g_fwVersion : "?");
    reply("OK");
    return;
  }

  switch (cmd[0]) {
  case 'K':
  case 'B': {
    bool bios = (cmd[0] == 'B');
    if (bios && !g_biosInterrupt) {
      g_biosInterrupt = true;
      nextKeyAt = millis() + BIOS_OPEN_MS;
    }
    uint16_t n = queueKeys(args, bios);
    reply("OK queued %u, %u waiting", n, queued());
    return;
  }
  case 'T':
    doText();
    reply("OK");
    return;
  case 'S': {
    float v = hooks->battery ? hooks->battery() : 0;
    reply("S machine=%s seconds=%.2f bios=%d keys=%u battery=%.2f", hooks->machine,
          hooks->seconds(), g_biosInterrupt ? 1 : 0, queued(), v);
    reply("OK");
    return;
  }
  case 'I': {
    char *path = NULL;
    long d = strtol(args, &path, 10);
    while (path && *path == ' ') path++;
    if (!path || !*path || d < 0 || d >= hooks->bios->driveCount()) {
      reply("ERR usage: I <drive 0-%d> <path>", hooks->bios->driveCount() - 1);
      return;
    }
    if (!hooks->bios->driveInsert((uint8_t)d, path, !g_biosInterrupt)) {
      reply("ERR drive %ld won't take %s", d, path);
      return;
    }
    reply("OK");
    return;
  }
  case 'E': {
    long d = strtol(args, NULL, 10);
    if (d < 0 || d >= hooks->bios->driveCount()) {
      reply("ERR usage: E <drive 0-%d>", hooks->bios->driveCount() - 1);
      return;
    }
    hooks->bios->driveEject((uint8_t)d);
    reply("OK");
    return;
  }
  case 'R':
    hooks->bios->warmReset();
    reply("OK");
    return;
  case 'C':
    hooks->bios->coldReboot();
    reply("OK");
    return;
  case 'X': {
    uint8_t m;
    if (!strcmp(args, "iie")) m = MACHINE_IIE;
    else if (!strcmp(args, "gs")) m = MACHINE_IIGS;
    else {
      reply("ERR usage: X iie|gs");
      return;
    }
    if (!g_machineSwitcher) {
      reply("ERR this build can't switch machines");
      return;
    }
    reply("OK restarting");
    Serial.flush();
    const char *why = g_machineSwitcher->switchTo(m);
    reply("ERR %s", why ? why : "didn't restart");
    return;
  }
  case 'D':
    for (uint8_t d = 0; d < hooks->bios->driveCount(); d++) {
      const char *img = hooks->bios->driveImage(d);
      reply("D %u %s: %s", d, hooks->bios->driveLabel(d), (img && *img) ? img : "(empty)");
    }
    reply("OK");
    return;
  case 'W': {
    // Stalls the main loop (with interrupts on), to check the hang watch
    uint32_t ms = (uint32_t)strtoul(args, NULL, 10);
    uint32_t start = millis();
    while (millis() - start < ms)
      ;
    reply("OK waited %lu ms", (unsigned long)ms);
    return;
  }
  case 'F': {
    // Known failures, to check what each leaves in the hang report:
    // F 1 writes to address 0 (the core's no-access guard: a fault), and
    // F 2 turns interrupts off and spins (only the watchdog's reset ends it)
    long n = strtol(args, NULL, 10);
    if (n == 1) {
      reply("OK faulting");
      Serial.flush();
      *(volatile uint32_t *)0 = 1;
    } else if (n == 2) {
      reply("OK spinning with interrupts off");
      Serial.flush();
      __disable_irq();
      while (1)
        ;
    }
    reply("ERR usage: F 1 (fault) or F 2 (interrupts off, spin)");
    return;
  }
  case 'H':
    hangWatchReport(replyLine);
    reply("OK");
    return;
  case '?':
    reply("ping, K keys, B keys, T, S, I drive path, E drive, R, C, X iie|gs");
    reply("OK");
    return;
  }
  reply("ERR unknown command: %s", cmd);
}

FLASHMEM void testConsolePoll()
{
  if (!hooks)
    return;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r')
      continue;
    if (c == '\n') {
      line[lineLen] = 0;
      if (lineLen)
        doCommand(line);
      lineLen = 0;
      continue;
    }
    if (lineLen < sizeof(line) - 1)
      line[lineLen++] = c;
  }
  sendKeys();
}

#endif
