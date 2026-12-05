// aiie-gs-sdl: the IIgs in an SDL window!
//
// Until I unify it all, the IIgs needs a new front-end. Since I don't
// understand how I'd unify it (architecturally) I'm starting with
// this independent binary.
//
// The pattern is aiie-sdl's; this bundles a 65816, GSMMU, and
// GSDisplay drawn through SDLDisplay. That means it's also missing
// the debugger, debug socket, prefs, and so on. I also haven't
// figured out what to do about the rom yet so give it a path to a ROM 3
// image (see tests/test-gsrom.cpp where I built it from two chip dumps).
//
//   ./aiie-gs-sdl -r rom3.bin [-d disk.po] [-3 disk.po]
//
// With -d, the image goes in aiie's HD32 hard-disk card in slot 7 (ROM
// 3 sets slot 7 to "Your Card" by default), so the ROM's slot scan
// boots from it. Without -d, the card is there with no disk in it, and
// the scan continues down the slots.
//
// With -3, an 800K (or 400K) image goes in the first 3.5" drive, which
// the ROM boots from in slot 5 when there's no disk in slot 7. Changes
// to the disk are written back to the image when the emulator quits.
//
// With -5, a 5.25" image (.woz, .dsk, .do, .po, or .nib) goes in the
// first 5.25" drive, which the ROM boots from in slot 6. Without it,
// there's no 5.25" drive. Changes are written back a second after the
// drive's motor turns off, and when the emulator quits.
//
// The keyboard emulates a US ADB keyboard: Command is the Mac's
// Command key, Option is Option, and F12 is Reset (with Control, as
// on the IIgs).
//
// The host's mouse is the ADB mouse whenever the pointer is in the
// window. It isn't captured, so the two pointers drift apart at the
// edges of the window.
//
// -m scripts the mouse, for testing without anyone at the window: a
// list of "seconds,dx,dy,button" separated by semicolons. At each
// emulated time it moves the mouse by dx and dy and sets the button
// (1 is down). The host's mouse is ignored while a script is given.
//
// A game controller works as a joystick - its left stick as paddles
// 0 and 1, right stick as paddles 2 and 3, and A/B/X/Y as switches
// 0 through 3. The d-pad is the left stick, digitally on or off.
// Uses the first controller it finds. (Command and option still
// work as switches 0 and 1 as on a real keyboard, and as in the //e
// version.)
//
// The clock chip's battery RAM (the Control Panel settings) is kept in
// ~/.aiie-gs-bram, or in the file given with -b. We read it at startup
// and write it back when the emulator quits. If the file is missing
// or isn't 256 bytes, we start with ROM 3's defaults.
//
// The speaker and the Ensoniq DOC play through SDL audio.
//
// BIOS opens with F10, like aiie-sdl; when I get to the electron
// build this will probably be an issue, because I hijacked
// command-control-escape which is the IIgs's actual key
// combination. Sorry, later me!
//
// -k: scripts keystrokes, a list of "seconds,key" separated by
// -semicolons (seconds are "real seconds since launch"). Key is one
// -character, or text for f10, up, down, left, right, ret, esc, del.
//
// "png=file" saves the window to a PNG
//
//
// FIXME: the BIOS's settings (the volume) and the disks it puts in
// aren't kept between runs, because aiie-gs has no prefs yet.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <set>
#include <string>
#include <vector>

#include <SDL.h>

#include "cpu816.h"
#include "globals.h"
#include "physicaldisplay.h"
#include "sdl-display.h"
#include "appledisplay.h"   // c_black and the display types
#include "iigs/gsmmu.h"
#include "iigs/gsdisplay.h"
#include "nix/nix-filemanager.h"
#include "apple/hd32.h"
#include "sdl-gs-speaker.h"
#include "bios.h"
#include "physicalkeyboard.h"
#include "iigs/gsbiosmachine.h"

// What SDLDisplay reads from aiie-sdl's globals. RA8875 (800x480) is
// aiie-sdl's default window
bool use8875 = true;
uint8_t g_displayType = m_perfectcolor;
uint8_t g_luminanceCutoff = 128;

// These are in SDLDisplay's base class. The real ones
// (physicaldisplay.cpp) draw the //e's UI and need its VM, and we don't
// use that at all.
void PhysicalDisplay::redraw() {}
void PhysicalDisplay::drawCharacter(uint8_t, uint16_t, uint16_t, char) {}
void PhysicalDisplay::drawString(uint8_t, uint16_t, uint16_t, const char *) {}

// One video frame: 262 lines of 65 Mega II cycles, 14 master clocks each
#define TICKS_PER_FRAME (262 * 65 * 14)
#define MASTER_HZ 14318180.0

static GSMMU mmu;
static Cpu816 cpu;
static BIOS bios;

// The BIOS reads its keys through a PhysicalKeyboard. While it's up,
// handleKey() puts the keys here instead of sending them to the ADB.
// (The //e's SDLKeyboard keeps the same kind of ring for its BIOS.)
#define BIOS_KEYRING 32
class GSBIOSKeyboard : public PhysicalKeyboard {
 public:
  GSBIOSKeyboard() : PhysicalKeyboard(NULL) { head = tail = 0; }
  virtual void maintainKeyboard() {}
  virtual bool kbhit() { return head != tail; }
  virtual int8_t read() {
    if (head == tail)
      return PK_NONE;
    uint8_t k = ring[tail];
    tail = (uint8_t)((tail + 1) % BIOS_KEYRING);
    return (int8_t)k;
  }
  void push(uint8_t k) {
    uint8_t next = (uint8_t)((head + 1) % BIOS_KEYRING);
    if (next != tail) {
      ring[head] = k;
      head = next;
    }
  }

 private:
  uint8_t ring[BIOS_KEYRING];
  uint8_t head, tail;
};
static GSBIOSKeyboard biosKeys;

static SDL_GameController *pad = NULL;
static SDL_JoystickID padId = -1;

// A stick's axis, from -32768..32767 to a paddle's 0..255
static int16_t padAxis(SDL_GameControllerAxis a)
{
  int v = SDL_GameControllerGetAxis(pad, a);
  return (int16_t)((v + 32768) * 255 / 65535);
}

// The controller's state into the game I/O port. SDL sends an event
// only when something changes, so this reads all of it each time.
static void readPad()
{
  if (!pad) {
    for (int i = 0; i < 4; i++) {
      mmu.paddle[i] = GSMMU::NO_PADDLE;
      mmu.button[i] = false;
    }
    return;
  }
  mmu.paddle[0] = padAxis(SDL_CONTROLLER_AXIS_LEFTX);
  mmu.paddle[1] = padAxis(SDL_CONTROLLER_AXIS_LEFTY);
  mmu.paddle[2] = padAxis(SDL_CONTROLLER_AXIS_RIGHTX);
  mmu.paddle[3] = padAxis(SDL_CONTROLLER_AXIS_RIGHTY);
  if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT))
    mmu.paddle[0] = 0;
  if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT))
    mmu.paddle[0] = 255;
  if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_UP))
    mmu.paddle[1] = 0;
  if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN))
    mmu.paddle[1] = 255;

  static const SDL_GameControllerButton switches[4] = {
    SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B,
    SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y
  };
  for (int i = 0; i < 4; i++)
    mmu.button[i] = SDL_GameControllerGetButton(pad, switches[i]);
}

// Use the controller at this joystick index
static void openPad(int index)
{
  if (pad || !SDL_IsGameController(index))
    return;
  pad = SDL_GameControllerOpen(index);
  if (!pad)
    return;
  padId = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad));
  const char *name = SDL_GameControllerName(pad);
  fprintf(stderr, "game controller: %s\n", name ? name : "(no name)");
  readPad();
}

// SDL sends an "added" event for each controller that's already plugged
// in when it starts, so this is how we find the first one
static void padEvent(const SDL_Event &e)
{
  switch (e.type) {
  case SDL_CONTROLLERDEVICEADDED:
    openPad(e.cdevice.which);
    break;
  case SDL_CONTROLLERDEVICEREMOVED:
    if (pad && e.cdevice.which == padId) {
      SDL_GameControllerClose(pad);
      pad = NULL;
      fprintf(stderr, "game controller disconnected\n");
      padId = -1;
      readPad();
      for (int i = 0; i < SDL_NumJoysticks() && !pad; i++)
        openPad(i);
    }
    break;
  case SDL_CONTROLLERAXISMOTION:
    if (pad && e.caxis.which == padId)
      readPad();
    break;
  case SDL_CONTROLLERBUTTONDOWN:
  case SDL_CONTROLLERBUTTONUP:
    if (pad && e.cbutton.which == padId)
      readPad();
    break;
  }
}

// Shifted digits and punctuation on a US keyboard
static uint8_t shifted(uint8_t c)
{
  static const char from[] = "1234567890-=[]\\;',./`";
  static const char to[]   = "!@#$%^&*()_+{}|:\"<>?~";
  for (int i = 0; from[i]; i++)
    if (from[i] == c) return to[i];
  return c;
}

// The ASCII a key generates, as the ADB microcontroller would
// translate it, or -1 for a key that generates nothing. The codes for
// Delete and the arrows are from the Hardware Reference, Appendix D
// (pp. 263-266).
static int asciiFor(SDL_Keycode k, uint16_t mod, bool *keypad)
{
  *keypad = false;
  int c = -1;
  switch (k) {
  case SDLK_RETURN: c = 0x0D; break;
  case SDLK_TAB: c = 0x09; break;
  case SDLK_ESCAPE: c = 0x1B; break;
  case SDLK_BACKSPACE:          // the Mac's "delete"
  case SDLK_DELETE: c = 0x7F; break;
  case SDLK_LEFT: c = 0x08; break;
  case SDLK_RIGHT: c = 0x15; break;
  case SDLK_UP: c = 0x0B; break;
  case SDLK_DOWN: c = 0x0A; break;
  // FIXME: the keypad's Clear key
  case SDLK_KP_ENTER: c = 0x0D; *keypad = true; break;
  case SDLK_KP_PERIOD: c = '.'; *keypad = true; break;
  case SDLK_KP_PLUS: c = '+'; *keypad = true; break;
  case SDLK_KP_MINUS: c = '-'; *keypad = true; break;
  case SDLK_KP_MULTIPLY: c = '*'; *keypad = true; break;
  case SDLK_KP_DIVIDE: c = '/'; *keypad = true; break;
  case SDLK_KP_EQUALS: c = '='; *keypad = true; break;
  default:
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) {
      c = '1' + (k - SDLK_KP_1);
      *keypad = true;
    } else if (k == SDLK_KP_0) {
      c = '0';
      *keypad = true;
    } else if (k >= 'a' && k <= 'z') {
      c = k;
      if (mod & (KMOD_SHIFT | KMOD_CAPS)) c -= 0x20;
    } else if (k >= ' ' && k < 0x7F) {
      c = k;
      if (mod & KMOD_SHIFT) c = shifted(c);
    }
    // Control-@ through Control-_ (Table D-6, p. 263)
    if (c >= 0x40 && (mod & KMOD_CTRL))
      c &= 0x1F;
  }
  return c;
}

static uint8_t modifiersFor(uint16_t mod)
{
  uint8_t m = 0;
  if (mod & KMOD_SHIFT) m |= ADBMOD_SHIFT;
  if (mod & KMOD_CTRL) m |= ADBMOD_CONTROL;
  if (mod & KMOD_CAPS) m |= ADBMOD_CAPSLOCK;
  if (mod & KMOD_ALT) m |= ADBMOD_OPTION;
  if (mod & KMOD_GUI) m |= ADBMOD_COMMAND;
  return m;
}

// The keys we've sent that are still down, so the any-key-down flag
// stays on until the last of them is released
static std::set<SDL_Keycode> held;

static void openBIOS()
{
  g_biosInterrupt = true;
  held.clear();
  mmu.adb.keyUp();
}

// Restore state from before openBIOS() was called. Real-time clock is
// restarted so we don't race to make up for time spent in the BIOS.
static void closeBIOS(Uint64 &start, int64_t &frames)
{
  g_biosInterrupt = false;
  held.clear();
  mmu.adb.keyUp();
  mmu.adb.setModifiers(modifiersFor(SDL_GetModState()));
  g_speaker->reset();
  start = SDL_GetPerformanceCounter();
  frames = 0;
}

static void handleKey(const SDL_KeyboardEvent &e)
{
  uint16_t mod = SDL_GetModState();

  if (g_biosInterrupt) {
    // ADB codes for arrows, Delete, Return, Esc, usw. (physicalkeyboard.h)
    bool keypad;
    int c = asciiFor(e.keysym.sym, mod, &keypad);
    if (e.type == SDL_KEYDOWN && c >= 0)
      biosKeys.push((uint8_t)c);
    return;
  }

  if (e.keysym.sym == SDLK_F10) {
    if (e.type == SDL_KEYDOWN && !e.repeat)
      openBIOS();
    return;
  }

  mmu.adb.setModifiers(modifiersFor(mod));

  // Control-Reset: the microcontroller pulls the RESET line (Firmware
  // Reference p. 175, Table 8-1). The ROM looks at the Command key to
  // choose boot mode (p. 112).
  if (e.keysym.sym == SDLK_F12) {
    if (e.type == SDL_KEYDOWN && !e.repeat && (mod & KMOD_CTRL)) {
      mmu.Reset();
      cpu.Reset();
    }
    return;
  }

  bool keypad;
  int c = asciiFor(e.keysym.sym, mod, &keypad);
  if (c < 0)
    return;
  if (e.type == SDL_KEYDOWN) {
    // FIXME: a repeat is SDL's (the host's) delay and rate, not the
    // ones the microcontroller's configuration bytes should set
    held.insert(e.keysym.sym);
    mmu.adb.keyDown(c, keypad);
  } else {
    held.erase(e.keysym.sym);
    if (held.empty())
      mmu.adb.keyUp();
  }
}

// The window doubles each line, so the mouse moves half as far down as
// across. We keep the odd half pixel for the next move.
static void mouseMotion(int xrel, int yrel)
{
  static int halfY = 0;
  halfY += yrel;
  int dy = halfY / 2;
  halfY -= dy * 2;
  mmu.adb.mouseMove(xrel, dy);
}

// One step of a -m script
struct MouseStep {
  double when;
  int dx, dy;
  bool button;
};

static bool parseMouseScript(const char *s, std::vector<MouseStep> *steps)
{
  while (*s) {
    MouseStep m;
    int b, used;
    if (sscanf(s, "%lf,%d,%d,%d%n", &m.when, &m.dx, &m.dy, &b, &used) != 4)
      return false;
    m.button = b;
    steps->push_back(m);
    s += used;
    if (*s == ';') s++;
  }
  return true;
}

// "-k" actions, broken down into discrete steps
struct KeyStep {
  double when;
  std::string key;
};

static bool parseKeyScript(const char *s, std::vector<KeyStep> *steps)
{
  while (*s) {
    KeyStep k;
    int used;
    if (sscanf(s, "%lf,%n", &k.when, &used) != 1 || !used)
      return false;
    s += used;
    const char *end = strchr(s, ';');
    size_t n = end ? (size_t)(end - s) : strlen(s);
    if (!n)
      return false;
    k.key.assign(s, n);
    steps->push_back(k);
    s += n;
    if (*s == ';') s++;
  }
  return true;
}

// Translation for ADB key representation on the command line
static int scriptKey(const std::string &k)
{
  if (k.size() == 1) return (uint8_t)k[0];
  if (k == "up") return PK_UARR;
  if (k == "down") return PK_DARR;
  if (k == "left") return PK_LARR;
  if (k == "right") return PK_RARR;
  if (k == "ret") return PK_RET;
  if (k == "esc") return PK_ESC;
  if (k == "del") return PK_DEL;
  return -1;
}

// Reads the battery RAM from path, if it's there and the right size
static void loadBram(const char *path)
{
  FILE *f = fopen(path, "rb");
  if (!f)
    return;
  uint8_t b[257];
  size_t len = fread(b, 1, sizeof(b), f);
  fclose(f);
  if (len != 256) {
    fprintf(stderr, "%s: %lu bytes, not 256; using the default battery RAM\n",
            path, (unsigned long)len);
    return;
  }
  memcpy(mmu.rtc.bram, b, 256);
}

// Writes it to a temporary file first, so a failed write doesn't lose
// the old settings
static void saveBram(const char *path)
{
  std::string tmp = std::string(path) + ".new";
  FILE *f = fopen(tmp.c_str(), "wb");
  bool ok = f && fwrite(mmu.rtc.bram, 1, 256, f) == 256;
  if (f && fclose(f) != 0)
    ok = false;
  if (!ok || rename(tmp.c_str(), path) != 0) {
    fprintf(stderr, "%s: couldn't save the battery RAM\n", path);
    unlink(tmp.c_str());
  }
}

static void usage(const char *me)
{
  fprintf(stderr,
          "usage: %s -r rom [-d image] [-3 image] [-5 image] [-b bram] [-x seconds] [-o shot.png]\n"
          "       [-m script] [-k script]\n"
          "  -r  the 256K ROM 3 image\n"
          "  -d  a hard disk image, on the HD32 card in slot 7\n"
          "  -3  an 800K or 400K disk image, in the first 3.5\" drive\n"
          "  -5  a 5.25\" disk image (.woz, .dsk, .do, .po, or .nib), in the first 5.25\" drive\n"
          "  -b  the battery RAM file (default ~/.aiie-gs-bram)\n"
          "  -x  quit after this many emulated seconds\n"
          "  -o  save the screen to this PNG when it quits\n"
          "  -m  mouse script: \"seconds,dx,dy,button;...\"\n"
          "  -k  key script: \"seconds,key;...\" in real time (see aiie-gs.cpp)\n",
          me);
  exit(2);
}

int main(int argc, char *argv[])
{
  const char *romPath = NULL;
  const char *pngPath = NULL;
  const char *diskPath = NULL;
  const char *disk35Path = NULL;
  const char *disk525Path = NULL;
  std::string bramPath;
  double quitAfter = 0;
  std::vector<MouseStep> mouseScript;
  size_t nextMouseStep = 0;
  std::vector<KeyStep> keyScript;
  size_t nextKeyStep = 0;
  int ch;

  while ((ch = getopt(argc, argv, "r:d:3:5:b:x:o:m:k:")) != -1) {
    switch (ch) {
    case 'r': romPath = optarg; break;
    case 'd': diskPath = optarg; break;
    case '3': disk35Path = optarg; break;
    case '5': disk525Path = optarg; break;
    case 'b': bramPath = optarg; break;
    case 'x': quitAfter = atof(optarg); break;
    case 'o': pngPath = optarg; break;
    case 'm':
      if (!parseMouseScript(optarg, &mouseScript)) {
        fprintf(stderr, "-m: expected seconds,dx,dy,button;...\n");
        return 2;
      }
      break;
    case 'k':
      if (!parseKeyScript(optarg, &keyScript)) {
        fprintf(stderr, "-k: expected seconds,key;...\n");
        return 2;
      }
      break;
    default: usage(argv[0]);
    }
  }
  if (!romPath) usage(argv[0]);
  if (bramPath.empty()) {
    struct passwd *pw = getpwuid(getuid());
    if (pw)
      bramPath = std::string(pw->pw_dir) + "/.aiie-gs-bram";
  }

  FILE *f = fopen(romPath, "rb");
  if (!f) { perror(romPath); return 2; }
  std::vector<uint8_t> img(0x40001);
  size_t len = fread(&img[0], 1, img.size(), f);
  fclose(f);
  if (!mmu.loadROM(&img[0], len)) {
    fprintf(stderr, "%s: %lu bytes; a ROM 3 image is 262144\n", romPath,
            (unsigned long)len);
    return 2;
  }

#ifdef __APPLE__
  // On macOS, SDL's own driver for a PS4 controller over Bluetooth
  // (HIDAPI) gets input only the first time a program opens it after
  // it's paired. Once that program quits, nothing reads it until it's
  // paired again. The system's game controller framework doesn't have
  // that problem, so we use it. (SDL_JOYSTICK_HIDAPI=1 in the
  // environment still turns HIDAPI back on.)
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
#endif
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
    fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  if (disk35Path && !mmu.iwm.drive35[0].insert(disk35Path)) {
    fprintf(stderr, "%s: not a 400K or 800K block image\n", disk35Path);
    return 2;
  }
  if (disk525Path && !mmu.iwm.drive525[0].insert(disk525Path)) {
    fprintf(stderr, "%s: not a 5.25\" disk image\n", disk525Path);
    return 2;
  }

  SDLDisplay *display = new SDLDisplay();
  SDL_SetWindowTitle(display->getWindow(), "Aiie! IIgs");
  display->clrScr(c_black);
  SDL_StopTextInput();   // we read keys, not text
  g_speaker = new SDLGSSpeaker(&mmu.doc);
  g_speaker->begin();

  g_filemanager = new NixFileManager();
  GSSlotBus slotBus(&mmu);
  HD32 hd32(&slotBus);
  // With no disk in it, the card's ROM hands the boot back to the ROM's
  // slot scan, which goes on to the slots below it
  hd32.setEnabled(1);
  mmu.insertCard(7, &hd32);
  if (diskPath)
    hd32.insertDisk(0, diskPath);

  GSDisplay *video = new GSDisplay(&mmu);   // its frame is 750K
  if (!bramPath.empty())
    loadBram(bramPath.c_str());
  cpu.SetBus(&mmu);
  mmu.setCpu(&cpu);
  cpu.Reset();

  g_display = display;
  g_keyboard = &biosKeys;
  GSBIOSMachine biosMachine(&mmu, &cpu, &hd32);
  bios.setMachine(&biosMachine);

  bool running = true;
  Uint64 start = SDL_GetPerformanceCounter();
  Uint64 keys_began = start;   // the key script's clock
  double perfHz = (double)SDL_GetPerformanceFrequency();
  int64_t frames = 0;

  while (running) {
    double real = (SDL_GetPerformanceCounter() - keys_began) / perfHz;
    while (nextKeyStep < keyScript.size() && keyScript[nextKeyStep].when <= real) {
      const std::string &k = keyScript[nextKeyStep++].key;
      int c = scriptKey(k);
      if (k == "quit") {
        running = false;
      } else if (k == "f10") {
        if (!g_biosInterrupt)
          openBIOS();
      } else if (!k.compare(0, 4, "png=")) {
        if (!display->savePng(k.c_str() + 4))
          fprintf(stderr, "%s: couldn't save the screen\n", k.c_str() + 4);
      } else if (c < 0) {
        fprintf(stderr, "-k: there's no key called %s\n", k.c_str());
      } else if (g_biosInterrupt) {
        biosKeys.push((uint8_t)c);
      } else {
        mmu.adb.keyDown(c, false);
        mmu.adb.keyUp();
      }
    }

    if (g_biosInterrupt) {
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT)
          running = false;
        else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
          handleKey(e.key);
        else
          padEvent(e);
      }
      if (!bios.loop())
        closeBIOS(start, frames);
      SDL_Delay(33);
      continue;
    }

    int64_t target = mmu.ticks + TICKS_PER_FRAME;
    while (mmu.ticks < target) {
      // A 65816 in WAI or STP makes no bus cycles, so the clock (and the
      // interrupts that would wake it) has to move on without it. Once
      // an interrupt is pending, step() wakes it from WAI.
      if (cpu.stopped || (cpu.waiting && !cpu.irqPending && !cpu.nmiPending))
        mmu.idle(target);
      else
        cpu.step();
    }

    video->draw();
    display->cacheFrame(&video->frame[0][0], GS_FRAME_W, GS_FRAME_H);
    display->blit();
    g_speaker->maintainSpeaker(mmu.megaCycles(), 0);
    frames++;

    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_QUIT)
        running = false;
      else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
        handleKey(e.key);
      // With a mouse script, the host's mouse would move the pointer
      // out from under it (the window gets motion even in the background)
      else if (e.type == SDL_MOUSEMOTION && mouseScript.empty())
        mouseMotion(e.motion.xrel, e.motion.yrel);
      else if ((e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) &&
               mouseScript.empty())
        mmu.adb.mouseButton(e.type == SDL_MOUSEBUTTONDOWN);
      else
        padEvent(e);
    }

    while (nextMouseStep < mouseScript.size() &&
           mouseScript[nextMouseStep].when <= mmu.ticks / MASTER_HZ) {
      MouseStep &m = mouseScript[nextMouseStep++];
      mmu.adb.mouseMove(m.dx, m.dy);
      mmu.adb.mouseButton(m.button);
    }

    if (quitAfter > 0 && mmu.ticks / MASTER_HZ >= quitAfter)
      running = false;

    // Hold to real time: frame n is due at n frame lengths after we began
    double due = frames * (TICKS_PER_FRAME / MASTER_HZ);
    double now = (SDL_GetPerformanceCounter() - start) / perfHz;
    if (due > now)
      SDL_Delay((Uint32)((due - now) * 1000));
  }

  if (!bramPath.empty())
    saveBram(bramPath.c_str());
  if (!mmu.iwm.flush())
    fprintf(stderr, "couldn't write a disk image\n");

  if (pngPath && !display->savePng(pngPath))
    fprintf(stderr, "%s: couldn't save the screen\n", pngPath);

  delete display;   // and SDL_Quit
  return 0;
}
