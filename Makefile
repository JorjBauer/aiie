LDFLAGS=-L/usr/local/lib -L/opt/homebrew/lib

# The machine's source lists live in aiie.mk, so other projects that
# build Aiie can share them. It's found next to this Makefile, which lets
# "make -f path/to/aiie/Makefile print-..." work from anywhere.
include $(dir $(lastword $(MAKEFILE_LIST)))aiie.mk

SDLLIBS=-lSDL2 -lpthread -lz

CFLAGS=-Wall -I/usr/include/SDL2 -I .. $(AIIE_CFLAGS) -I/usr/local/include/SDL2 -I/opt/homebrew/include/SDL2 -g -O2 -DSUPPRESSREALTIME -DSTATICALLOC -DAIIE -DAIIE_DEBUGGER
CXXFLAGS=-Wall -I/usr/include/SDL2 -I .. $(AIIE_CFLAGS) -I/usr/local/include/SDL2 -I/opt/homebrew/include/SDL2 -g -O2 -DSUPPRESSREALTIME -DSTATICALLOC -DAIIE -DAIIE_DEBUGGER

TSRC=cpu.cpp util/testharness.cpp

COMMONSRCS=$(AIIE_CORE_SRCS)

COMMONOBJS=$(AIIE_CORE_OBJS)

SDLSRCS=sdl/sdl-speaker.cpp sdl/sdl-display.cpp sdl/sdl-keyboard.cpp sdl/sdl-paddles.cpp nix/nix-filemanager.cpp sdl/aiie.cpp sdl/sdl-printer.cpp nix/nix-clock.cpp nix/nix-prefs.cpp nix/debug-socket.cpp sdl/sdl-mouse.cpp sdl/sdl-uthernet2.cpp sdl/usernet-bsd.cpp

SDLOBJS=sdl/sdl-speaker.o sdl/sdl-display.o sdl/sdl-keyboard.o sdl/sdl-paddles.o nix/nix-filemanager.o sdl/aiie.o sdl/sdl-printer.o nix/nix-clock.o nix/nix-prefs.o nix/debug-socket.o sdl/sdl-mouse.o sdl/sdl-uthernet2.o sdl/usernet-bsd.o

# The IIgs, which aiie-sdl runs with --gs or from the BIOS's Machine
# row. These stay out of aiie.mk's core list so the other builds that
# share it don't get them.
GSOBJS=cpu816.o iigs/gsmmu.o iigs/scc8530.o iigs/adb.o iigs/iwm.o iigs/disk35.o iigs/disk525.o iigs/gsrtc.o iigs/doc5503.o iigs/gsdisplay.o iigs/gsbiosmachine.o sdl/sdl-gs-speaker.o sdl/aiie-gs.o

ROMS=apple/applemmu-rom.h apple/diskii-rom.h apple/parallel-rom.h apple/hd32-rom.h apple/mouse-rom.h apple/ssc-rom.h apple/sscrom-rom.h

# Some objects include the generated ROM headers, so every object waits
# for them. Without this a parallel build of a fresh tree compiles those
# files before the headers exist.
$(COMMONOBJS) $(SDLOBJS) $(GSOBJS): | roms
$(GSOBJS): | gsrom

# ---- Teensy 4.1 firmware build (via arduino-cli) ----
# The 'teensy' subdirectory is an Arduino sketch: teensy.ino plus symlinks to
# the shared sources and the Teensy-specific drivers. Historically it could
# only be built by opening it in the Arduino IDE; these targets drive
# arduino-cli instead so it can be built and flashed from the command line.
#
# Every setting below can be overridden on the command line, e.g.:
#   make teensy TEENSY_SPEED=600
#   make teensy-install PORT=/dev/cu.usbmodem12345
ARDUINO_CLI   ?= arduino-cli
TEENSY_BOARD  ?= teensy:avr:teensy41
# The Teensy 4.1 runs at 600MHz. The //e is fine at 528MHz (the README
# builds it at 528, "Faster"), but the IIgs runs too slowly at 528.
TEENSY_SPEED  ?= 600
TEENSY_OPT    ?= o2std
# usb=serial because keyboard input arrives via USBHost, not the device USB type
TEENSY_USB    ?= serial
TEENSY_FQBN   ?= $(TEENSY_BOARD):speed=$(TEENSY_SPEED),opt=$(TEENSY_OPT),usb=$(TEENSY_USB)
TEENSY_SKETCH ?= teensy
TEENSY_BUILD  ?= teensy/build
# Libraries pulled from the Arduino/Teensy environment (see README).
TEENSY_LIBS   ?= Time Bounce2 ILI9341_t3n
# Filename to write for the SD-card self-update ("Update firmware from SD").
TEENSY_SDIMAGE ?= AIIE.HEX
# Optional explicit upload port; if empty, the Teensy loader auto-detects a
# board in bootloader mode (you may need to press the button on the Teensy).
PORT          ?=

.PHONY: cpu816 fetch-ss816 test-cpu816 test-cpu816-selfcheck test-gsrom test-gshd test-gs35 test-gs525 test-gstext test-gsvideo test-gssmall test-gskbd test-gsdoc test-gsirq test-gsuthernet test-gsprinter test-gsrtc test-iwm
.PHONY: test-video7 test-vsplit test-floatingbus test-c800latch test-hd32rom test-mouserom test-parallelrom test-ssc test-sscrom test-monovideo roms firmware clean teensy teensy-libs teensy-upload teensy-install teensy-clean teensy-sdimage teensy-gsbench teensy-gsbench-upload gsrom

all:
	@echo You want \'make sdl\' or \'make teensy\'.

# "make -s print-AIIE_CORE_SRCS" prints one variable, for build scripts
# that can't include aiie.mk themselves
print-%:
	@echo $($*)

sdl: roms gsrom $(COMMONOBJS) $(SDLOBJS) $(GSOBJS)
	g++ $(LDFLAGS) $(SDLLIBS) -o aiie-sdl $(COMMONOBJS) $(SDLOBJS) $(GSOBJS)

# Optional extra compiler flags, e.g. diagnostics:
#   make teensy-install TEENSY_EXTRA_FLAGS=-DDEBUG_FlexSerial
TEENSY_EXTRA_FLAGS ?=
# The Teensy core's recipes don't use compiler.cpp.extra_flags, so they
# go in build.flags.dep (just -MMD on the Teensy 4.1)
TEENSY_EXTRA := $(if $(TEENSY_EXTRA_FLAGS),--build-property "build.flags.dep=-MMD $(TEENSY_EXTRA_FLAGS)",)

# Compile the Teensy firmware. ROM headers (built by 'roms') are symlinked
# into the sketch folder, so they must exist before arduino-cli runs.
teensy: roms gsrom
	$(ARDUINO_CLI) compile --fqbn $(TEENSY_FQBN) --library $(CURDIR)/wozzle --output-dir $(TEENSY_BUILD) $(TEENSY_EXTRA) $(TEENSY_SKETCH)

# One-time helper to install the libraries the sketch depends on.
teensy-libs:
	$(ARDUINO_CLI) lib install $(TEENSY_LIBS)

# Build and flash the board in one arduino-cli invocation. 'compile -u' is
# used (rather than a separate 'upload') because the Teensy loader resolves
# the firmware as {build.path}/{project}.hex from the compile step; a
# standalone 'upload --input-dir' hands it a path it can't find. The compile
# reuses arduino-cli's build cache, so this is fast after 'make teensy'.
# If the board isn't auto-detected, pass PORT=/dev/cu.usbmodemNNNN.
# teensy-install is an alias for teensy-upload.
teensy-upload teensy-install: roms gsrom
	$(ARDUINO_CLI) compile --fqbn $(TEENSY_FQBN) --library $(CURDIR)/wozzle -u $(if $(PORT),-p $(PORT),) $(TEENSY_EXTRA) $(TEENSY_SKETCH)

teensy-clean:
	rm -rf $(TEENSY_BUILD) $(GSBENCH_BUILD)

GSBENCH_BUILD ?= teensy-gsbench/build

teensy-gsbench: gsrom
	$(ARDUINO_CLI) compile --fqbn $(TEENSY_FQBN) --library $(CURDIR)/wozzle --output-dir $(GSBENCH_BUILD) teensy-gsbench

teensy-gsbench-upload: gsrom
	$(ARDUINO_CLI) compile --fqbn $(TEENSY_FQBN) --library $(CURDIR)/wozzle -u $(if $(PORT),-p $(PORT),) teensy-gsbench

# Build, then copy the firmware image to $(TEENSY_SDIMAGE) for SD-card
# self-update: drop that file in the root of the Teensy's MicroSD card and
# pick "Update firmware from SD" in the BIOS VM menu.
teensy-sdimage: teensy
	cp $(TEENSY_BUILD)/teensy.ino.hex $(TEENSY_SDIMAGE)
	@echo "Wrote $(TEENSY_SDIMAGE) -- copy it to the root of the Teensy SD card."

# The CPU harness links the CPU alone, so it gets the no-op debugger.
test: $(TSRC)
	g++ $(filter-out -DAIIE_DEBUGGER,$(CXXFLAGS)) -DEXIT_ON_ILLEGAL -DVERBOSE_CPU_ERRORS -DTESTHARNESS $(TSRC) -o testharness
	./testharness -f tests/6502_functional_test_verbose.bin -s 0x400 && \
	./testharness -f tests/65C02_extended_opcodes_test.bin -s 0x400 && \
	./testharness -f tests/65c02-all.bin -s 0x200

# Characterize DiskII's LSS read path and exercise the write path by
# round-tripping bytes through the LSS. It has no file manager, so
# WozSerializer leaves the wozzle library on POSIX file I/O.
DISKIITEST_SRCS = tests/test-diskii.cpp \
                  $(AIIE_DISK_SRCS) \
                  LRingBuffer.cpp vmram.cpp cpu.cpp lcg.cpp
DISKIITEST_FLAGS = -Wall -g -I .. $(AIIE_CFLAGS) \
                   -DSUPPRESSREALTIME -DSTATICALLOC

test-diskii: roms $(DISKIITEST_SRCS) tests/test-diskii.cpp
	g++ $(DISKIITEST_FLAGS) $(DISKIITEST_SRCS) -o tests/test-diskii
	./tests/test-diskii

# The Video7 / A2DVI color text renderer, checked against a recording
# display: see tests/test-video7.cpp and video7.md. Links the real
# AppleDisplay and AppleMMU, so the soft-switch sequence under test is
# the one a program actually issues.
VIDEO7TEST_SRCS = tests/test-video7.cpp \
                  apple/appledisplay.cpp apple/applemmu.cpp \
                  apple/noslotclock.cpp nix/nix-clock.cpp \
                  cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                  nix/nix-filemanager.cpp physicaldisplay.cpp
VIDEO7TEST_FLAGS = -Wall -g -I .. $(AIIE_CFLAGS) \
                   -DSUPPRESSREALTIME -DSTATICALLOC -DAIIE

test-video7: roms $(VIDEO7TEST_SRCS)
	g++ $(VIDEO7TEST_FLAGS) $(VIDEO7TEST_SRCS) -o tests/test-video7
	./tests/test-video7

# Mid-frame video mode changes, rendered as horizontal scanline bands: see
# tests/test-vsplit.cpp. A real //e reads the soft switches as the raster
# goes, so a demo that flips TEXT part way down the frame gets graphics
# above the flip and text below it; aiie replays the MMU's cycle-stamped
# switch log across the 192 visible lines to reproduce that. Same shape as
# test-video7: the real AppleDisplay and AppleMMU against a display that
# records every pixel, driven through the soft switches a program uses.
VSPLITTEST_SRCS = tests/test-vsplit.cpp \
                  apple/appledisplay.cpp apple/applemmu.cpp \
                  apple/noslotclock.cpp nix/nix-clock.cpp \
                  cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                  nix/nix-filemanager.cpp physicaldisplay.cpp
VSPLITTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-vsplit: roms $(VSPLITTEST_SRCS)
	g++ $(VSPLITTEST_FLAGS) $(VSPLITTEST_SRCS) -o tests/test-vsplit
	./tests/test-vsplit

# The video scanner address and the floating bus: see
# tests/test-floatingbus.cpp. Reading a soft switch that drives nothing
# returns the byte the scanner is fetching, which is how software finds the
# raster without an interrupt. This used to be the constant 0, and a program
# that spins waiting for a known byte hung forever.
FLOATBUSTEST_SRCS = tests/test-floatingbus.cpp \
                    apple/appledisplay.cpp apple/applemmu.cpp \
                    apple/noslotclock.cpp nix/nix-clock.cpp \
                    cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                    nix/nix-filemanager.cpp physicaldisplay.cpp
FLOATBUSTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-floatingbus: roms $(FLOATBUSTEST_SRCS)
	g++ $(FLOATBUSTEST_FLAGS) $(FLOATBUSTEST_SRCS) -o tests/test-floatingbus
	./tests/test-floatingbus

# Who owns $C800-$CFFF: the //e's INTC8ROM and the cards' latches. See
# tests/test-c800latch.cpp.
C800LATCHTEST_SRCS = tests/test-c800latch.cpp \
                     apple/appledisplay.cpp apple/applemmu.cpp \
                     apple/noslotclock.cpp nix/nix-clock.cpp \
                     cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                     nix/nix-filemanager.cpp physicaldisplay.cpp
C800LATCHTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-c800latch: roms $(C800LATCHTEST_SRCS)
	g++ $(C800LATCHTEST_FLAGS) $(C800LATCHTEST_SRCS) -o tests/test-c800latch
	./tests/test-c800latch

# The hard-disk card's slot ROM, entered by the real CPU at each of its
# entry points against images whose every block is known: see
# tests/test-hd32rom.cpp.
HD32ROMTEST_SRCS = tests/test-hd32rom.cpp \
                   apple/appledisplay.cpp apple/applemmu.cpp apple/hd32.cpp \
                   apple/noslotclock.cpp nix/nix-clock.cpp \
                   cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                   nix/nix-filemanager.cpp physicaldisplay.cpp
HD32ROMTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-hd32rom: roms $(HD32ROMTEST_SRCS)
	g++ $(HD32ROMTEST_FLAGS) $(HD32ROMTEST_SRCS) -o tests/test-hd32rom
	./tests/test-hd32rom

# The mouse card's slot ROM, called through its entry table and its two
# hooks by the real CPU, in several slots: see tests/test-mouserom.cpp.
MOUSEROMTEST_SRCS = tests/test-mouserom.cpp \
                    apple/appledisplay.cpp apple/applemmu.cpp apple/mouse.cpp \
                    apple/noslotclock.cpp nix/nix-clock.cpp \
                    cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                    nix/nix-filemanager.cpp physicaldisplay.cpp
MOUSEROMTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-mouserom: roms $(MOUSEROMTEST_SRCS)
	g++ $(MOUSEROMTEST_FLAGS) $(MOUSEROMTEST_SRCS) -o tests/test-mouserom
	./tests/test-mouserom

# The parallel printer card's slot ROM: PR#n, the Control-I commands, the
# Pascal entries, driven by the real CPU in several slots: see
# tests/test-parallelrom.cpp.
PARROMTEST_SRCS = tests/test-parallelrom.cpp \
                  apple/appledisplay.cpp apple/applemmu.cpp \
                  apple/parallelcard.cpp apple/fx80.cpp \
                  apple/noslotclock.cpp nix/nix-clock.cpp \
                  cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                  nix/nix-filemanager.cpp physicaldisplay.cpp
PARROMTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-parallelrom: roms $(PARROMTEST_SRCS)
	g++ $(PARROMTEST_FLAGS) $(PARROMTEST_SRCS) -o tests/test-parallelrom
	./tests/test-parallelrom

SSCTEST_SRCS = tests/test-ssc.cpp \
               apple/appledisplay.cpp apple/applemmu.cpp \
               apple/ssc.cpp apple/imagewriter.cpp \
               apple/noslotclock.cpp nix/nix-clock.cpp \
               cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
               nix/nix-filemanager.cpp physicaldisplay.cpp
SSCTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-ssc: roms $(SSCTEST_SRCS)
	g++ $(SSCTEST_FLAGS) $(SSCTEST_SRCS) -o tests/test-ssc
	./tests/test-ssc

test-sscrom: roms $(SSCTEST_SRCS)
	g++ $(SSCTEST_FLAGS) -DSSC_CLEANROOM_ROM $(SSCTEST_SRCS) -o tests/test-sscrom
	./tests/test-sscrom

# The two monochrome display types must emit nothing but white and black
# from the graphics renderers, at full width: see tests/test-monovideo.cpp.
MONOVIDEOTEST_SRCS = tests/test-monovideo.cpp \
                     apple/appledisplay.cpp apple/applemmu.cpp \
                     apple/noslotclock.cpp nix/nix-clock.cpp \
                     cpu.cpp vmram.cpp lcg.cpp LRingBuffer.cpp \
                     nix/nix-filemanager.cpp physicaldisplay.cpp
MONOVIDEOTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-monovideo: roms $(MONOVIDEOTEST_SRCS)
	g++ $(MONOVIDEOTEST_FLAGS) $(MONOVIDEOTEST_SRCS) -o tests/test-monovideo
	./tests/test-monovideo

# The Sound/Speech I card: the SC-01's A/R handshake on CB1/CB2, its timing,
# the IRQ, and the second 6522 and AY it doesn't have: see
# tests/test-soundspeech.cpp.
SOUNDSPEECHTEST_SRCS = tests/test-soundspeech.cpp apple/mockingboard.cpp apple/sc01.cpp cpu.cpp
SOUNDSPEECHTEST_FLAGS = $(VIDEO7TEST_FLAGS)

test-soundspeech: $(SOUNDSPEECHTEST_SRCS) apple/sc01params.h
	g++ $(SOUNDSPEECHTEST_FLAGS) $(SOUNDSPEECHTEST_SRCS) -o tests/test-soundspeech
	./tests/test-soundspeech

# The 65C816 (cpu816.cpp), for the IIgs
cpu816: cpu816.o
	@echo "cpu816.o is up to date"

# The 65C816 against the SingleStepTests suite: see tests/test-cpu816.cpp.
# The suite is 512 files, 500MB gzipped, and is downloaded on demand via
# "fetch-ss816" which puts it in $(SS816_DIR). test-cpu816 runs the tests
#   make test-cpu816 ARGS="-o a9,bd -m n -f 3"
SS816_DIR ?= tests/ss816
CPU816TEST_SRCS = tests/test-cpu816.cpp cpu816.cpp

tests/test-cpu816: $(CPU816TEST_SRCS) cpu816.h
	g++ -Wall -g -O2 -I . $(CPU816TEST_SRCS) -lz -o tests/test-cpu816

fetch-ss816:
	./util/fetch-ss816.sh $(SS816_DIR)

test-cpu816: tests/test-cpu816
	./tests/test-cpu816 -q -d $(SS816_DIR) $(ARGS)

test-cpu816-selfcheck: tests/test-cpu816
	./tests/test-cpu816 -q -z -d $(SS816_DIR)
	./tests/test-cpu816 -q -t -d $(SS816_DIR) -n 1000

# The IIgs's 5.25" drives read their disks with the wozzle library, as
# the //e's Disk II does. These are the //e build's objects.
GSWOZ_OBJS = apple/woz-serializer.o apple/wozhost-aiie.o $(WOZCORE_OBJS)

# The IIgs ROM 3, headless: see tests/test-gsrom.cpp.
#    make test-gsrom ROM=/path/to/rom3.bin
# ROM= defaults to the image the IIgs build uses.
ROM ?= iigs-rom3.rom
# With EXPECT="text" it's a test, passing only if that's on the screen.
GSROMTEST_SRCS = tests/test-gsrom.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp \
                 iigs/gsglobals.cpp cpu816.cpp apple/hd32.cpp nix/nix-filemanager.cpp

tests/test-gsrom: $(GSROMTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h apple/hd32.h apple/hd32-rom.h
	g++ -Wall -g -O2 -I . -I apple $(AIIE_CFLAGS) $(GSROMTEST_SRCS) -o tests/test-gsrom

test-gsrom: tests/test-gsrom
	@if [ -z "$(ROM)" ]; then echo "usage: make test-gsrom ROM=/path/to/rom3.bin [EXPECT=text]"; exit 2; fi
	./tests/test-gsrom -r "$(ROM)" $(if $(EXPECT),-e "$(EXPECT)") $(ARGS)

# Test booting a hard drive image from the HD32 card in slot 7.
#    make test-gshd ROM=/path/to/rom3.bin DISK=disks/A2DeskTop-1.6-alpha3-en_800k.po \
#         EXPECT="Starting Apple II DeskTop"
test-gshd: tests/test-gsrom
	@if [ -z "$(ROM)" ] || [ -z "$(DISK)" ]; then echo "usage: make test-gshd ROM=/path/to/rom3.bin DISK=image [EXPECT=text] [CYCLES=millions]"; exit 2; fi
	cp "$(DISK)" tests/gshd-disk.img
	./tests/test-gsrom -q -r "$(ROM)" -d tests/gshd-disk.img -c $(if $(CYCLES),$(CYCLES),8) $(if $(EXPECT),-e "$(EXPECT)") $(ARGS)

# Test booting an 800K disk image from the first 3.5" drive, with
# no disk in slot 7, so the ROM's scan gets to slot 5.
#    make test-gs35 ROM=/path/to/rom3.bin DISK=disks/A2DeskTop-1.6-alpha3-en_800k.po \
#         EXPECT="Starting Apple II DeskTop"
test-gs35: tests/test-gsrom
	@if [ -z "$(ROM)" ] || [ -z "$(DISK)" ]; then echo "usage: make test-gs35 ROM=/path/to/rom3.bin DISK=image [EXPECT=text] [CYCLES=millions]"; exit 2; fi
	cp "$(DISK)" tests/gs35-disk.img
	./tests/test-gsrom -q -r "$(ROM)" -3 tests/gs35-disk.img -c $(if $(CYCLES),$(CYCLES),30) $(if $(EXPECT),-e "$(EXPECT)") $(ARGS)

# Test booting a 5.25" disk image from the first 5.25" drive, in slot 6
#    make test-gs525 ROM=/path/to/rom3.bin DISK="disks/DOS 3.3 System Master.woz" \
#         EXPECT="DOS VERSION 3.3"
test-gs525: tests/test-gsrom
	@if [ -z "$(ROM)" ] || [ -z "$(DISK)" ]; then echo "usage: make test-gs525 ROM=/path/to/rom3.bin DISK=image [EXPECT=text] [CYCLES=millions]"; exit 2; fi
	d="$(DISK)"; rm -f tests/gs525-disk.*; cp "$$d" "tests/gs525-disk.$${d##*.}" && \
	./tests/test-gsrom -q -r "$(ROM)" -5 tests/gs525-disk.* -c $(if $(CYCLES),$(CYCLES),40) $(if $(EXPECT),-e "$(EXPECT)") $(ARGS)

GSTEXTTEST_SRCS = tests/test-gstext.cpp iigs/gsdisplay.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp \
                  cpu816.cpp iigs/gsglobals.cpp

tests/test-gstext: $(GSTEXTTEST_SRCS) cpu816.h iigs/gsdisplay.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h apple/textglyph.h apple/font.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSTEXTTEST_SRCS) -o tests/test-gstext

test-gstext: tests/test-gstext
	./tests/test-gstext

GSVIDEOTEST_SRCS = tests/test-gsvideo.cpp iigs/gsdisplay.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp \
                   cpu816.cpp iigs/gsglobals.cpp

tests/test-gsvideo: $(GSVIDEOTEST_SRCS) cpu816.h iigs/gsdisplay.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h apple/textglyph.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSVIDEOTEST_SRCS) -o tests/test-gsvideo

test-gsvideo: tests/test-gsvideo
	./tests/test-gsvideo

# GSDisplay's small frame (the Teensy's 320x240 RGB565), on the host.
# ARGS=/some/dir also writes each screen there as a PPM.
GSSMALLTEST_SRCS = tests/test-gssmall.cpp iigs/gsdisplay.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp \
                   cpu816.cpp iigs/gsglobals.cpp

tests/test-gssmall: $(GSSMALLTEST_SRCS) cpu816.h iigs/gsdisplay.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h apple/textglyph.h
	g++ -Wall -g -O2 -DGS_SMALL_FRAME -I . -I apple $(WOZCORE_CFLAGS) $(GSSMALLTEST_SRCS) -o tests/test-gssmall

test-gssmall: tests/test-gssmall
	./tests/test-gssmall $(ARGS)

GSKBDTEST_SRCS =tests/test-gskbd.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp \
                iigs/gsglobals.cpp

tests/test-gskbd: $(GSKBDTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSKBDTEST_SRCS) -o tests/test-gskbd

test-gskbd: tests/test-gskbd
	./tests/test-gskbd

# The Ensoniq DOC and the sound GLU: see tests/test-gsdoc.cpp
GSDOCTEST_SRCS = tests/test-gsdoc.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp \
                 iigs/gsglobals.cpp

tests/test-gsdoc: $(GSDOCTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSDOCTEST_SRCS) -o tests/test-gsdoc

test-gsdoc: tests/test-gsdoc
	./tests/test-gsdoc

GSIRQTEST_SRCS = tests/test-gsirq.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp \
                 iigs/gsglobals.cpp

tests/test-gsirq: $(GSIRQTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSIRQTEST_SRCS) -o tests/test-gsirq

test-gsirq: tests/test-gsirq
	./tests/test-gsirq

# The Uthernet II for the IIgs
GSU2TEST_SRCS = tests/test-gsuthernet.cpp apple/uthernet2.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp \
                iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp \
                cpu816.cpp iigs/gsglobals.cpp

tests/test-gsuthernet: $(GSU2TEST_SRCS) cpu816.h iigs/gsmmu.h apple/uthernet2.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSU2TEST_SRCS) -o tests/test-gsuthernet

test-gsuthernet: tests/test-gsuthernet
	./tests/test-gsuthernet

# The printer port: the SCC, the ImageWriter II, and PR#1
GSPRINTTEST_SRCS = tests/test-gsprinter.cpp apple/imagewriter.cpp apple/fx80.cpp iigs/gsmmu.cpp \
                   iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp \
                   $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp iigs/gsglobals.cpp

tests/test-gsprinter: $(GSPRINTTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/scc8530.h apple/imagewriter.h apple/iw-font.h apple/iw-corr-font.h apple/iw-nlq-font.h physicalprinter.h serialdevice.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSPRINTTEST_SRCS) -o tests/test-gsprinter

test-gsprinter: tests/test-gsprinter
	./tests/test-gsprinter $(ROM)

GSRTCTEST_SRCS = tests/test-gsrtc.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp \
                 iigs/gsglobals.cpp

tests/test-gsrtc: $(GSRTCTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(GSRTCTEST_SRCS) -o tests/test-gsrtc

test-gsrtc: tests/test-gsrtc
	./tests/test-gsrtc

IWMTEST_SRCS = tests/test-iwm.cpp iigs/gsmmu.cpp iigs/scc8530.cpp iigs/adb.cpp iigs/iwm.cpp iigs/disk35.cpp iigs/disk525.cpp $(GSWOZ_OBJS) iigs/gsrtc.cpp iigs/doc5503.cpp cpu816.cpp \
               iigs/gsglobals.cpp nix/nix-filemanager.cpp

tests/test-iwm: $(IWMTEST_SRCS) cpu816.h iigs/gsmmu.h iigs/adb.h iigs/iwm.h iigs/disk35.h iigs/disk525.h iigs/gsrtc.h iigs/doc5503.h iigs/gsbram.h
	g++ -Wall -g -O2 -I . -I apple $(WOZCORE_CFLAGS) $(IWMTEST_SRCS) -o tests/test-iwm

test-iwm: tests/test-iwm
	./tests/test-iwm

gsrom: iigs/gsrom-rom.h

iigs/gsrom-rom.h: iigs-rom3.rom util/gengsrom.pl
	./util/gengsrom.pl iigs-rom3.rom iigs/gsrom-rom.h

# hd32.rom, mouse.rom and parallel.rom are the card ROMs assembled
# from apple/hd32rom.s, apple/mouserom.s and apple/parallelrom.s. The
# assembled images are bundled in the tree, so no build needs an
# assembler; "make firmware" rebuilds them after a source change.
# sscrom.rom is a replacement for the Apple Super Serial Card ROM -
# assembled from apple/sscrom.s.
roms: apple2e.rom disk.rom parallel.rom hd32.rom mouse.rom ssc.rom sscrom.rom iigs/gsrom-rom.h
	./util/genrom.pl apple2e.rom disk.rom parallel.rom hd32.rom mouse.rom ssc.rom sscrom.rom

# Reassemble the bundled card ROMs. Needs ca65 and ld65 (the cc65 suite).
# Deliberately not a prerequisite of anything else.
firmware:
	ca65 --cpu 65C02 -l apple/hd32rom.lst -o apple/hd32rom.o apple/hd32rom.s
	ld65 -C apple/hd32rom.cfg -o hd32.rom apple/hd32rom.o
	ca65 --cpu 65C02 -l apple/mouserom.lst -o apple/mouserom.o apple/mouserom.s
	ld65 -C apple/mouserom.cfg -o mouse.rom apple/mouserom.o
	ca65 --cpu 65C02 -l apple/parallelrom.lst -o apple/parallelrom.o apple/parallelrom.s
	ld65 -C apple/parallelrom.cfg -o parallel.rom apple/parallelrom.o
	ca65 --cpu 65C02 -l apple/sscrom.lst -o apple/sscrom.o apple/sscrom.s
	ld65 -C apple/sscrom.cfg -o sscrom.rom apple/sscrom.o

apple/applemmu-rom.h: roms

apple/diskii-rom.h: roms

apple/parallel-rom.h: roms

apple/mouse-rom.h: roms

apple/ssc-rom.h: roms

apple/sscrom-rom.h: roms

clean:
	rm -f *.o *~ */*.o */*~ testharness.basic testharness.verbose testharness.extended testharness apple/diskii-rom.h apple/applemmu-rom.h apple/parallel-rom.h apple/hd32-rom.h apple/hd32rom.o apple/hd32rom.lst apple/mouse-rom.h apple/ssc-rom.h apple/sscrom-rom.h apple/sscrom.o apple/sscrom.lst apple/mouserom.o apple/mouserom.lst apple/parallelrom.o apple/parallelrom.lst iigs/gsrom-rom.h aiie-sdl *.d */*.d $(WOZCORE_OBJS) wozzle/src/*.d
	rm -rf $(TEENSY_BUILD)

# Automatic dependency handling
-include *.d
-include apple/*.d
-include nix/*.d
-include sdl/*.d
-include iigs/*.d
-include wozzle/src/*.d

%.o: %.cpp
	g++ $(CXXFLAGS) -MMD -MP -c $< -o $@
