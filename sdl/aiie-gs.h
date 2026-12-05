#ifndef __AIIE_GS_H
#define __AIIE_GS_H

#include <stdint.h>

class MachineSwitcher;

int runIIgs(int argc, char *argv[], long debugPort, const char *title,
            MachineSwitcher *switcher);

// The machine that's running now
extern uint8_t g_runMachine;

void saveMachineChoice(uint8_t machine);

#endif
