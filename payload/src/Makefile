OBJDIR = obj
SRCS = start entry panel_ili9340x lcdif_mt6261 log dsp_audio mus_synth
OBJS = $(SRCS:%=$(OBJDIR)/%.o)
LDSCRIPT = simple.ld
NAME = payload

ifdef TOOLCHAIN
CC = "$(TOOLCHAIN)"-gcc
OBJCOPY = "$(TOOLCHAIN)"-objcopy
endif

COMPILER = $(findstring clang,$(notdir $(CC)))
ifeq ($(COMPILER), clang)
# Clang
CFLAGS = -Oz
else
# GCC
CFLAGS = -Os
endif

CFLAGS += -DDSP_PCM_TONE
CFLAGS += -Wall -fPIE -ffreestanding -march=armv5te -mthumb $(EXTRA_CFLAGS) -fno-strict-aliasing
# the image must fit 10 KiB; nothing may drag in bring-up code that Doom's
# resident payload never calls
CFLAGS += -ffunction-sections -fdata-sections
LFLAGS = -nostartfiles -nodefaultlibs -nostdlib -Wl,-T,$(LDSCRIPT) -Wl,-z,notext -Wl,--gc-sections

# Clang's LTO doesn't work with the GCC toolchain
ifeq ($(findstring -gcc-toolchain,$(notdir $(CC))),)
CFLAGS += -flto
endif

ifdef SYSROOT
CFLAGS += --sysroot="$(SYSROOT)"
endif

.PHONY: all clean

# `make`        -> objects + the resident payload.bin (panel bring-up ON by
#                  default, i.e. the colour bars are expected)
# `make OBJS_ONLY=1` -> objects only. build_hot.sh uses this: it compiles the
#                  same sources with hot-only flags (-DPANEL_INIT=0, MINIMAL)
#                  and links its own image, and must NOT leave those flags'
#                  product behind as payload.bin. Without this, whichever make
#                  ran last silently decided whether a BROM-loaded payload
#                  initialised the panel (that is exactly what confused the
#                  2026-12-01 session: bars reappeared after a plain rebuild).
ifdef OBJS_ONLY
all: $(OBJS)
else
all: $(NAME).bin
endif

clean:
	$(RM) -r $(OBJDIR) $(NAME).bin

$(OBJDIR):
	mkdir -p $(OBJDIR)

-include $(OBJS:.o=.d)

%.asm: %.c
	$(CC) $(CFLAGS) $< -S -o $@

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) -MMD -MP -MF $(@:.o=.d) $< -c -o $@

$(OBJDIR)/%.o: %.s | $(OBJDIR)
	$(CC) $< -c -o $@

$(OBJDIR)/%.o: %.S | $(OBJDIR)
	$(CC) $< -c -o $@

$(OBJDIR)/$(NAME).elf: $(OBJS)
	$(CC) $(LFLAGS) $(OBJS) -o $@ -lgcc

%.bin: $(OBJDIR)/%.elf
	$(OBJCOPY) -O binary -R .bss $< $@

