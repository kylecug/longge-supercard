
VERSION_WORD := 0x00000018
# Fork name and revision, shown after the upstream version (upstream 0.24 -> "0.24 Long v52"). Display only.
CUSTOM_NAME := Longge SC
# Shown as v0.55 and so on; "make bump-version" adds one (done for every release of this fork)
CUSTOM_VERSION ?= 70
# Languages built in (English + these): the others cost ~35KB of EWRAM. Use SFW_LANGS= (empty) for all of them.
SFW_LANGS ?= zh
export SFW_LANGS
VERSION_SLUG_WORD := $(shell git rev-parse --short=8 HEAD || echo FFFFFFFF)

PREFIX		:= arm-none-eabi-
CC		:= $(PREFIX)gcc
CXX		:= $(PREFIX)g++
OBJDUMP		:= $(PREFIX)objdump
OBJCOPY		:= $(PREFIX)objcopy

COMPRESSION_RATIO ?= 4

GLOBAL_DEFINES = -D__GBA__
# EMU_SD=1: test build for the patched mGBA in tools/emu (block device port instead of the SD bus)
ifeq ($(EMU_SD),1)
  GLOBAL_DEFINES += -DEMU_SD
endif

# BOARD can be "sd", "lite", "chis"
BOARD ?= sd

ifeq ($(BOARD),lite)
  GLOBAL_DEFINES += -DSUPERCARD_LITE_IO
  COMPRESS_FIRMWARE = 1
  MAXFSIZE = 496
  FWFLAVOUR = "Lite"
else ifeq ($(BOARD),sd)
  GLOBAL_DEFINES += -DSUPERCARD_FLASH_ADDRPERM
  BUNDLE_GBC_EMULATOR = 1
  COMPRESS_FIRMWARE = 1
  MAXFSIZE = 512
  FWFLAVOUR = "SD"
else ifeq ($(BOARD),chis)
  GLOBAL_DEFINES += -DSUPPORT_NORGAMES -DSUPERCHIS_IO -DFONTS_EXT -DBUNDLE_FONT10 -DBUNDLE_SOUNDS
  # Second (smaller) font, compressed, picked in the settings (see rom_boot.S)
  BIFONTFILES = res/fonts-ext-10px.pack.comp res/gbk2uni.bin.comp res/pinyin.bin.comp
  BUNDLE_GBC_EMULATOR = 1
  BUNDLE_OTHER_EMULATORS = 1
  # Can't be over 2MiB (hardlimit)
  MAXFSIZE = 2048
  FWFLAVOUR = "Chis"
  # Rescue loader in the first flash sector (128KiB), main firmware after it (see src/rescue)
  RESCUE = 1
else
  $(error No valid board specified in BOARD)
endif

FWBINFILES=firmware.ewram.gba res/patches.db res/fonts.pack
# Menu graphics and tables bundled as assets (see rom_boot.S), unpacked when needed
UIASSETS=res/icons.bin.comp res/xmb.bin.comp res/longge.bin res/longge-boot.snd res/longge-sleep.snd

ifeq ($(ENABLE_DISK_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_DISK_LOGGING
endif
ifeq ($(ENABLE_EMU_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_EMU_LOGGING
endif
ifeq ($(ENABLE_UART_LOGGING),1)
  PAYLOADFLAGS += -DENABLE_UART_LOGGING
endif

ifeq ($(COMPRESS_FIRMWARE),1)
  GLOBAL_DEFINES += -DCOMPRESS_FONTS -DCOMPRESS_PATCHES -DCOMPRESS_FIRMWARE
  FWBINFILES := $(addsuffix .comp,$(FWBINFILES))
endif

ifeq ($(BUNDLE_GBC_EMULATOR),1)
  GLOBAL_DEFINES += -DBUNDLE_GBC_EMULATOR
  BIEMUFILES += emu/jagoombacolor_v0.5.gba.comp
endif

ifeq ($(BUNDLE_OTHER_EMULATORS),1)
  GLOBAL_DEFINES += -DBUNDLE_OTHER_EMULATOR
  BIEMUFILES += emu/pocketnes_20130701.gba.comp \
                emu/wasabigba_v0.2.6.gba.comp \
                emu/NGPGBA_v0.6.0.gba.comp \
                emu/pceadvance-v7.5-scptch.gba.comp \
                emu/smsadvance-v2.5-scptch.gba.comp
endif

BASEFLAGS=$(GLOBAL_DEFINES) -mcpu=arm7tdmi -mtune=arm7tdmi

# Rescue loader (src/rescue): stage0 + rescue program in the first 128KiB, the main firmware is
# built for 0x08020000. RESCUE_VERSION is stored in the image header (0xDC, "RC" tag).
RESCUE_VERSION := 1
ifeq ($(RESCUE),1)
  GLOBAL_DEFINES += -DRESCUE_LOADER -DRESCUE_VERSION=$(RESCUE_VERSION)
  BOOTFLAGS = -DIMAGE_OFF=0x20000 -Wl,--section-start=.text=0x08020000
  RESCUEDEPS = stage0.bin
endif

CFLAGS=-O2 -ggdb \
       $(BASEFLAGS) $(PAYLOADFLAGS) \
       -DFW_MAX_SIZE_KB=$(MAXFSIZE) -DFW_FLAVOUR="\"$(FWFLAVOUR)\"" \
       -DSC_FAST_ROM_MIRROR="use_fast_mirror()" -DFF_USE_GETFATTIME \
       -DSD_PREERASE_BLOCKS_WRITE \
       -DVERSION_WORD="$(VERSION_WORD)" \
       -DVERSION_SLUG_WORD="0x$(VERSION_SLUG_WORD)" \
       -DCUSTOM_VERSION=$(CUSTOM_VERSION) -DCUSTOM_NAME="\"$(CUSTOM_NAME)\"" \
       -Wall -Isrc -I. -mthumb -flto -flto-partition=none \
       -fno-ipa-ra
# -fno-ipa-ra: added together with the rounded UI / V-blank key capture (commit 568d275) with no
# reason written down. It stops GCC from using what it knows about a callee's register use, which
# works around code that clobbers registers behind the compiler's back (asm, IRQ paths). Removing it
# needs a test on the hardware: keep it until the cause is found.


INGAME_CFLAGS=-Os -ggdb \
              $(BASEFLAGS) \
              -DVERSION_WORD="$(VERSION_WORD)" -DCUSTOM_VERSION=$(CUSTOM_VERSION) \
              -DNO_SUPERCARD_INIT -DFF_USE_GETFATTIME \
              -DSD_PREERASE_BLOCKS_WRITE \
              -Wall -Isrc -I. \
              -mthumb -flto

DLDI_CFLAGS=-Os -ggdb \
            $(BASEFLAGS) -DSDDRV_TIMEOUT_MULT=2 \
            -DSD_PREERASE_BLOCKS_WRITE \
            -Wall -Isrc -I. \
            -mthumb -flto -fPIC

DIRECTSAVE_CFLAGS=-Os -ggdb \
                 $(BASEFLAGS) -DSDDRV_TIMEOUT_MULT=16 \
                 -DNO_SUPERCARD_INIT \
                 -Wall -Isrc -I. \
                 -marm -flto -fPIC

FATFSFILES=fatfs/diskio.c \
           fatfs/ff.c \
           fatfs/ffsystem.c \
           fatfs/ffunicode.c

DLDIFILES=src/dldi.S \
          src/dldi_driver.c \
          src/crc.c \
          src/supercard_io.S \
          src/supercard_driver.c

DIRECTSAVEFILES=src/directsaver.S \
                src/directsave_emu.c \
                src/crc.c \
                src/supercard_driver.c

MENUFILES=src/ingame.S \
          src/ingame_menu.c \
          src/txtview.c \
          src/imgutil.c \
          src/cimpl.c \
          src/fonts/font_render.c \
          src/save.c \
          src/util.c \
          src/utf_util.c \
          src/fileutil.c \
          src/crc.c \
          src/nanoprintf.c \
          src/supercard_io.S \
          src/supercard_driver.c \
          ${FATFSFILES}

INFILES=src/gba_ewram_crt0.S \
        src/main.c \
        src/ndsinfo.c \
        src/log.c \
        src/cimpl.c \
        src/settings.c \
        src/loader.c \
        src/save.c \
        src/patchengine.c \
        src/patcher.c \
        src/patches.S \
        src/menu.c \
        src/tileui.c \
        src/txtview.c \
        src/imgutil.c \
        src/txtchap.c \
        src/tjpgd/tjpgd.c \
        src/recent.c \
        src/cheats.c \
        src/flash.c \
        src/sha256.c \
        src/misc.c \
        src/util.c \
        src/utf_util.c \
        src/emu.c \
        src/fileutil.c \
        src/asmutil.S \
        src/gbahw.c \
        src/virtfs.c \
        src/flash_mgr.c \
        src/binassets.S \
        src/crc.c \
        src/nds_loader.c \
        src/dldi_patcher.c \
        src/supercard_driver.c \
        src/supercard_io.S \
        src/heapsort.c \
        src/nanoprintf.c \
        src/fonts/font_render.c \
        ${FATFSFILES}

all:	$(FWBINFILES) $(BIEMUFILES) $(BIFONTFILES) $(UIASSETS) directsave.payload ingame_trampoline.payload $(RESCUEDEPS)
	# Wrap the firmware around a ROM->EWRAM loader
	$(CC) $(CFLAGS) $(BOOTFLAGS) -o firmware.elf rom_boot.S -T ldscripts/gba_romboot.ld -nostartfiles -nostdlib -Wl,--defsym,MAX_FLASH_SIZE=$(MAXFSIZE)K
	$(OBJCOPY) --output-target=binary firmware.elf superfw.gba
	# Fix the header/checksum.
	./tools/fw-fixer.py superfw.gba
ifeq ($(RESCUE),1)
	# Rescue loader in front (128KiB), then the main firmware; the header covers the whole file
	cat stage0.bin superfw.gba > superfw.full.gba
	mv superfw.full.gba superfw.gba
	./tools/fw-fixer.py superfw.gba
endif

# Rescue loader: texts rendered at build time with the 12px font (it has no font of its own)
src/autogen/rescue_text.h:	tools/rescue-text.c res/fonts-ext.pack src/fonts/font_render.c src/utf_util.c
	mkdir -p src/autogen/
	gcc -O1 -DNO_SUPERCARD_INIT -Isrc -Isrc/fonts -o rescue-text.elf tools/rescue-text.c src/fonts/font_render.c src/utf_util.c
	./rescue-text.elf res/fonts-ext.pack $@

RESCUEFILES=src/rescue/crt0.S \
            src/rescue/rescue.c \
            src/flash.c \
            src/sha256.c \
            src/crc.c \
            src/supercard_driver.c \
            src/supercard_io.S \
            ${FATFSFILES}

RESCUE_CFLAGS=-Os -ggdb \
              $(BASEFLAGS) -DFF_FS_READONLY=1 \
              -DFW_MAX_SIZE_KB=$(MAXFSIZE) -DFW_FLAVOUR="\"$(FWFLAVOUR)\"" \
              -Wall -Isrc -I. -mthumb -flto

rescue.payload:	$(RESCUEFILES) src/autogen/rescue_text.h ldscripts/gba_rescue.ld
	$(CC) $(RESCUE_CFLAGS) -o rescue.elf $(RESCUEFILES) -T ldscripts/gba_rescue.ld \
			-nostartfiles -Wl,-Map=rescue.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary rescue.elf rescue.payload

stage0.bin:	src/rescue/stage0.S src/gbaheader.inc rescue.payload ldscripts/gba_stage0.ld
	$(CC) $(CFLAGS) -o stage0.elf src/rescue/stage0.S -T ldscripts/gba_stage0.ld -nostartfiles -nostdlib
	$(OBJCOPY) --output-target=binary --pad-to=0x08020000 --gap-fill=0xff stage0.elf stage0.bin
	test `stat -c %s stage0.bin` -eq 131072

firmware.ewram.gba: $(INFILES) $(wildcard src/*.inc.c) ingamemenu.payload.comp ingamemenu.head superfw.dldi.payload directsave.payload ingame_trampoline.payload src/autogen/sighash.h src/autogen/messages_data.h ldscripts/gba_ewram.ld.i
	# Build the actual firmware image
	$(CC) $(CFLAGS) -o firmware.ewram.elf $(INFILES) -T ldscripts/gba_ewram.ld.i -nostartfiles -Wl,-Map=firmware.ewram.map -Wl,--print-memory-usage -fno-builtin
	$(OBJCOPY) --output-target=binary firmware.ewram.elf firmware.ewram.gba

superfw.dldi.payload:	$(DLDIFILES)
	# Build in-game menu
	$(CC) $(DLDI_CFLAGS) -o superfw.dldi.elf $(DLDIFILES) -T ldscripts/gba_dldi.ld \
			-nostartfiles -fno-builtin -Wl,-Map=superfw.dldi.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary superfw.dldi.elf superfw.dldi.payload

directsave.payload:	$(DIRECTSAVEFILES)
	$(CC) $(DIRECTSAVE_CFLAGS) -o directsave.elf $(DIRECTSAVEFILES) -T ldscripts/gba_directsave.ld \
			-nostartfiles -fno-builtin -Wl,-Map=directsave.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary directsave.elf directsave.payload

ingamemenu.payload:	$(MENUFILES) src/autogen/menu_messages.h
	# Build in-game menu
	$(CC) $(INGAME_CFLAGS) -o ingamemenu.elf $(MENUFILES) -T ldscripts/gba_ingame.ld \
			-nostartfiles -fno-builtin -Wl,-Map=firmware.ingame.map -Wl,--print-memory-usage
	$(OBJCOPY) --output-target=binary ingamemenu.elf ingamemenu.payload

# The in-game menu is stored compressed; its first bytes (header with menu_rsize) also uncompressed
ingamemenu.payload.comp:	ingamemenu.payload apultra.elf
	./apultra.elf $< $@

ingamemenu.head:	ingamemenu.payload
	head -c 256 $< > $@

ingame_trampoline.payload:	src/ingame_trampoline.S
	$(CC) $(BASEFLAGS) -nostartfiles -T ldscripts/gba_ingametramp.ld -o ingame_trampoline.elf src/ingame_trampoline.S
	$(OBJCOPY) --output-target=binary ingame_trampoline.elf ingame_trampoline.payload

src/autogen/messages_data.h:	res/messages.py
	mkdir -p src/autogen/ && ./res/messages.py h main > $@

src/autogen/menu_messages.h:	res/messages.py
	mkdir -p src/autogen/ && ./res/messages.py h menu > $@

src/autogen/sighash.h:	src/save_signatures.h
	mkdir -p src/autogen/ && ./tools/gensighash.py $< --max-ops=1 > $@

firmware.ewram.gba.comp:	firmware.ewram.gba ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.gba.comp:	%.gba.bin ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.db.comp:	%.db ./upkr.elf
	./upkr.elf -l $(COMPRESSION_RATIO) $< $@

%.pack.comp:	%.pack apultra.elf
	./apultra.elf $< $@

# Menu icon tiles (an asset, they don't take EWRAM)
# (built with the board defines: some icons only exist on some boards, the indexes must match)
res/icons.bin:	src/res/icons.h tools/icons-bin.c
	gcc -O1 $(filter-out -D__GBA__,$(GLOBAL_DEFINES)) -o icons-bin.elf tools/icons-bin.c && ./icons-bin.elf $@

res/icons.bin.comp:	res/icons.bin apultra.elf
	./apultra.elf $< $@

# XMB category icons (an asset)
res/xmb.bin:	tools/xmb-icons.py
	python3 tools/xmb-icons.py $@

res/xmb.bin.comp:	res/xmb.bin apultra.elf
	./apultra.elf $< $@

# First pinyin letters (res/pinyin.bin is committed, made by tools/pinyin-table.py)
res/pinyin.bin.comp:	res/pinyin.bin apultra.elf
	./apultra.elf $< $@

# GBK -> Unicode table of the text reader
res/gbk2uni.bin:	tools/gbk-table.py
	./tools/gbk-table.py $@

res/gbk2uni.bin.comp:	res/gbk2uni.bin apultra.elf
	./apultra.elf $< $@

%.ld.i:	%.ld
	cpp $< -o $@

apultra.elf:	tools/apultra.cc
	g++ -std=c++20 -O3 $< -o $@

upkr.elf:	tools/upkr.cc
	g++ -o $@ $< -O3 -ffast-math

# Adds one to this fork's version number (CUSTOM_VERSION above)
bump-version:
	awk '/^CUSTOM_VERSION [?]= [0-9]+$$/ { print "CUSTOM_VERSION ?= " ($$3 + 1); next } { print }' Makefile > Makefile.new
	mv Makefile.new Makefile
	grep '^CUSTOM_VERSION' Makefile

clean:
	rm -f ldscripts/*.i *.gba *.elf *.payload *.head *.map stage0.bin res/*.comp res/gbk2uni.bin res/icons.bin res/xmb.bin emu/*.comp *.comp src/autogen/*

