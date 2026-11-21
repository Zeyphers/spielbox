#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
# $Id$
#

# The apps/ include path is owned here, deliberately, rather than by
# tools/configure's APPEXTRA variable. APPEXTRA was set to "recorder:gui:radio"
# for these targets, which is both stale (apps/radio/ was removed long ago) and
# harmful: putting apps/gui and apps/recorder on the search path let any file
# include "splash.h" or "bmp.h" and get a header from a directory it never
# named. Includes are now written relative to apps/ ("gui/splash.h"), so the
# path needs only apps/ itself.
#
# apps/api comes first: it holds forwarding stubs for the handful of apps/
# headers that firmware/ and lib/ include by bare name. Listing it first means
# the build exercises those stubs, so a broken one fails here rather than in a
# later refactor. See api/README.md.
INCLUDES += -I$(APPSDIR)/api -I$(APPSDIR)

# apps/sim holds the simulator shims. apps-ipod/ carries no SIMULATOR
# conditionals, so the declarations a sim build is missing have to arrive
# without editing any include line: sim/include holds shadows of the two
# headers that stop declaring things, and they have to be found FIRST.
#
# Hence the prepend rather than the usual +=. firmware.make is included before
# this file in tools/root.make, so -I$(FIRMDIR)/include and the target include
# path have already claimed both names. Only uisimulator.make is read after
# this, and it appends, so nothing here is lost.
#
# A forced include (-include) would be simpler and is wrong: INCLUDES also
# reaches PPCFLAGS, which preprocesses every SOURCES file, and the header's
# declarations would be emitted into those file lists as bogus source names.
#
# Gated on APP_TYPE so a hardware build sees no new flag at all.
ifeq ($(APP_TYPE),sdl-sim)
INCLUDES := -I$(APPSDIR)/sim/include $(INCLUDES)
endif

SRC += $(call preprocess, $(APPSDIR)/SOURCES)

# DOOM's cleanup path uses setjmp/longjmp so an engine error can return to
# the Games list. The native build carries the assembly implementation.
CORE_LIBS += $(SETJMPLIB)

# Undertale is an imported GameMaker runner. Its globals (logInfo, Runner_*,
# stb, bzip2, md5) would collide with the firmware's, so the engine is built
# with its own flags, partial-linked into one object, and everything but the
# entry points is made local before it is archived. The archive then links
# like any other CORE_LIBS member.
UT_DIR := $(APPSDIR)/games/undertale
UT_CIN := $(UT_DIR)/cinnamon
UT_SRC := $(UT_CIN)/src
UT_OBJ_DIR := $(BUILDDIR)/games/undertale
UT_ARCHIVE := $(BUILDDIR)/lib/libundertale_engine.a

UT_CIN_SOURCES := $(filter-out $(UT_SRC)/log.c $(UT_SRC)/gettime.c \
    $(UT_SRC)/data_win_print.c $(UT_SRC)/overlay_file_system.c, \
    $(wildcard $(UT_SRC)/*.c) $(wildcard $(UT_SRC)/image/*.c))
UT_VENDOR_SOURCES := $(wildcard $(UT_CIN)/vendor/bzip2/*.c) \
    $(UT_CIN)/vendor/base64/base64.c \
    $(UT_CIN)/vendor/md5/md5.c \
    $(UT_CIN)/vendor/sha1/sha1.c
UT_POD_SOURCES := $(addprefix $(UT_DIR)/, sw_renderer.c ut_engine.c \
    ut_fastpath.c ut_file_system.c ut_stdio.c ut_heap.c ut_compat.c ut_math.c \
    ut_cover.c ut_stb_impl.c ut_audio.c ut_audio_mem.c ut_audio_rockbox.c \
    ut_ogg_alloc.c)

# The game's audio decodes Ogg Vorbis with the fixed-point decoder the codec
# system already carries. It is compiled here a second time because a .codec is
# a separate binary and the game's music is not a codec request.
UT_TREMOR_DIR := $(ROOTDIR)/lib/rbcodec/codecs/libtremor
UT_CODECLIB_DIR := $(ROOTDIR)/lib/rbcodec/codecs/lib
# Each file named here is replaced by tremor_shim/ut_<name>.c: block.c keeps
# its buffers per decoder so several sounds can decode at once, and the rest
# are the decoder's hot paths rewritten for the player's CPU with the same
# output.
UT_TREMOR_SHIM := block codebook floor1 sharedbook
UT_TREMOR_SOURCES := $(filter-out $(UT_TREMOR_DIR)/oggmalloc.c \
    $(UT_TREMOR_DIR)/ctype.c $(UT_TREMOR_SHIM:%=$(UT_TREMOR_DIR)/%.c), \
    $(wildcard $(UT_TREMOR_DIR)/*.c))
UT_TREMOR_OBJS := $(patsubst $(UT_TREMOR_DIR)/%.c,\
    $(UT_OBJ_DIR)/tremor/%.o,$(UT_TREMOR_SOURCES)) \
    $(UT_TREMOR_SHIM:%=$(UT_OBJ_DIR)/tremor/ut_%.o) \
    $(UT_OBJ_DIR)/tremor/ut_mdct.o $(UT_OBJ_DIR)/tremor/ut_fft-ffmpeg.o \
    $(UT_OBJ_DIR)/tremor/mdct_lookup.o
UT_POD_OBJS := $(patsubst $(UT_DIR)/%.c,$(UT_OBJ_DIR)/pod/%.o,$(UT_POD_SOURCES))
UT_CIN_OBJS := $(patsubst $(UT_CIN)/%.c,$(UT_OBJ_DIR)/cin/%.o,$(UT_CIN_SOURCES) $(UT_VENDOR_SOURCES))
UT_TLSF_SRC := $(ROOTDIR)/lib/tlsf/src/tlsf.c
UT_TLSF_OBJ := $(UT_OBJ_DIR)/tlsf/tlsf.o
UT_ALL_OBJS := $(UT_CIN_OBJS) $(UT_POD_OBJS) $(UT_TREMOR_OBJS) $(UT_TLSF_OBJ)

# Every game object records the headers it includes, so a header change
# (a compile-time switch, a struct layout) rebuilds everything that uses it.
-include $(UT_ALL_OBJS:.o=.d)

UT_DEFS := -DUSE_FLOAT_REALS -DNO_RVALUE_INT64 -DSTBI_NO_STDIO \
    -DENABLE_WAD14 -DENABLE_WAD16 -DENABLE_WAD17 -DNO_STRINGS_H
ifneq ($(findstring sdl-sim,$(APP_TYPE)),sdl-sim)
UT_DEFS += -DNO_ISNAN -DNO_ISINF
# A section per function, so the hot ones can be moved to IRAM (below).
UT_SECTIONS := -ffunction-sections
else
UT_DEFS += -DENABLE_VM_GML_PROFILER
endif
UT_INCLUDES := -I$(UT_DIR) -I$(UT_DIR)/include -I$(UT_SRC) \
    -I$(ROOTDIR)/lib/tlsf/src -I$(UT_SRC)/image -I$(UT_CIN)/vendor/stb/image \
    -I$(UT_CIN)/vendor/stb/ds -I$(UT_CIN)/vendor/bzip2 \
    -I$(UT_CIN)/vendor/base64 -I$(UT_CIN)/vendor/md5 \
    -I$(UT_CIN)/vendor/sha1
UT_COMMON_FLAGS := $(UT_INCLUDES) $(UT_DEFS) $(CFLAGS) $(UT_SECTIONS) -MMD -MP \
    -include $(UT_DIR)/ut_cinnamon_compat.h

# The interpreter, runner and renderer are the game's hot paths, built for
# speed rather than the firmware's -Os. The rest of the engine (the large
# builtins file above all) stays -Os: -O2 on everything costs about 350 KB of
# the game heap.
UT_HOT_OBJS := $(addprefix $(UT_OBJ_DIR)/cin/src/, vm.o runner.o instance.o) \
    $(addprefix $(UT_OBJ_DIR)/pod/, sw_renderer.o ut_fastpath.o)
$(UT_HOT_OBJS): UT_SPEED := -O2

# The decoder is imported and builds with warnings off. config.h supplies
# CPU_ARM on the players so its ARM assembly is used, and the compat guard stops
# the forced include above from declaring FILE as void there.
UT_TREMOR_FLAGS := $(UT_INCLUDES) $(UT_DEFS) $(CFLAGS) -MMD -MP \
    -DUT_CINNAMON_COMPAT_H -include config.h -include stdbool.h \
    -include $(UT_DIR)/tremor_shim/no_iram.h \
    -I$(UT_DIR)/tremor_shim -I$(UT_TREMOR_DIR) -I$(UT_CODECLIB_DIR) -w -O2

ifeq ($(findstring sdl-sim,$(APP_TYPE)),sdl-sim)
UT_OBJCOPY := $(shell command -v llvm-objcopy 2>/dev/null)
ifeq ($(UT_OBJCOPY),)
UT_OBJCOPY := $(shell command -v objcopy 2>/dev/null)
endif
ifeq ($(UT_OBJCOPY),)
UT_OBJCOPY := /opt/homebrew/opt/llvm/bin/llvm-objcopy
endif
# A Mach-O symbol carries a leading underscore; an ELF one does not.
ifeq ($(UNAME),Darwin)
UT_SYM_PREFIX := _
else
UT_SYM_PREFIX :=
endif
else
UT_OBJCOPY := $(OC)
UT_SYM_PREFIX :=
endif

UT_KEEP := ut_engine_run ut_heap_init ut_heap_deinit ut_heap_stats ut_heap_oom \
    ut_cover_render ut_cover_jpeg ut_audio_set_capture
UT_KEEP_FLAGS := $(foreach s,$(UT_KEEP),--keep-global-symbol=$(UT_SYM_PREFIX)$(s))

# The interpreter, runner, collision and sprite set-up run from IRAM on the
# iPod Classic, where an interpreted op otherwise waits on SDRAM for its
# code. They are renamed into .ut_icode, which the S5L8702 linker script
# places in the codecs' IRAM and undertale.c copies there on launch; any
# other target links them as ordinary code. Only code that runs while the
# game plays may be named here: the codecs own that IRAM the rest of the
# time, and the Games-menu cover runs the data parser and the heap.
ifneq ($(findstring sdl-sim,$(APP_TYPE)),sdl-sim)
UT_IRAM_FUNCS := executeLoop handleCall handleCallV handlePush handlePop \
    handleCmp popArrayAccess resolveVariableRead resolveVariableWrite \
    VM_executeCode VM_callCodeIndex VM_realToInt32 \
    GMLReal_bankersRound VM_arraySetWithCoW VM_callNative RValue_free \
    IntRValueHashMap_findSlot IntRValueHashMap_getOrInsertUndefined \
    Instance_setSelfVar Instance_computeComponentsFromSpeed \
    Runner_executeEventForAll Runner_executeResolvedEvent Runner_executeEvent \
    Runner_cleanupDestroyedInstances removeDestroyedFromList \
    dispatchCollisionEvents Collision_computeBBox Collision_computeBBox.isra.0 \
    Collision_pointInsideInstanceBox \
    sortInstancesByObjectIndexThenInstanceIdAscending checkIfAnyKey \
    swDrawSprite swDrawTextureQuadAxisFastBlit swDrawTextureQuadAxisFastInt \
    swSpriteOutOfView swResolveTexture swEnsureTextureRect swApplyProjection \
    Renderer_drawSpriteExt Renderer_drawSprite builtin_draw_sprite \
    builtin_draw_sprite_ext vap_call vap_get
UT_IRAM_FLAGS := $(foreach f,$(UT_IRAM_FUNCS),\
    --rename-section .text.$(f)=.ut_icode.$(f))
endif

$(UT_OBJ_DIR)/cin/%.o: $(UT_CIN)/%.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_COMMON_FLAGS) $(UT_SPEED) -w -c $< -o $@

$(UT_OBJ_DIR)/pod/%.o: $(UT_DIR)/%.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_COMMON_FLAGS) $(UT_SPEED) -c $< -o $@

# ut_audio.c names the fixed-point Vorbis API, whose headers sit with the
# decoder and whose Rockbox dependencies are answered by the shim directory.
$(UT_OBJ_DIR)/pod/ut_audio.o: $(UT_DIR)/ut_audio.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_COMMON_FLAGS) -O2 -I$(UT_DIR)/tremor_shim \
	    -I$(UT_TREMOR_DIR) -c $< -o $@

# tlsf.c's feature test reads CONFIG_PLATFORM and PLATFORM_HOSTED before
# any header defines them; that is the library's own build's concern.
$(UT_TLSF_OBJ): $(UT_TLSF_SRC)
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_COMMON_FLAGS) -Wno-undef -c $< -o $@

$(UT_OBJ_DIR)/tremor/%.o: $(UT_TREMOR_DIR)/%.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_TREMOR_FLAGS) -c $< -o $@

$(UT_OBJ_DIR)/tremor/ut_%.o: $(UT_DIR)/tremor_shim/ut_%.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_TREMOR_FLAGS) -c $< -o $@

# mdct_lookup.c lives in codecs/lib, not libtremor, and needs a shim in front
# of its Rockbox-only headers. mdct.c and fft-ffmpeg.c, its companions, are
# replaced by tremor_shim/ut_mdct.c and ut_fft-ffmpeg.c, which include that
# shim themselves.
$(UT_OBJ_DIR)/tremor/mdct_lookup.o: $(UT_CODECLIB_DIR)/mdct_lookup.c
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)$(CC) $(UT_TREMOR_FLAGS) \
	    -include $(UT_DIR)/tremor_shim/mdct_pre.h -c $< -o $@

$(UT_OBJ_DIR)/undertale_engine.o: $(UT_ALL_OBJS)
	$(SILENT)echo "  LD  $(subst $(BUILDDIR)/,,$@)"
	$(SILENT)$(CC) -nostdlib -r -o $@.raw $(UT_ALL_OBJS)
	$(SILENT)$(UT_OBJCOPY) $(UT_KEEP_FLAGS) $(UT_IRAM_FLAGS) $@.raw $@
	$(SILENT)rm -f $@.raw

$(UT_ARCHIVE): $(UT_OBJ_DIR)/undertale_engine.o
	$(SILENT)mkdir -p $(dir $@)
	$(SILENT)rm -f $@
	$(SILENT)$(AR) rcs $@ $<

CORE_LIBS += $(UT_ARCHIVE)

# apps/features.txt is a file that (is preprocessed and) lists named features
# based on defines in the config-*.h files. The named features will be passed
# to genlang and thus (translated) phrases can be used based on those names.
# button.h is included for the HAS_BUTTON_HOLD define.
#
# Kludge: depends on config.o which only depends on config-*.h to have config.h
# changes trigger a genlang re-run
#

ifneq (,$(USE_LTO))
$(APPSBUILDDIR)/features: PPCFLAGS += -DUSE_LTO
endif

$(APPSBUILDDIR)/features: $(APPSDIR)/features.txt  $(BUILDDIR)/firmware/common/config.o
	$(SILENT)mkdir -p $(APPSBUILDDIR)
	$(SILENT)mkdir -p $(BUILDDIR)/lang
	$(call PRINTS,PP $(<F))
	$(SILENT)$(CC) $(PPCFLAGS) \
                 -E -P -imacros "config.h" -imacros "button.h" -x c $< | \
		grep -v "^#" | grep -v "^ *$$" > $(APPSBUILDDIR)/features; \

$(APPSBUILDDIR)/genlang-features:  $(APPSBUILDDIR)/features
	$(call PRINTS,GEN $(subst $(BUILDDIR)/,,$@))tr \\n : < $< > $@

# The core credits screen (apps/credits.c) #includes this generated name list.
# The rule used to live in apps/plugins/plugins.make, which meant credits.raw
# was only generated when ENABLEDPLUGINS=yes -- a tie to the dead plugin build
# that would have silently stopped generating it if that flag ever flipped.
# Nothing about it is plugin-specific, so it lives here now.
# credits.pl is a prerequisite as well as the tool: without it, editing the
# script leaves a stale credits.raw in place until docs/CREDITS happens to
# change.
$(BUILDDIR)/credits.raw credits.raw: $(DOCSDIR)/CREDITS $(APPSDIR)/plugins/credits.pl
	$(call PRINTS,Create credits.raw)perl $(APPSDIR)/plugins/credits.pl < $< > $(BUILDDIR)/$(@F)

$(APPSBUILDDIR)/credits.o: $(BUILDDIR)/credits.raw

# The About screen (screens/system/about.c) #includes docs/podbox/ABOUT as one
# quoted entry per line of the document -- the array the text reel scrolls --
# so the page is in the binary rather than in a file that has to be on the
# disk. The trailing "" keeps the initialiser valid when the document is
# empty, and the \r rule copes with a checkout that has CRLF line endings.
$(BUILDDIR)/about.raw about.raw: $(DOCSDIR)/podbox/ABOUT
	$(call PRINTS,Create about.raw){ sed -e 's/\r$$//' -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/",/' $< ; echo '""' ; } > $(BUILDDIR)/$(@F)

$(APPSBUILDDIR)/screens/system/about.o: $(BUILDDIR)/about.raw

ASMDEFS_SRC += $(APPSDIR)/system/core_asmdefs.c

# Optional hook for private N64 engines (simulator link only)
-include $(ROOTDIR)/.build/n64/sm64/build/hook.make

# Core-linked video player (libmad-mpeg link; engine objects are in SOURCES).
include $(APPSDIR)/screens/video/video.make

# Optional hook for private PS1 games (Silent Hill, etc.)
-include $(ROOTDIR)/.build/ps1/sh1/build/hook.make

# Optional hook for the private PSP engine (simulator link only)
-include $(ROOTDIR)/.build/psp/hook.make

