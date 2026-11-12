#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \\ /  _ \\  \\/  /
#   Jukebox    |    |   (  <_> )  \\___|    < | \_\\ (  <_> > <  <
#   Firmware   |____|_  /\\____/ \\___  >__|_ \\|___/\\____/__/\\_ \\
#                     \\/            \\/    \\/            \\/
#
# Core-linked video player. The engine objects come from SOURCES above;
# audio decoding reuses the codec build's libmad-mpeg archive (built with
# -DMPEGPLAYER), so no second copy of libmad is compiled here. Its headers
# reach back into codecs/lib, which the core build otherwise never has on
# its search path.
INCLUDES += -I$(RBCODECLIB_DIR)/codecs/lib
# The core's 48 KB of IRAM is shared with everything else, so on hardware
# libmad's lookup tables and synth code stay in DRAM: the archive is copied
# with its IRAM sections renamed to their DRAM twins. (The music codecs
# link their own copy into codec IRAM and are unaffected.) The simulator
# has no IRAM and links the archive as the codec build made it.
ifneq (,$(findstring sdl,$(APP_TYPE)))
CORE_LIBS += $(RBCODEC_BLD)/codecs/libmad-mpeg.a
else
VIDEO_MADLIB := $(RBCODEC_BLD)/codecs/libmad-mpeg-dram.a
CORE_LIBS += $(VIDEO_MADLIB)
$(VIDEO_MADLIB): $(RBCODEC_BLD)/codecs/libmad-mpeg.a
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,OC $(@F))$(OC) --rename-section .irodata=.rodata \
		--rename-section .icode=.text $< $@
endif
