#ifdef AIIE_HANG_WATCH

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "teensy-hangwatch.h"

static bool hadCrumbs = false;
static bool crumbsBad = false;   // checksum didn't match (reset mid-update?)
static uint32_t lastCrumbs[6];
static uint32_t lastMask = 0;
static uint32_t resetCause = 0;

class CrashText : public Print {
 public:
  virtual size_t write(uint8_t c) {
    if (len < sizeof(buf) - 1) {
      buf[len++] = (char)c;
      buf[len] = 0;
    }
    return 1;
  }
  char buf[2048];
  size_t len = 0;
};
DMAMEM static CrashText crashText;
static bool hadFault = false;

#define CRUMBS ((volatile struct crashreport_breadcrumbs_struct *)0x2027FFC0)

static uint32_t crumbSum(const volatile uint32_t *p)
{
  // As the Teensy core's CrashReportClass::checksum(), over the first 28 bytes
  const volatile uint16_t *h = (const volatile uint16_t *)p;
  uint32_t a = 1, b = 0;
  for (int i = 0; i < 14; i++) {
    a += h[i];
    b += a;
  }
  return ((b & 65535) << 16) | (a & 65535);
}

FLASHMEM void hangCrumb(unsigned n, uint32_t v)
{
  CrashReport.breadcrumb(n, v);
}

FLASHMEM void hangWatchBoot()
{
  volatile struct crashreport_breadcrumbs_struct *bc = CRUMBS;
  resetCause = SRC_SRSR;
  // CrashReport reads SRSR too, so the fault (if any) goes first
  crashText.len = 0;
  crashText.buf[0] = 0;
  if (CrashReport) {
    hadFault = true;
    CrashReport.printTo(crashText);
  }
  SRC_SRSR = resetCause;   // the bits clear when written with 1s
  if (bc->bitmask) {
    hadCrumbs = true;
    crumbsBad = bc->checksum != crumbSum((const volatile uint32_t *)bc);
    lastMask = bc->bitmask;
    for (int i = 0; i < 6; i++)
      lastCrumbs[i] = bc->value[i];
  }
  bc->bitmask = 0;
  bc->checksum = crumbSum((const volatile uint32_t *)bc);
  arm_dcache_flush((void *)bc, sizeof(*bc));
}

// WDOG3 counts its 32kHz clock divided by 256 (WDOG_CS_PRES), about 128
// a second, so 1280 is about 10 seconds. Its interrupt (WDOG_CS_INT) comes
// at the timeout, and the reset 255 bus clocks (about 1,000 of the
// ARM's) later. WDOG_CS_UPDATE lets hangWatchStop() turn it off again.
//
// So the interrupt has to be quick: it's in RAM1, not flash, and writes
// the breadcrumbs itself. The PC is word 6 of the frame
// the interrupted code's registers were saved in.
extern "C" void hangWatchIsr(uint32_t *frame)
{
  volatile struct crashreport_breadcrumbs_struct *bc = CRUMBS;
  bc->value[HW_ARMPC - 1] = frame[6];
  bc->bitmask |= (1 << (HW_ARMPC - 1));
  bc->checksum = crumbSum((const volatile uint32_t *)bc);
  arm_dcache_flush((void *)bc, sizeof(*bc));
  while (1)
    ;   // the reset is on its way
}

// Returns the frame on whichever stack was in use
extern "C" __attribute__((naked)) void hangWatchVector()
{
  asm volatile(
    "tst lr, #4\n"
    "ite eq\n"
    "mrseq r0, msp\n"
    "mrsne r0, psp\n"
    "b hangWatchIsr\n");
}

FLASHMEM void hangWatchStart()
{
  CCM_CCGR5 |= CCM_CCGR5_WDOG3(CCM_CCGR_ON);
  attachInterruptVector(IRQ_RTWDOG, hangWatchVector);
  NVIC_SET_PRIORITY(IRQ_RTWDOG, 0);
  __disable_irq();
  WDOG3_CNT = 0xD928C520;   // unlock
  while (!(WDOG3_CS & WDOG_CS_ULK))
    ;
  WDOG3_TOVAL = 1280;
  WDOG3_WIN = 0;
  WDOG3_CS = WDOG_CS_CMD32EN | WDOG_CS_PRES | WDOG_CS_CLK(1) | WDOG_CS_UPDATE |
    WDOG_CS_INT | WDOG_CS_EN;
  __enable_irq();
  while (!(WDOG3_CS & WDOG_CS_RCS))
    ;
  NVIC_ENABLE_IRQ(IRQ_RTWDOG);
}

FLASHMEM void hangWatchStop()
{
  __disable_irq();
  WDOG3_CNT = 0xD928C520;
  while (!(WDOG3_CS & WDOG_CS_ULK))
    ;
  WDOG3_CS = WDOG_CS_CMD32EN | WDOG_CS_PRES | WDOG_CS_CLK(1) | WDOG_CS_UPDATE;
  __enable_irq();
}

FLASHMEM static void reportCrumbs(void (*line)(const char *), const uint32_t *crumbs,
                                  uint32_t mask)
{
  char buf[120];
  snprintf(buf, sizeof(buf), "phase=$%03lX pc=%02lX/%04lX",
           (unsigned long)crumbs[HW_PHASE - 1],
           (unsigned long)(crumbs[HW_PC - 1] >> 16), (unsigned long)(crumbs[HW_PC - 1] & 0xFFFF));
  line(buf);
  if (mask & (1 << (HW_ARMPC - 1))) {
    snprintf(buf, sizeof(buf), "watchdog found ARM pc=$%08lX", (unsigned long)crumbs[HW_ARMPC - 1]);
    line(buf);
  } else
    line("the watchdog's interrupt didn't run");
}

FLASHMEM void hangWatchReport(void (*line)(const char *))
{
  char buf[120];
  snprintf(buf, sizeof(buf), "reset cause SRSR=$%08lX%s%s%s%s", (unsigned long)resetCause,
           (resetCause & SRC_SRSR_WDOG3_RST_B) ? " watchdog(3)" : "",
           (resetCause & SRC_SRSR_WDOG_RST_B) ? " watchdog(1/2)" : "",
           (resetCause & SRC_SRSR_LOCKUP_SYSRESETREQ) ? " software/lockup" : "",
           (resetCause & SRC_SRSR_IPP_RESET_B) ? " power-on" : "");
  line(buf);
  // A PSRAM access that reached no chip since boot sets one of these
  // errors (bit 10 AHBBUSTIMEOUT, bit 11 SEQTIMEOUT)
  uint32_t intr = FLEXSPI2_INTR & (FLEXSPI_INTR_AHBBUSTIMEOUT | FLEXSPI_INTR_SEQTIMEOUT);
  snprintf(buf, sizeof(buf), "PSRAM timeouts: %s",
           intr ? "YES (a FLEXSPI2_INTR timeout flag is set)" : "none");
  line(buf);
  if (hadFault) {
    line("a fault (CrashReport) from before the reset:");
    char *p = crashText.buf;
    while (*p) {
      char *nl = strchr(p, '\n');
      if (nl)
        *nl = 0;
      char *cr = strchr(p, '\r');
      if (cr)
        *cr = 0;
      line(p);
      if (!nl)
        break;
      *nl = '\n';
      p = nl + 1;
    }
  }
  if (hadCrumbs) {
    line(crumbsBad ? "before the reset (checksum bad: reset while one was being written?):"
                   : "before the reset:");
    reportCrumbs(line, lastCrumbs, lastMask);
  } else
    line("no breadcrumbs from before this boot");
  volatile struct crashreport_breadcrumbs_struct *bc = CRUMBS;
  uint32_t now[6];
  for (int i = 0; i < 6; i++)
    now[i] = bc->value[i];
  line("now:");
  reportCrumbs(line, now, bc->bitmask);
}

#endif
