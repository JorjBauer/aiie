// The //e's globals (globals.cpp) shared with the IIgs.  The rest of
// globals.cpp brings the //e's VM with it, so the IIgs builds link
// this instead.

#include "globals.h"

FileManager *g_filemanager = NULL;

// No //e CPU and no //e UI. HD32 checks g_ui before it lights its
// activity light, and only reads g_cpu when it needs to
Cpu *g_cpu = NULL;
VMui *g_ui = NULL;

// HD32's boot code jumps to the floppy's slot when it has no image.
// That's the IIgs's own port 6 here.
uint8_t g_slotDiskII = 6;
uint8_t g_slotHD32 = 7;

PhysicalSpeaker *g_speaker = NULL;
int8_t g_volume = 7;

// Aiie's BIOS (bios.cpp) is now shared between the IIgs and the //e,
// dynamically showing the correct screens/options based on which VM
// is running.  But these have to exist for the BIOS to link.
PhysicalDisplay *g_display = NULL;
PhysicalKeyboard *g_keyboard = NULL;
PhysicalPaddles *g_paddles = NULL;
Uthernet2Interface *g_uthernet = NULL;
volatile uint8_t g_debugMode = D_NONE;
volatile bool g_biosInterrupt = false;
uint32_t g_speed = 1023000;
bool g_invertPaddleX = false;
bool g_invertPaddleY = false;
uint8_t g_slotParallel = 0;
uint8_t g_slotMouse = 0;
uint8_t g_slotMockingboard = 0;
uint8_t g_slotSoundSpeech = 0;
uint8_t g_slotUthernet = 0;
uint8_t g_slotSSC = 0;
char g_natFwd[48] = "";
uint16_t g_natPortOffset = 8000;
char g_natSubnet[16] = "10.0.2.0";
uint8_t g_ramworksSize = 0;
bool g_video7 = false;
