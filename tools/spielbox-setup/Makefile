# Spielbox setup: copies a player's own Undertale onto an iPod running
# Spielbox and builds the texture cache the iPod cannot build itself, and
# converts videos for the Video screen. It links the same engine sources as
# the firmware, so the cache it writes is the one the player reads. Its
# window is setup.html in the system's web view (vendor/webview). It puts the
# Rockbox bootloader on with Rockbox Utility's own ipodpatcher and mks5lboot
# (utils/), and carries Rockbox's bootloaders, fetched once into boot/ and
# checked against boot/SHA256SUMS.
#
#   make                                   this machine, out/spielbox-setup
#   make app OUT=...                       wrap the macOS build there as an .app
#   make OUT=out-win CC=x86_64-w64-mingw32-gcc EXE=.exe     Windows
#   make OUT=out-linux CC=gcc              Linux: needs libwebkit2gtk-4.1-dev

CC   ?= cc
OUT  ?= out
EXE  ?=
CXX  := $(patsubst %gcc,%g++,$(patsubst cc,c++,$(CC)))

IPP := ../../utils/ipodpatcher
S5L := ../../utils/mks5lboot
BOOT_SRCS := $(IPP)/ipodpatcher.c $(IPP)/fat32format.c $(IPP)/arc4.c \
             $(IPP)/ipodpatcher_aupd.c \
             $(S5L)/dualboot.c $(S5L)/mkdfu.c $(S5L)/ipoddfu.c

ifeq ($(EXE),.exe)
WINDRES    := $(patsubst %gcc,%windres,$(CC))
GUI_CFLAGS := -Ivendor/webview2
GUI_LIBS   := -mwindows -static -ladvapi32 -lole32 -lshell32 -lshlwapi \
              -luser32 -lversion -lsetupapi -lpthread
GUI_OBJS   := $(OUT)/setup_res.o
BOOT_SRCS  += $(IPP)/ipodio-win32.c $(IPP)/ipodio-win32-scsi.c
else ifeq ($(shell uname),Darwin)
GUI_LIBS   := -framework WebKit -framework IOKit -framework CoreFoundation \
              -lobjc
BOOT_SRCS  += $(IPP)/ipodio-posix.c
else
GUI_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 webkit2gtk-4.1)
GUI_LIBS   := $(shell pkg-config --libs gtk+-3.0 webkit2gtk-4.1) -lusb-1.0 \
              -lpthread
BOOT_SRCS  += $(IPP)/ipodio-posix.c
BOOT_DEFS  := -DUSE_LIBUSBAPI
endif

CIN      := ../../apps-ipod/games/undertale/cinnamon
UT       := ../../apps-ipod/games/undertale
TREMOR   := ../../lib/rbcodec/codecs/libtremor
CODECLIB := ../../lib/rbcodec/codecs/lib
TLSF     := ../../lib/tlsf/src
STB      := $(CIN)/vendor/stb

DEFS := -DUSE_FLOAT_REALS -DNO_RVALUE_INT64 -DSTBI_NO_STDIO \
        -DENABLE_WAD14 -DENABLE_WAD16 -DENABLE_WAD17 -DNO_STRINGS_H \
        -D_GNU_SOURCE -DSIMULATOR

INC := -Ishim -I$(UT) -I$(UT)/../.. -I$(TLSF) -I$(CIN)/src -I$(CIN)/src/image \
       -I$(STB)/image -I$(STB)/ds -I$(CIN)/vendor/bzip2 \
       -I$(CIN)/vendor/base64 -I$(CIN)/vendor/md5 -I$(CIN)/vendor/sha1 \
       -I$(UT)/tremor_shim -I$(TREMOR) -I$(CODECLIB)

CFLAGS := -std=gnu11 -O2 -Wall -Wno-unused-parameter -MMD -MP \
          -fno-common -fno-strict-aliasing -fwrapv \
          -fno-delete-null-pointer-checks \
          $(DEFS) $(INC) -include $(UT)/ut_cinnamon_compat.h $(EXTRA_CFLAGS)
CIN_CFLAGS := $(CFLAGS) -w
TREMOR_CFLAGS := -std=gnu11 -O2 -w -I$(UT)/tremor_shim -I$(TREMOR) \
                 -I$(CODECLIB) -include stdbool.h $(EXTRA_CFLAGS)

CIN_SRCS := $(filter-out $(CIN)/src/log.c $(CIN)/src/gettime.c \
              $(CIN)/src/data_win_print.c $(CIN)/src/overlay_file_system.c, \
              $(wildcard $(CIN)/src/*.c) $(wildcard $(CIN)/src/image/*.c)) \
            $(wildcard $(CIN)/vendor/bzip2/*.c) \
            $(CIN)/vendor/base64/base64.c $(CIN)/vendor/md5/md5.c \
            $(CIN)/vendor/sha1/sha1.c
UT_SRCS := $(UT)/ut_engine.c $(UT)/ut_fastpath.c $(UT)/ut_compat.c $(UT)/ut_math.c \
           $(UT)/ut_file_system.c $(UT)/ut_audio.c \
           $(UT)/ut_audio_mem.c $(UT)/ut_ogg_alloc.c $(UT)/ut_stb_impl.c \
           $(UT)/ut_harness.c $(UT)/sw_renderer.c
TREMOR_SHIM := block codebook floor1 sharedbook
TREMOR_SRCS := $(filter-out $(TREMOR)/oggmalloc.c $(TREMOR)/ctype.c \
                   $(TREMOR_SHIM:%=$(TREMOR)/%.c), $(wildcard $(TREMOR)/*.c))

OBJS := $(patsubst $(CIN)/%.c,$(OUT)/cin/%.o,$(CIN_SRCS)) \
        $(patsubst $(UT)/%.c,$(OUT)/ut/%.o,$(UT_SRCS)) \
        $(patsubst $(TREMOR)/%.c,$(OUT)/tr/%.o,$(TREMOR_SRCS)) \
        $(TREMOR_SHIM:%=$(OUT)/tr/ut_%.o) \
        $(OUT)/tr/ut_mdct.o $(OUT)/tr/ut_fft-ffmpeg.o $(OUT)/tr/mdct_lookup.o \
        $(OUT)/tlsf/tlsf.o $(OUT)/heap_system.o $(OUT)/setup.o \
        $(OUT)/ui.o $(OUT)/webview.o $(GUI_OBJS) \
        $(patsubst ../../utils/%.c,$(OUT)/boot/%.o,$(BOOT_SRCS))

.PHONY: all app dist mac-dist win-dist linux-dist clean
all: $(OUT)/spielbox-setup$(EXE)

$(OUT)/spielbox-setup$(EXE): $(OBJS)
	$(CXX) $(EXTRA_CFLAGS) -o $@ $(OBJS) -lm $(GUI_LIBS) $(EXTRA_LDFLAGS)

# Wraps the binary already in $(OUT), so a lipo'd universal one can be.
APP := $(OUT)/Spielbox Setup.app
app:
	rm -rf "$(APP)"
	mkdir -p "$(APP)/Contents/MacOS" "$(APP)/Contents/Resources"
	cp $(OUT)/spielbox-setup "$(APP)/Contents/MacOS/"
	cp mac/Info.plist "$(APP)/Contents/"
	cp mac/Spielbox.icns "$(APP)/Contents/Resources/"
	codesign --force --deep -s - "$(APP)"

# Release installers in out-dist/:
#   spielbox-setup-macos.zip     universal (arm64 + x86_64) .app, macOS 11+
#   spielbox-setup-windows.exe   64-bit Windows GUI binary (stripped)
#   spielbox-setup-linux         64-bit Linux ELF (built in Ubuntu 22.04 if on macOS)
DIST := out-dist
MAC_MIN := -mmacosx-version-min=11.0

mac-dist:
	$(MAKE) OUT=out-mac-arm64 EXTRA_CFLAGS="-arch arm64 $(MAC_MIN)"
	$(MAKE) OUT=out-mac-x86_64 EXTRA_CFLAGS="-arch x86_64 $(MAC_MIN)"
	mkdir -p out-mac-dist $(DIST)
	lipo -create out-mac-arm64/spielbox-setup out-mac-x86_64/spielbox-setup \
	    -output out-mac-dist/spielbox-setup
	$(MAKE) app OUT=out-mac-dist
	rm -f $(DIST)/spielbox-setup-macos.zip
	(cd out-mac-dist && zip -qr ../$(DIST)/spielbox-setup-macos.zip \
	    "Spielbox Setup.app")

win-dist:
	$(MAKE) OUT=out-win CC=x86_64-w64-mingw32-gcc EXE=.exe
	mkdir -p $(DIST)
	cp out-win/spielbox-setup.exe $(DIST)/spielbox-setup-windows.exe
	x86_64-w64-mingw32-strip $(DIST)/spielbox-setup-windows.exe

ifeq ($(shell uname),Linux)
linux-dist:
	$(MAKE) OUT=out-linux CC=gcc
	mkdir -p $(DIST)
	strip -o $(DIST)/spielbox-setup-linux out-linux/spielbox-setup
else
# Fetch the bootloaders on the host first so the container needs no curl,
# then mount the repository root so relative firmware/utils paths resolve.
REPO_ROOT := $(abspath ../..)
linux-dist: boot/bootloader-ipodvideo.ipod boot/bootloader-ipod6g.ipod
	mkdir -p $(DIST)
	docker run --rm --platform linux/amd64 \
	    -v "$(REPO_ROOT):/src" -w /src/tools/spielbox-setup ubuntu:22.04 \
	    sh -ec 'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends build-essential pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev libusb-1.0-0-dev >/dev/null && make OUT=out-linux CC=gcc && strip -o $(DIST)/spielbox-setup-linux out-linux/spielbox-setup'
endif

ifeq ($(shell uname),Darwin)
dist: mac-dist win-dist linux-dist
else
dist: linux-dist win-dist
endif

# The page, as a C string: backslashes and quotes escaped, one line each.
$(OUT)/setup_html.h: setup.html
	@mkdir -p $(dir $@)
	sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' $< > $@
$(OUT)/ui.o: ui.c ui.h $(OUT)/setup_html.h
	$(CC) -std=gnu11 -O2 -Wall -Wno-unused-parameter -Ivendor/webview \
	    -I$(OUT) $(GUI_CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@
$(OUT)/webview.o: webview.cc
	@mkdir -p $(dir $@)
	$(CXX) -std=c++14 -O2 -w -Ivendor/webview $(GUI_CFLAGS) $(EXTRA_CFLAGS) \
	    -c $< -o $@
$(OUT)/setup_res.o: windows/setup.rc windows/setup.manifest windows/spielbox.ico
	@mkdir -p $(dir $@)
	$(WINDRES) $< -O coff -o $@

$(OUT)/cin/%.o: $(CIN)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CIN_CFLAGS) -c $< -o $@
$(OUT)/ut/%.o: $(UT)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/tr/%.o: $(TREMOR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(TREMOR_CFLAGS) -c $< -o $@
$(OUT)/tr/ut_%.o: $(UT)/tremor_shim/ut_%.c
	@mkdir -p $(dir $@)
	$(CC) $(TREMOR_CFLAGS) -c $< -o $@
$(OUT)/tr/mdct_lookup.o: $(CODECLIB)/mdct_lookup.c
	@mkdir -p $(dir $@)
	$(CC) $(TREMOR_CFLAGS) -include $(UT)/tremor_shim/mdct_pre.h -c $< -o $@
# tlsf.c writes its corruption report with write(2) outside ROCKBOX.
$(OUT)/tlsf/%.o: $(TLSF)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -include unistd.h -c $< -o $@
$(OUT)/heap_system.o: shim/heap_system.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
# The Wikipedia converter, built in the same way.
$(OUT)/wiki_pack_py.h: ../wiki_pack/wiki_pack.py
	@mkdir -p $(dir $@)
	sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' $< > $@
$(OUT)/setup.o: setup.c $(OUT)/bootloaders.h $(OUT)/wiki_pack_py.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(OUT) -I$(IPP) -I$(S5L) -c $< -o $@

$(OUT)/boot/%.o: ../../utils/%.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -w -D_FILE_OFFSET_BITS=64 $(BOOT_DEFS) $(EXTRA_CFLAGS) -c $< -o $@

BOOT_URL := https://download.rockbox.org/bootloader/ipod
boot/bootloader-%.ipod:
	curl -fsSL -o $@ $(BOOT_URL)/$(notdir $@)
# Both bootloaders as C arrays, once their checksums match.
$(OUT)/bootloaders.h: boot/bootloader-ipodvideo.ipod boot/bootloader-ipod6g.ipod \
                      boot/SHA256SUMS
	@mkdir -p $(dir $@)
	cd boot && (command -v sha256sum >/dev/null && sha256sum -c SHA256SUMS || shasum -a 256 -c SHA256SUMS)
	for m in ipodvideo ipod6g; do \
	    echo "static const unsigned char boot_$$m[] = {"; \
	    od -An -v -tx1 boot/bootloader-$$m.ipod | \
	        sed -e 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; \
	    echo "};"; \
	done > $@

clean:
	rm -rf out out-*

-include $(OBJS:.o=.d)
