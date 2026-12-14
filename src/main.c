/*
 * Copyright (C) 2024 David Guillen Fandos <david@davidgf.net>
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	 See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see
 * <http://www.gnu.org/licenses/>.
 */

#include <string.h>

#include "gbahw.h"
#include "settings.h"
#include "save.h"
#include "patchengine.h"
#include "supercard_driver.h"
#include "nanoprintf.h"
#include "fonts/font_render.h"
#include "common.h"
#include "fatfs/ff.h"
#include "flash.h"
#include "compiler.h"
#include "ndsinfo.h"

// Global variables
FATFS sdfs;          // FatFS mounted filesystem
bool isgba = true;   // Has some alternative paths for NDS.
bool fastew = false; // EWRAM can be overclocked (from the look of it at least).
bool slowsd = true;  // Whether we use slow SD mirrors for SD operations.

t_flash_info flashinfo;
t_card_info sd_info;
t_patchdb_info pdbinfo;

void *font_base_addr = (void*)ROM_FONTBASE_U8;

static void wait_for_vblank() {
  while (!(REG_DISPSTAT & DISPSTAT_VBLANK));
}

void setup_video() {
  // Stop screen, clear VRAM and palette RAM.
  REG_DISPCNT = 0x80;
  dma_memset16(MEM_VRAM, 0xffff, MEM_VRAM_SIZE / 2);
  dma_memset16(MEM_PALETTE, 0xffff, MEM_PALETTE_SIZE / 2);
  MEM_PALETTE[0] = 0x0;

  // Setup BG mode 4, with single buffering, enable display now!
  wait_for_vblank();
  REG_DISPCNT = 0x4 | 0x1400 | 0x40;
}

#define display_info_msg_fmt(msg, ...) {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 18) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  char buf[40];                       \
  npf_snprintf(buf, sizeof(buf), msg, __VA_ARGS__); \
  draw_text_idx8_bus16(buf, basept, isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH, 0x5); \
}

#define display_info_msg(msg) {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 18) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  draw_text_idx8_bus16(msg, basept, isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH, 0x5); \
}

#define display_info_clear() {   \
  unsigned off = (isgba ? (SCREEN_HEIGHT - 18) * SCREEN_WIDTH + 16 : \
                          (NDS_SCREEN_HEIGHT - 32) * NDS_SCREEN_WIDTH + 16); \
  uint8_t *basept = (uint8_t*)&MEM_VRAM_U8[off]; \
  dma_memset16(basept, 0x0000, 8 * (isgba ? SCREEN_WIDTH : NDS_SCREEN_WIDTH)); \
}

#define fatal_init_error(msg, ...) {    \
  display_info_msg_fmt(msg, __VA_ARGS__);   \
  while(1);    /* Hang in here, not much to do! */ \
}

SIZE_OPT void init_sdcard_and_mount() {
  // Init the SD card hardware
  unsigned ret = sdcard_init(&sd_info);
  if (ret)
    fatal_init_error("Fatal SD card init err: %d", ret);

  // Attempt to mount the FAT/exFAT filesystem, see if it is valid!
  ret = f_mount(&sdfs, "0:", 1);
  if (ret)
    fatal_init_error("Cannot mount FATfs: %d", ret);
}

void check_pending_saves() {
  // Check if there's a pending save in the SRAM, and dump it.
  // TODO: add some key combo to skip this?
  if (FR_OK == f_stat(PENDING_SAVE_FILEPATH, NULL)) {
    display_info_msg("Writing previous savegame ...");

    unsigned ecode = flush_pending_sram();
    if (ecode == ERR_SAVE_FLUSH_WRITEFAIL) {
      // Display error messages briefly if any
      display_info_clear();
      display_info_msg("Failed to write savegame to SD!");
      wait_ms(4000);
    }

    // Delete the sentinel file unconditionally.
    f_unlink(PENDING_SAVE_FILEPATH);
  }
}

volatile unsigned frame_count = 0;

// Key presses seen at V-blank time: a press is remembered even if the menu is busy (rendering,
// reading the SD card) and polls the keys too late to see it held.
static volatile uint16_t key_edges = 0;
static uint16_t key_irq_prev = 0;
static volatile unsigned key_edge_frame[10];
#define KEY_EDGE_MAX_AGE   12    // Frames: older presses are dropped (they happened during some long operation)

void irq_handler_fn() {
  // Clear all IRQs just in case
  REG_IF = 0xFFFF;
  // Gets called on every V-blank IRQ.
  frame_count++;

  const uint16_t keys = (REG_KEYINPUT ^ 0x3FF) & 0x3FF;
  const uint16_t pressed = keys & ~key_irq_prev;
  key_irq_prev = keys;
  for (unsigned i = 0; i < 10; i++)
    if (pressed & (1 << i))
      key_edge_frame[i] = frame_count;
  key_edges |= pressed;
}

// Returns (and forgets) the keys pressed since the last call.
uint16_t take_key_edges(void) {
  set_irq_enable(false);
  const uint16_t edges = key_edges;
  key_edges = 0;
  set_irq_enable(true);

  uint16_t ret = 0;
  for (unsigned i = 0; i < 10; i++)
    if ((edges & (1 << i)) && frame_count - key_edge_frame[i] <= KEY_EDGE_MAX_AGE)
      ret |= 1 << i;
  return ret;
}

// Sleeps until the next interrupt (V-blank), the CPU does nothing while the menu is idle.
static inline void cpu_halt(void) {
  __asm__ volatile("swi 2" ::: "memory", "r0", "r1", "r2", "r3");
}

uint32_t systime() {
  return (frame_count * 50) / 3;
}

// Holding R while the SuperFW firmware starts (that is, when its page shows up, no matter whether
// the console was powered on or the cart was launched from a DS) makes it ignore the settings
// stored in the SD card and use the defaults. Handy if a setting prevents the menu from working.
static inline bool defaults_key_held() {
  return ((~REG_KEYINPUT) & KEY_BUTTR) != 0;
}

// Boot logo: the ink dragon swims in from the right (frames from the "LONG" asset, drawn by
// tools/longge/gen.py), then "longge.", a red line and the version appear under it. Any key
// pressed during the animation jumps to the end. The logo stays while the SD card is set up.
typedef struct {
  char magic[4];
  uint16_t nframes, rsv;
  uint16_t pal[8];                // Entry 0 is the background
  uint8_t text_y, line_y, ver_y, grey;
  uint32_t off[];                 // Text image, then the frames (offsets from the header)
} t_longge_hdr;

#include "spanimg.h"

// Faster spanimg_draw for a cleared page: each row is built in a buffer (transparent pixels are
// written as 0, the background) and copied with 16 bit writes.
static void spanimg_draw_rows(const uint8_t *p, uint8_t *fb) {
  const unsigned x0 = p[0], xs = x0 & ~1U;
  unsigned y = p[1];
  uint16_t row[SCREEN_WIDTH / 2];
  uint8_t *rb = (uint8_t*)row;
  p += 3;
  for (unsigned h = p[-1]; h; h--, y++) {
    unsigned x = x0, n = *p++;
    if (!n)
      continue;
    rb[xs] = 0;
    while (n--) {
      const unsigned t = *p++, c = t >> 5;
      for (unsigned e = x + (t & 31) + 1; x < e; x++)
        rb[x] = c;
    }
    if (x & 1)
      rb[x++] = 0;
    volatile uint16_t *dst = (volatile uint16_t*)&fb[y * SCREEN_WIDTH];
    for (unsigned i = xs / 2; i < x / 2; i++)
      dst[i] = row[i];
  }
}

static void wait_vblanks(unsigned n) {
  while (n--) {
    while (REG_VCOUNT >= SCREEN_HEIGHT);
    while (REG_VCOUNT < SCREEN_HEIGHT);
  }
}

// Waits n V-blanks. Before the auto sleep (saver): stops early, returning true, at a key press.
static bool anim_wait(unsigned n, bool saver) {
  while (n--) {
    wait_vblanks(1);
    if (saver && (~REG_KEYINPUT & 0x3FF))
      return true;
  }
  return false;
}

// The boot and the auto sleep sounds (tools/longge/sound.py): 8-bit samples at 13379 Hz played
// on DirectSound A (timer 0 paces the FIFO, DMA 1 fills it, timer 1 counts the samples played).
// The samples live with the other assets (SDRAM): the sound has to end before the SD interface
// is turned on again. The sound registers are restored afterwards (the menu sounds use them).
#define LSND_PAD    2048                  // Silence after the samples (the stop may come late)
#define REG_DMA1SAD_W  (*((volatile uint32_t *) 0x040000BC))
#define REG_DMA1DAD_W  (*((volatile uint32_t *) 0x040000C0))
#define REG_DMA1CNT_W  (*((volatile uint16_t *) 0x040000C6))
#define REG_TM0D_W     (*((volatile uint16_t *) 0x04000100))
#define REG_TM0CNT_W   (*((volatile uint16_t *) 0x04000102))
#define REG_TM1D_W     (*((volatile uint16_t *) 0x04000104))
#define REG_TM1CNT_W   (*((volatile uint16_t *) 0x04000106))
static unsigned lsnd_len;                 // Samples of the sound playing, 0: none
static uint16_t lsnd_saved[3];

SIZE_OPT static void lsnd_start(const char *vf) {
  const void *p = get_vfile_ptr(vf);
  const int sz = get_vfile_size(vf);
  if (!p || sz <= LSND_PAD)
    return;
  lsnd_saved[0] = REG_SOUNDCNT_X;
  lsnd_saved[1] = REG_SOUNDCNT_L;
  lsnd_saved[2] = REG_SOUNDCNT_H;
  REG_SOUNDCNT_X = 0x80;                  // Master enable
  REG_SOUNDCNT_H = 0x0B06;                // PSG 100%, DMA A 100% on both sides (timer 0), FIFO reset
  REG_TM0CNT_W = 0;
  REG_TM1CNT_W = 0;
  REG_DMA1CNT_W = 0;
  REG_DMA1SAD_W = (uint32_t)p;
  REG_DMA1DAD_W = 0x040000A0;             // FIFO A
  REG_DMA1CNT_W = 0xB640;                 // On, sound FIFO timing, 32 bit, repeat, fixed destination
  REG_TM1D_W = 0;
  REG_TM1CNT_W = 0x84;                    // Counts timer 0 overflows (the samples)
  REG_TM0D_W = 65536 - 1254;              // 16.78MHz / 1254 = 13379 Hz
  REG_TM0CNT_W = 0x80;
  lsnd_len = sz - LSND_PAD;
}

static bool lsnd_playing(void) {
  return lsnd_len && REG_TM1D_W < lsnd_len;
}

SIZE_OPT static void lsnd_stop(void) {
  if (!lsnd_len)
    return;
  REG_TM0CNT_W = 0;
  REG_TM1CNT_W = 0;
  REG_DMA1CNT_W = 0;
  REG_SOUNDCNT_H = lsnd_saved[2] | 0x0800;    // (FIFO reset)
  REG_SOUNDCNT_L = lsnd_saved[1];
  REG_SOUNDCNT_X = lsnd_saved[0];
  lsnd_len = 0;
}

SIZE_OPT static bool boot_logo_run(bool saver) {
  char ver[48];
  npf_snprintf(ver, sizeof(ver), FW_VERSION_FMT, FW_VERSION_ARGS);
  const unsigned vw = font_width(ver);
  const unsigned vx = ((SCREEN_WIDTH - vw) / 2) & ~1U;
  uint8_t *page0 = (uint8_t*)&MEM_VRAM_U8[0];

  const t_longge_hdr *h = (const t_longge_hdr*)get_vfile_ptr("LONG");
  if (!h || memcmp(h->magic, "LGB1", 4)) {
    // No artwork (should not happen): just the version
    draw_text_idx8_bus16(ver, &page0[(SCREEN_HEIGHT / 2 + 18) * SCREEN_WIDTH + vx], SCREEN_WIDTH, 0x5);
    return anim_wait(saver ? 90 : 0, saver);
  }
  const uint8_t *base = (const uint8_t*)h;
  for (unsigned i = 0; i < 8; i++)
    MEM_PALETTE[i] = h->pal[i];

  // Frames are drawn on the hidden page and shown two V-blanks later (30 frames a second).
  // Page 0 is the one shown at start (and the one the boot messages are drawn on).
  const uint16_t keys0 = saver ? 0 : ~REG_KEYINPUT & 0x3FF;
  bool skip = false;
  unsigned shown = 0;
  const unsigned n = h->nframes;
  // Timer 3 at 16.4kHz paces the frames: a flip comes at the first V-blank after 1.5 frames
  // (411 ticks) since the previous one, so slow frames do not add up a whole extra frame.
  volatile uint16_t *tm3d = (volatile uint16_t*)0x0400010C, *tm3c = (volatile uint16_t*)0x0400010E;
  *tm3c = 0; *tm3d = 0; *tm3c = 0x83;
  uint16_t tflip = *tm3d;
  if (!saver || ui_sound)
    lsnd_start(saver ? "SNDS" : "SNDB");
  for (unsigned f = 0; f < n; f++) {
    if (skip)
      f = n - 1;                  // Straight to the last frame
    const unsigned pg = shown ^ 1;
    uint8_t *page = (uint8_t*)&MEM_VRAM_U8[pg * 0xA000];
    dma_memset16(page, 0, SCREEN_WIDTH * SCREEN_HEIGHT / 2);
    spanimg_draw_rows(&base[h->off[1 + f]], page);
    if (!skip) {
      while (f && (uint16_t)(*tm3d - tflip) < 411);
      wait_vblanks(1);
    }
    REG_DISPCNT = (REG_DISPCNT & ~0x10) | (pg ? 0x10 : 0);
    tflip = *tm3d;
    shown = pg;
    skip |= (~REG_KEYINPUT & 0x3FF & ~keys0) != 0;
    if (skip)
      lsnd_stop();
    if (skip && saver) {
      *tm3c = 0;
      return true;
    }
  }
  *tm3c = 0;
  if (shown) {
    // Same picture on page 0, then show it (no visible change)
    dma_memcpy16(page0, (const void*)&MEM_VRAM_U8[0xA000], SCREEN_WIDTH * SCREEN_HEIGHT / 2);
    REG_DISPCNT &= ~0x10;
  }

  spanimg_draw(&base[h->off[0]], page0, 0, 0);
  const uint8_t *timg = &base[h->off[0]];
  const unsigned tw = SCREEN_WIDTH - 2 * timg[0];
  const unsigned lw = MAX(tw, vw), lx = (SCREEN_WIDTH - lw) / 2;
  if (!skip && anim_wait(8, saver))
    return true;
  for (unsigned s = 1; s <= 8; s++) {
    for (unsigned x = lx + lw * (s - 1) / 8; x < lx + lw * s / 8; x++) {
      spanimg_pixel(page0, x, h->line_y, 3);       // Palette entry 3 is the red
      spanimg_pixel(page0, x, h->line_y + 1, 3);
    }
    if (!skip && anim_wait(2, saver))
      return true;
  }
  draw_text_idx8_bus16(ver, &page0[h->ver_y * SCREEN_WIDTH + vx], SCREEN_WIDTH, h->grey);
  // Half a second with the whole logo (it also stays during the SD card setup), before the auto
  // sleep a second and a half
  return !skip && anim_wait(saver ? 90 : 30, saver);
}

// Boot logo, or (saver) the one before the auto sleep: then any key ends it right away (true).
// With its sound: at boot the logo stays until the sound ends (a key cuts both short).
static bool boot_logo_anim(bool saver) {
  const bool r = boot_logo_run(saver);
  while (!saver && lsnd_playing() && !(~REG_KEYINPUT & 0x3FF))
    wait_vblanks(1);
  lsnd_stop();
  return r;
}

// Auto sleep: the boot animation once, then the console goes to sleep (BIOS Stop: CPU, screen and
// sound off) and any key wakes it up. A key during the animation goes back right away.
// The key that ends it is not seen by the menu. The menu sets up its video mode again afterwards.
#define REG_KEYCNT_W   (*((volatile uint16_t *) 0x04000132))

static void screen_sleep(void) {
  const uint16_t dispcnt = REG_DISPCNT, ie = REG_IE, ime = REG_IME, keycnt = REG_KEYCNT_W;
  REG_IME = 0;
  REG_DISPCNT = dispcnt | 0x80;                  // Forced blank before stopping
  REG_KEYCNT_W = 0x4000 | 0x3FF;                 // Keypad IRQ when any key is pressed
  REG_IE = 0x1000;
  REG_IF = 0x1000;
  __asm__ volatile ("swi 0x03" ::: "r0", "r1", "r2", "r3", "memory");     // BIOS Stop
  REG_IF = 0x1000;
  REG_KEYCNT_W = keycnt;
  REG_IE = ie;
  REG_DISPCNT = dispcnt;
  REG_IME = ime;
}

SIZE_OPT void auto_sleep_run(void) {
  uint16_t pal[8];
  for (unsigned i = 0; i < 8; i++)
    pal[i] = MEM_PALETTE[i];
  REG_DISPCNT = 0x80;
  REG_BLDCNT = 0;
  REG_BGxCNT(2) = 0;
  REG_BG2PA = 0x100;
  REG_BG2PB = 0;
  REG_BG2PC = 0;
  REG_BG2PD = 0x100;
  REG_BG2X = 0;
  REG_BG2Y = 0;

  // (the frames are in the SDRAM assets: the SD interface is off meanwhile, see main_gba)
  set_supercard_mode(MAPPED_SDRAM, true, false);
  wait_vblanks(1);
  REG_DISPCNT = 0x80;
  dma_memset16(MEM_VRAM, 0, 2 * 0xA000 / 2);     // Both mode 4 pages, background colour
  MEM_PALETTE[0] = 0;
  REG_DISPCNT = 0x0404;                           // Mode 4, BG2, page 0
  if (!boot_logo_anim(true))
    screen_sleep();
  set_supercard_mode(MAPPED_SDRAM, true, true);

  // Back to the menu once the keys are released, without the press
  REG_DISPCNT = 0x80;
  while (~REG_KEYINPUT & 0x3FF)
    wait_vblanks(1);
  take_key_edges();
  for (unsigned i = 0; i < 8; i++)
    MEM_PALETTE[i] = pal[i];
}

SIZE_OPT static int main_gba() {
  bool use_defaults = defaults_key_held();

  // Setup (if enabled) the SIO in UART mode so we can log stuff.
  #ifdef ENABLE_UART_LOGGING
    REG_RCNT   = 0x0000;
    REG_SIOCNT = 0x0000;
    REG_SIOCNT = 0x3583;  // UART MODE (115200bps)
  #endif

  // Setup WAITCNT for faster SD-card access.
  REG_WAITCNT = 0x40c0;    // 0x8-0x9: Use 4/2 waitstates (default, slow for SDRAM)
                           // 0xA-0xB: Use 2/1 for fast SD interface access

  // Video is configured in Mode 4 with the logo rendered on the screen.

  // Setup the ROM mapping to allow SD driver. Allow SDRAM usage (as buffer)
  set_supercard_mode(MAPPED_SDRAM, true, true);

  // The logo animation (its frames are in the SDRAM assets). The SD interface must be off while
  // reading them: with it on, the upper 16MiB (where the assets live) reads back its registers.
  set_supercard_mode(MAPPED_SDRAM, true, false);
  nds_handoff_read();     // What the NDS launcher passed (when it booted us), read once
  boot_logo_anim(false);
  set_supercard_mode(MAPPED_SDRAM, true, true);
  use_defaults |= defaults_key_held();

  // This hangs on failure since it is fatal.
  init_sdcard_and_mount();
  use_defaults |= defaults_key_held();

  // Check if we need to save SRAM before doing anything else.
  check_pending_saves();

  // Check if there's a pending SRAM test and perform it.
  int sram_tres = check_peding_sram_test();

  // Load settings files (unless R is held, sample it once more since SD init takes a while)
  use_defaults |= defaults_key_held();
  if (use_defaults) {
    display_info_msg("R held: using default settings");
  } else {
    load_settings();
  }

  // Load patchdb info.
  set_supercard_mode(MAPPED_SDRAM, true, false);
  memset(&pdbinfo, 0, sizeof(pdbinfo));
  patchmem_dbinfo((uint8_t*)ROM_PATCHDB_U8, &pdbinfo.patch_count, pdbinfo.version, pdbinfo.date, pdbinfo.creator);
  set_supercard_mode(MAPPED_SDRAM, true, true);

  // Configure video mode so we can render the menu.
  setup_video();

  // Setup the IRQ handler, we track V-Blank interrupt (to count frames)
  REG_DISPSTAT |= DISPSTAT_VBLANK_IRQ;
  REG_IRQ_HANDLER_ADDR = (uintptr_t)&gba_irq_handler;
  REG_IF = 0xFFFF;
  REG_IE = 0x0001;
  REG_IME = 1;
  set_irq_enable(true);
  nds_handoff_irq_ready();

  // Initialize menu, start displaying some UI to the user.
  menu_init(sram_tres);
  menu_open_launch_path();

  menu_render(1);
  menu_flip();

  // Frames are only drawn when something changes: after key presses and while animations run.
  // An idle menu costs nothing (and the screen simply keeps showing the last frame).
  bool redraw = false;
  unsigned prev_frame = frame_count;
  unsigned idle_since = frame_count;    // Last frame with a key down (for the auto sleep)
  while (1) {
    uint16_t mkeys = get_keypress();
    if (mkeys) {
      menu_keypress(mkeys);
      redraw = true;
    }

    if (mkeys || (~REG_KEYINPUT & 0x3FF))
      idle_since = frame_count;
    else {
      const unsigned sf = menu_saver_frames();
      if (sf && frame_count - idle_since >= sf) {
        menu_saver_begin();
        auto_sleep_run();
        menu_saver_end();
        idle_since = prev_frame = frame_count;
        redraw = true;
      }
    }

    if (menu_background())
      redraw = true;

    const unsigned cframe = frame_count;
    if (redraw || !menu_is_idle()) {
      // Animations advance once per video frame, wait for the next one if it hasn't started yet.
      if (!redraw && cframe == prev_frame) {
        cpu_halt();
        continue;
      }

      #ifdef EMU_SD
      const unsigned t0f = frame_count, t0v = REG_VCOUNT;
      #endif
      menu_render(cframe != prev_frame ? cframe - prev_frame : 1);
      redraw = false;
      #ifdef EMU_SD
      {   // Test builds report how many scanlines the render took (228 per frame) to the emulator
        volatile uint32_t *dbg = (volatile uint32_t*)0x09F00040;
        // frame_count ticks at V-blank (line 160), so count lines from there.
        const unsigned v1 = REG_VCOUNT, f1 = frame_count;
        const int lines = (int)(f1 - t0f) * 228 + (int)((v1 + 68) % 228) - (int)((t0v + 68) % 228);
        dbg[0] = lines;
        dbg[1]++;
        dbg[2] += lines;
      }
      #endif

      wait_for_vblank();    // Avoid tearing.
      menu_flip();
    } else {
      cpu_halt();           // Nothing to draw: wait for the next V-blank (keys are read once per frame)
    }
    prev_frame = cframe;
  }

  return 0;
}

static int main_nds() {
  // Video is already ON and inited along with some basic initialization.

  // Mount SD card.
  set_supercard_mode(MAPPED_SDRAM, true, true);
  init_sdcard_and_mount();

  // Check if we need to save SRAM before doing anything else.
  check_pending_saves();

  // Proceed to load BOOT.NDS from disk, if exists
  unsigned errc = load_nds("/BOOT.NDS", (void*)dldi_payload);

  if (errc)
    fatal_init_error("Cannot load BOOT.NDS: %d", errc);

  // Proceed with ARM7 sync and reset to homebrew.
  nds_launch();

  // Should never reach here :D
  while (1);

  return 0;
}

int main() {
  // Detect whether we are running on GBA or NDS.
  isgba = !running_on_nds();
  // Similarly detect if EWRAM seems overclockable (GBA but not micro).
  fastew = test_fast_ewram();

  // Take a look at what flash we have.
  flash_identify(&flashinfo);

  if (isgba)
    return main_gba();
  else
    return main_nds();
}

