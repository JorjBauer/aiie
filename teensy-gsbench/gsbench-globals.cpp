#include "globals.h"

FileManager *g_filemanager = NULL;
PhysicalSpeaker *g_speaker = NULL;
Cpu *g_cpu = NULL;
VMui *g_ui = NULL;
int8_t g_volume = 7;

// Disk35 writes its image back with pwrite(), which doesn't exist in the
// Teensy's C library. Force it to link; we don't use writeback in the bench
// anyway.
//
// FIXME: the real port needs Disk35 to read and write its image
// through g_filemanager (the SD card). If tests start testing writes
// obviously we need it.
#include <sys/types.h>
extern "C" ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
  return -1;
}
