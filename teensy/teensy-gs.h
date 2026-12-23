#ifndef __TEENSY_GS_H
#define __TEENSY_GS_H

#include <stdint.h>

class MachineSwitcher;

// Test hardware to see if we can run the IIgs - must have enough PSRAM,
// must have the ILI9341 panel.
bool gsCanRun();

// Returns NULL on success, or a string describing why it can't (and
// then nothing has been built, so the //e can start instead).
const char *gsSetup();

void gsLoop();

void saveMachineChoice(uint8_t machine);

extern MachineSwitcher *g_machineSwitcher;

// The machine running now (MACHINE_*)
extern uint8_t g_runMachine;

#endif
