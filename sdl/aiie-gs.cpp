// The IIgs's front end. aiie-sdl's main() (sdl/aiie.cpp) calls
// runIIgs() when the IIgs is the machine to run: either with --gs,
// or when it was the last machine that ran (the BIOS's Machine row
// changes it).
//
//   ./aiie-sdl --gs [-d disk.po] [-3 disk.po]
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
// The clock chip's battery RAM (the Control Panel settings) is kept
// in ~/.aiie-gs-bram (next to the //e's prefs file, so --prefs moves
// them as a pair), or in the file given with -b. We read it at
// startup and write it back when the emulator quits. If the file is
// missing or isn't 256 bytes, we start with ROM 3's defaults.
//
// The rest of the IIgs's settings (the volume, the BIOS's speed, the
// window size, and the disks) are kept in ~/.aiie-gs and anything on
// the command line overrides them.
//
// The debug socket (-p) answers Q, P, and B. Its other commands are
// only for the //e for now.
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
// -character, or text for f10, up, down, left, right, ret, esc, del, tab.
// f9 saves the printer's roll to page-N.png files
//
// "png=file" saves the window to a PNG
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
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
#include "apple/uthernet2.h"
#include "sdl-uthernet2.h"
#include "bios.h"
#include "physicalkeyboard.h"
#include "iigs/gsbiosmachine.h"
#include "nix-prefs.h"
#include "debug-socket.h"
#include "sdl-printer.h"
#include "parallelcard.h"
#include "imagewriter.h"
#include "aiie-gs.h"
#include "iigs/gsrom-rom.h"


// One video frame: 262 lines of 65 Mega II cycles, 14 master clocks each
#define TICKS_PER_FRAME (262 * 65 * 14)
#define MASTER_HZ 14318180.0

static GSMMU mmu;
static Cpu816 cpu;
extern BIOS bios;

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

static void gsBIOSKey(uint8_t k)
{
  biosKeys.push(k);
}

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

// Whether openBIOS() has run for the BIOS that's up. The debug
// socket's B raises g_biosInterrupt on its own, so the main loop
// checks /this/ to catch /that/.
static bool biosUp = false;

static void openBIOS()
{
  g_biosInterrupt = true;
  biosUp = true;
  held.clear();
  mmu.adb.keyUp();
}

// Restore state from before openBIOS() was called. Real-time clock is
// restarted so we don't race to make up for time spent in the BIOS.
static void saveNetworkSettings();

static void closeBIOS(Uint64 &start, int64_t &frames)
{
  g_biosInterrupt = false;
  biosUp = false;
  held.clear();
  mmu.adb.keyUp();
  mmu.adb.setModifiers(modifiersFor(SDL_GetModState()));
  g_speaker->reset();
  saveNetworkSettings();
  start = SDL_GetPerformanceCounter();
  frames = 0;
}

static void handleKey(const SDL_KeyboardEvent &e)
{
  uint16_t mod = SDL_GetModState();

  // The printer window, as on the //e (sdl-keyboard.cpp): F9 saves
  // the roll, and while the roll is full (the IIgs waits) or the
  // window has the focus, S saves, C clears, and the arrows
  // scroll. (Those keys don't reach the IIgs.)
  SDLPrinter *pr = (SDLPrinter *)g_printer;
  if (pr && e.type == SDL_KEYDOWN && e.keysym.sym == SDLK_F9) {
    pr->savePng();
    return;
  }
  if (pr && (pr->isHalted() || pr->isFocused())) {
    if (e.type == SDL_KEYDOWN) {
      switch (e.keysym.sym) {
      case SDLK_s: pr->savePng(); break;
      case SDLK_c: pr->clear(); break;
      case SDLK_UP: pr->scrollByRows(-40); break;
      case SDLK_DOWN: pr->scrollByRows(40); break;
      default: break;
      }
    }
    return;
  }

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
  if (k == "tab") return PK_TAB;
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
          "usage: %s --gs [-d image] [-3 image] [-5 image] [-b bram] [-x seconds]\n"
          "       [-o shot.png] [-m script] [-k script] [-p port] [-t title] [--prefs file]\n"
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

static std::string gsBramPath;
static SDLDisplay *gsDisplay = NULL;
static HD32 *gsHD32 = NULL;
static GSBIOSMachine *gsMachine = NULL;
static Uthernet2 *gsUthernet = NULL;

// The Uthernet II's slot changed (or was set from the prefs). The
// network (the //e's NAT, see sdl-uthernet2.cpp) starts the first time
// there's a card.
static void uthernetSlotChanged(uint8_t slot)
{
  if (slot && !g_uthernet)
    g_uthernet = new SDLUthernet2();
}

static void readNetworkSettings()
{
  NixPrefs np;
  prefs_t p;
  if (!np.readPrefs(&p))
    return;
  if (p.version >= 11) {
    strncpy(g_natFwd, p.natFwd, sizeof(g_natFwd) - 1);
    g_natFwd[sizeof(g_natFwd) - 1] = 0;
    g_natPortOffset = p.natPortOffset;
  }
  if (p.version >= 12) {
    strncpy(g_natSubnet, p.natSubnet, sizeof(g_natSubnet) - 1);
    g_natSubnet[sizeof(g_natSubnet) - 1] = 0;
  }
}

static void saveNetworkSettings()
{
  NixPrefs np;
  prefs_t p;
  if (!np.readPrefs(&p))
    return;
  if (p.version >= 12 && !strcmp(p.natFwd, g_natFwd) && !strcmp(p.natSubnet, g_natSubnet) &&
      p.natPortOffset == g_natPortOffset)
    return;
  strncpy(p.natFwd, g_natFwd, sizeof(p.natFwd) - 1);
  p.natFwd[sizeof(p.natFwd) - 1] = 0;
  strncpy(p.natSubnet, g_natSubnet, sizeof(p.natSubnet) - 1);
  p.natSubnet[sizeof(p.natSubnet) - 1] = 0;
  p.natPortOffset = g_natPortOffset;
  p.version = PREFSVERSION;
  np.writePrefs(&p);
}
static bool gsRunning = false;

static void copyPath(char *to, const char *from)
{
  strncpy(to, from ? from : "", GSPREFS_PATH - 1);
  to[GSPREFS_PATH - 1] = 0;
}

static void gsShutdown()
{
  if (!gsRunning)
    return;
  gsRunning = false;

  if (!gsBramPath.empty())
    saveBram(gsBramPath.c_str());
  if (!mmu.iwm.flush())
    fprintf(stderr, "couldn't write a disk image\n");

  gsprefs_t p;
  memset(&p, 0, sizeof(p));
  p.volume = g_volume;
  p.speed = (uint16_t)(g_speed / (1023000 / 2));
  if (gsMachine) {
    p.slotUthernet = gsMachine->uthernetSlot();
    p.slotParallel = gsMachine->parallelSlot();
  }
  if (gsDisplay) {
    int w, h;
    SDL_GetWindowSize(gsDisplay->getWindow(), &w, &h);
    p.windowWidth = w;
    p.windowHeight = h;
  }
  for (int i = 0; i < 2; i++) {
    copyPath(p.disk35[i], mmu.iwm.drive35[i].diskName());
    copyPath(p.disk525[i], mmu.iwm.drive525[i].diskName());
    if (gsHD32)
      copyPath(p.hd[i], gsHD32->diskName(i));
  }
  if (!NixPrefs::writeGSPrefs(&p))
    fprintf(stderr, "couldn't save the IIgs's settings\n");

  saveMachineChoice(g_runMachine);
}

static bool printerEvent(const SDL_Event &e, SDLPrinter *printer)
{
  uint32_t id = printer->windowID();
  if (!id)
    return false;
  switch (e.type) {
  case SDL_MOUSEBUTTONDOWN:
  case SDL_MOUSEBUTTONUP:
    if (e.button.windowID != id)
      return false;
    if (e.type == SDL_MOUSEBUTTONDOWN)
      printer->focusWindow();
    return true;
  case SDL_MOUSEMOTION:
    return e.motion.windowID == id;
  case SDL_MOUSEWHEEL:
    if (e.wheel.windowID != id)
      return false;
    printer->scrollByRows(-e.wheel.y * 48);
    return true;
  }
  return false;
}

int runIIgs(int argc, char *argv[], long debugPort, const char *title,
            MachineSwitcher *switcher)
{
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

  while ((ch = getopt(argc, argv, "d:3:5:b:x:o:m:k:")) != -1) {
    switch (ch) {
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
  if (optind < argc)
    usage(argv[0]);

  gsprefs_t prefs;
  bool havePrefs = NixPrefs::readGSPrefs(&prefs);
  if (!havePrefs)
    memset(&prefs, 0, sizeof(prefs));

  if (bramPath.empty())
    bramPath = NixPrefs::path("-gs-bram");

  mmu.loadROM(gsRomData, sizeof(gsRomData));

  // The HD32 card's boot code jumps to the floppy's slot when it has no
  // image, and that's slot 6 on the gs. These are the //e's globals,
  // and the //e's prefs aren't read (or written) while the IIgs runs, so
  // we populate it here.
  g_slotDiskII = 6;
  g_slotHD32 = 7;
  if (havePrefs)
    g_volume = prefs.volume;
  // The BIOS's speed, in the //e's steps of half the real speed (2 is 1x,
  // and 0 is 'use default' as a transitional value)
  uint32_t speedSteps = (havePrefs && prefs.speed) ? prefs.speed : 2;
  if (speedSteps > C_FASTEST)
    speedSteps = C_FASTEST;
  g_speed = speedSteps * (1023000 / 2);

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

  // The disk images open through the file manager (diskName() asks it
  // for the name), so it has to exist before any of them go in
  g_filemanager = new NixFileManager();

  // The disks from last run, and then the command line can override
  for (int i = 0; i < 2; i++) {
    if (prefs.disk35[i][0] && mmu.iwm.drive35[i].present &&
        !mmu.iwm.drive35[i].insert(prefs.disk35[i]))
      fprintf(stderr, "%s: couldn't put it back in the 3.5\" drive\n", prefs.disk35[i]);
    if (prefs.disk525[i][0] && !mmu.iwm.drive525[i].insert(prefs.disk525[i]))
      fprintf(stderr, "%s: couldn't put it back in the 5.25\" drive\n", prefs.disk525[i]);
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
  SDL_SetWindowTitle(display->getWindow(), title ? title : "Aiie! IIgs");
  if (havePrefs)
    display->setWindowSize(prefs.windowWidth, prefs.windowHeight);
  display->clrScr(c_black);
  SDL_StopTextInput();   // we read keys, not text
  g_speaker = new SDLGSSpeaker(&mmu.doc);
  g_speaker->begin();

  GSSlotBus slotBus(&mmu);
  HD32 hd32(&slotBus);
  // With no disk in it, the card's ROM hands the boot back to the ROM's
  // slot scan, which goes on to the slots below it
  hd32.setEnabled(1);
  mmu.insertCard(7, &hd32);
  for (int i = 0; i < 2; i++)
    if (prefs.hd[i][0])
      hd32.insertDisk(i, prefs.hd[i]);
  if (diskPath)
    hd32.insertDisk(0, diskPath);

  GSDisplay *video = new GSDisplay(&mmu);   // its frame is 750K
  gsBramPath = bramPath;
  loadBram(bramPath.c_str());
  cpu.SetBus(&mmu);
  mmu.setCpu(&cpu);
  cpu.Reset();

  g_display = display;
  g_keyboard = &biosKeys;
  GSBIOSMachine biosMachine(&mmu, &cpu, &hd32);
  bios.setMachine(&biosMachine);
  bios.setSwitcher(switcher);
  gsMachine = &biosMachine;

  readNetworkSettings();
  gsUthernet = new Uthernet2(&slotBus);
  biosMachine.setUthernet(gsUthernet, havePrefs ? prefs.slotUthernet : 0,
                          uthernetSlotChanged);
  if (!g_printer)
    g_printer = new SDLPrinter();
  SDLPrinter *printer = (SDLPrinter *)g_printer;
  biosMachine.setParallel(new ParallelCard(), havePrefs ? prefs.slotParallel : 0);
  // An ImageWriter II on the printer port (port 1)
  mmu.scc.attach(0, new ImageWriter());

  // From here on a quit (even the debug socket's exit()) saves
  // everything
  gsDisplay = display;
  gsHD32 = &hd32;
  gsRunning = true;
  atexit(gsShutdown);

  g_debugSocket.setIIgs(gsBIOSKey);
  g_debugSocket.listenOn((uint16_t)debugPort);

  bool running = true;
  Uint64 start = SDL_GetPerformanceCounter();
  Uint64 keys_began = start;   // the key script's clock
  double perfHz = (double)SDL_GetPerformanceFrequency();
  int64_t frames = 0;
  double shown = 0;   // when we last drew, in seconds since start

  while (running) {
    g_debugSocket.poll();
    if (g_biosInterrupt && !biosUp)
      openBIOS();

    double real = (SDL_GetPerformanceCounter() - keys_began) / perfHz;
    while (nextKeyStep < keyScript.size() && keyScript[nextKeyStep].when <= real) {
      const std::string &k = keyScript[nextKeyStep++].key;
      int c = scriptKey(k);
      if (k == "quit") {
        running = false;
      } else if (k == "f10") {
        if (!g_biosInterrupt)
          openBIOS();
      } else if (k == "f9") {
        printer->savePng();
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

    if (printer->isHalted()) {
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT)
          running = false;
        else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
          handleKey(e.key);
        else
          printerEvent(e, printer);
      }
      printer->update();
      SDL_Delay(33);
      start = SDL_GetPerformanceCounter();
      frames = 0;
      continue;
    }

    int64_t target = mmu.ticks + TICKS_PER_FRAME;
    bool net = biosMachine.uthernetSlot() != 0;
    while (mmu.ticks < target) {
      int64_t until = target;
      if (net) {
        gsUthernet->tick(mmu.megaCycles());
        if (mmu.ticks + 4 * 65 * 14 < target)
          until = mmu.ticks + 4 * 65 * 14;
      }
      while (mmu.ticks < until) {
        // A 65816 in WAI or STP makes no bus cycles, so the clock (and the
        // interrupts that would wake it) has to move on without it. Once
        // an interrupt is pending, step() wakes it from WAI.
        if (cpu.stopped || (cpu.waiting && !cpu.irqPending && !cpu.nmiPending))
          mmu.idle(until);
        else
          cpu.step();
      }
    }

    g_speaker->maintainSpeaker(mmu.megaCycles(), 0);
    frames++;

    // The BIOS's speed is a multiple of the real machine's (g_speed is
    // in the //e's terms, where 1023000 is 1x). Above 1x we run several
    // of the IIgs's frames for each one we draw, so the window still
    // updates about 60 times a second, and so do the host's events.
    double speed = g_speed / 1023000.0;
    double now = (SDL_GetPerformanceCounter() - start) / perfHz;
    if (speed <= 1 || now - shown >= 0.015) {
      shown = now;

      video->draw();
      display->cacheFrame(&video->frame[0][0], GS_FRAME_W, GS_FRAME_H);
      display->blit();
      printer->update();

      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT)
          running = false;
        else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
          handleKey(e.key);
        else if (printerEvent(e, printer))
          ;   // the printer window's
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
    }

    while (nextMouseStep < mouseScript.size() &&
           mouseScript[nextMouseStep].when <= mmu.ticks / MASTER_HZ) {
      MouseStep &m = mouseScript[nextMouseStep++];
      mmu.adb.mouseMove(m.dx, m.dy);
      mmu.adb.mouseButton(m.button);
    }

    if (quitAfter > 0 && mmu.ticks / MASTER_HZ >= quitAfter)
      running = false;

    // Hold to real time: frame n is due at n frame lengths after we
    // began, divided by the speed. When the host can't keep up, we just
    // run as fast as we can.
    // closeBIOS() starts counting from zero again after a speed change.
    double due = frames * (TICKS_PER_FRAME / MASTER_HZ) / speed;
    now = (SDL_GetPerformanceCounter() - start) / perfHz;
    if (g_speed < SPEED_FASTEST && due > now)
      SDL_Delay((Uint32)((due - now) * 1000));
  }

  if (pngPath && !display->savePng(pngPath))
    fprintf(stderr, "%s: couldn't save the screen\n", pngPath);

  gsShutdown();
  gsDisplay = NULL;
  gsHD32 = NULL;
  gsMachine = NULL;
  delete display;   // and SDL_Quit
  return 0;
}
