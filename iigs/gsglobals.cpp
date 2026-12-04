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
