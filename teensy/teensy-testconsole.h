#ifndef __TEENSY_TESTCONSOLE_H
#define __TEENSY_TESTCONSOLE_H

#include <stdint.h>

class BIOSMachine;

// A console on the USB serial port for automated tests (as run from
// util/teensy-test.pl). It's only in builds made with
// -DAIIE_TEST_CONSOLE, built like this:
//
//   make teensy-upload TEENSY_EXTRA_FLAGS=-DAIIE_TEST_CONSOLE
//
// Commands are line-oriented; every reply line starts with "tc ", and
// each command ends with "tc OK" or "tc ERR <why>". Keys can have
// escapes: \r Return, \e Escape, \t Tab, \d Delete, \U \D \L \R the
// arrows, \\ a backslash, and \xNN any code.
//
//   ping            "tc pong <machine> <firmware version>"
//   K <keys>        type keys into the machine (paced, so none are lost)
//   B <keys>        open the BIOS and send it keys
//   T               the text screen, as "tc |...|" lines
//   S               status: machine, emulated seconds, BIOS up, battery
//   I <drive> <path>  put an image from the SD card in a BIOS drive (0 up)
//   E <drive>       eject that drive
//   R               warm reset (Control-Reset)
//   C               cold reboot
//   C e             cold reboot, ejecting the disks 
//   N [host|join]   the network: the ESP-01 link, its Wi-Fi, and its counts
//                   (optional DNS host lookup via ESP; or a Wi-Fi join with 
//                   the saved network name and password)
//   X iie|gs        switch machines (the Teensy restarts)
//   D               the drives, their slots, and their images
//   W <ms>          stall the main loop that long (to check the hang watch)
//   H               why the Teensy last reset, and the breadcrumbs from
//                   before it (with -DAIIE_HANG_WATCH; see teensy-hangwatch.h)
//   F 1 | F 2       fail on purpose, to check what H reports: 1 faults,
//                   2 spins with interrupts off

struct TestConsoleHooks {
  const char *machine;                    // "iie" or "gs"
  void (*keyDown)(uint8_t k);
  void (*keyUp)(uint8_t k);
  void (*biosKey)(uint8_t k);             // a key for the BIOS, while it's up
  uint8_t (*textScreen)(char out[24][80]);  // returns the columns, 40 or 80
  double (*seconds)();                    // emulated seconds since power on
  float (*battery)();                     // the cell's volts, 0 if unread
  BIOSMachine *bios;
};

#ifdef AIIE_TEST_CONSOLE
void testConsoleSetHooks(const TestConsoleHooks *h);
void testConsolePoll();
#else
static inline void testConsoleSetHooks(const TestConsoleHooks *h) {}
static inline void testConsolePoll() {}
#endif

#endif
