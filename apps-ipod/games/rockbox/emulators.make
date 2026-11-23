# The Rockbox emulators. Each is upstream code with globals named cpu, lcd,
# mem and z80 (PacBox and ZXBox both have a z80.c), so each is compiled on
# its own, partial-linked into one object, and everything but its
# <name>_plugin_start is made local, the way Undertale's engine is.
# UT_OBJCOPY and UT_SYM_PREFIX come from apps.make.

EMU_DIR := $(APPSDIR)/games/rockbox
EMU_OBJ_DIR := $(BUILDDIR)/games/rockbox/emu
EMU_FLAGS = $(CFLAGS) -MMD -MP -w -DRBPORT_OWN_QUIT -include config.h \
    -include $(EMU_DIR)/no_iram.h

EMU_rockboy := $(addprefix rockboy/, cpu.c emu.c events.c fastmem.c hw.c \
    lcd.c lcdc.c loader.c mem.c menu.c rbsound.c rockboy.c rtc.c save.c \
    sound.c sys_rockbox.c)
EMU_pacbox := $(addprefix pacbox/, arcade.c pacbox.c hardware.c z80.c \
    wsg3.c pacbox_lcd.c)
EMU_zxbox := $(addprefix zxbox/, compr.c helpers.c interf.c keynames.c \
    loadim.c zxmisc.c rom_imag.c snapshot.c spconf.c spect.c spkey.c \
    spmain.c spperif.c spscr.c spsound.c sptape.c sptiming.c tapefile.c \
    z80.c z80_op1.c z80_op2.c z80_op3.c z80_op4.c z80_op5.c z80_op6.c \
    z80_step.c z80optab.c zxbox.c zxbox_keyb.c zxvid_16bpp.c)
EMU_chip8 := chip8.c

EMULATORS := rockboy pacbox zxbox chip8

# Built for speed rather than the firmware's -Os, with upstream's own
# flags: Rockboy's and PacBox's emulation loops are their frame rate.
$(EMU_OBJ_DIR)/rockboy/%.o: EMU_SPEED := -O2
$(EMU_OBJ_DIR)/pacbox/%.o: EMU_SPEED := -O2
$(EMU_OBJ_DIR)/zxbox/%.o: EMU_SPEED := -O3 -funroll-loops -fno-strict-aliasing

# Not in SOURCES, so the generated headers they include are named here.
$(EMU_OBJ_DIR)/%.o: $(EMU_DIR)/%.c | $(BUILDDIR)/sysfont.h \
    $(BUILDDIR)/lang/lang.h $(BMPHFILES)
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(subst $(ROOTDIR)/,,$<))$(CC) $(EMU_FLAGS) $(EMU_SPEED) -c $< -o $@

define EMULATOR
EMU_OBJS_$(1) := $$(EMU_$(1):%.c=$$(EMU_OBJ_DIR)/%.o)
-include $$(EMU_OBJS_$(1):.o=.d)

$$(EMU_OBJ_DIR)/$(1)_all.o: $$(EMU_OBJS_$(1))
	$$(SILENT)echo "  LD  $$(subst $$(BUILDDIR)/,,$$@)"
	$$(SILENT)$$(CC) -nostdlib -r -o $$@.raw $$^
	$$(SILENT)$$(UT_OBJCOPY) \
	    --keep-global-symbol=$$(UT_SYM_PREFIX)$(1)_plugin_start $$@.raw $$@
	$$(SILENT)rm -f $$@.raw

$$(BUILDDIR)/lib/libemu_$(1).a: $$(EMU_OBJ_DIR)/$(1)_all.o
	$$(SILENT)mkdir -p $$(dir $$@)
	$$(SILENT)rm -f $$@
	$$(SILENT)$$(AR) rcs $$@ $$<

CORE_LIBS += $$(BUILDDIR)/lib/libemu_$(1).a
endef

$(foreach e,$(EMULATORS),$(eval $(call EMULATOR,$(e))))
