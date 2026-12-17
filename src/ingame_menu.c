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
#include "save.h"
#include "util.h"
#include "cheats.h"
#include "nanoprintf.h"
#include "fonts/font_render.h"
#include "autogen/menu_messages.h"
#include "res/logo.h"
#include "spanimg.h"
#include "fwversion.h"
#include "fatfs/ff.h"
#include "supercard_driver.h"
#include "res/icons-menu.h"
#include "ingame.h"
#include "ndshandoff.h"

#include "directsave.h"
#include "txtview.h"
#include "imgutil.h"

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))

#define SAVESTATE_VERSION       0x00010000

// ASM functions and varibles:
extern unsigned has_rtc_support;
extern unsigned ingame_menu_lang;
extern uint32_t cheat_base_addr;
extern void *font_base_addr;                     // Font pack (12px or 10px glyphs)
extern uint32_t menu_anim_speed;
extern uint16_t ingame_menu_palette[8];
extern uint32_t savefile_backups;                // Num of save backups to create
extern uint32_t scratch_base, scratch_size;      // Space to write snapshots (in memory)
extern uint32_t spill_addr;                      // Spill buffer that gets reloaded on IGM exit
extern char savefile_pattern[256];
extern char savestate_pattern[256];
extern char guide_file[256];                     // Text guide (.txt next to the ROM)
uint32_t fiq_frames_swap(uint32_t keep);         // Play time counter (V-blanks), see ingame.S
extern uint32_t ingame_sleep_frames;             // Auto sleep: V-blanks without a key (~0: never)
extern uint32_t ingame_clock_ts;                 // NDS clock (seconds since 2000), 0: none
uint32_t fiq_idle_take(void);                    // Auto sleep counter (V-blanks without a key)
static uint32_t play_secs;                       // Play time of the game (seconds)

void reset_game();
void reset_fw();
void set_undef_lrsp(uint32_t, uint32_t);
uint32_t get_undef_lr(void);
uint32_t get_undef_sp(void);
void fast_mem_cpy_256(void *dst, const void *src, unsigned count);
void fast_mem_clr_256(void *addr, uint32_t value, unsigned count);
void set_entrypoint_hook(bool process_cheats);
uint32_t *get_cheat_table();

#define MAX_SPEED_OPTS      6   // Sync with common.h

#define MAX_DISK_SLOTS      5
#define MAX_MEM_SLOTS      32

#define FG_COLOR    16
#define BG_COLOR    17
#define HI_COLOR    18
#define SH_COLOR    19
#define BL_COLOR    20
#define ICON_PAL   128

#define THREEDOTS_WIDTH      9
#define ANIM_INITIAL_WAIT  128

#define SAVE_ICON            0    // Cannot save icon
#define DISK_ICON            1
#define DISK_ICON_DISABLED   2
#define MEM_ICON             3
#define MEM_ICON_DISABLED    4

#define NOSELBAR           240

#define MEM_VRAM_U8            (((volatile  uint8_t *) 0x06000000))
#define MEM_ROM_U8             (((volatile  uint8_t *) 0x08000000))
#define MEM_ROM_U16(off)       (((volatile  uint16_t *) (0x08000000 + (off))))

static unsigned submenu;
static unsigned copt;
static t_dec_date rtc_date;
static unsigned rtc_speed;
static struct {
  const char *msg;
  void (*callback)();
  unsigned opt;
} popup;
static unsigned franim = 0;
static unsigned selbarpos;      // Y of the text of the selected row (NOSELBAR: no bar)
static bool selbar_direct;      // selbarpos is animated already (the cheat list does it)

// Animations (as in the firmware menu): the bar glides to the selected row, the cheat list scrolls
// smoothly. Positions are in 1/16 pixels, -1: not shown (the next target is taken as is).
static int bar16 = -1, csel16 = -1, cscr16 = -1;
static unsigned anim_el;        // Frames since the previous menu frame (up to 6)

// (no gliding when the "animations" setting of the firmware is off)
static void glide_step(int *cur, int tgt) {
  if (*cur < 0 || (menu_anim_speed & IGM_NO_ANIM)) {
    *cur = tgt;
    return;
  }
  for (unsigned f = 0; f < anim_el && *cur != tgt; f++) {
    const int d = tgt - *cur;
    if (d > -24 && d < 24)
      *cur = tgt;
    else
      *cur += (d * 5) / 16;
  }
}

// Selection bar / list rows, they follow the font pack (12px or 10px glyphs, see font_pack_10px)
static unsigned row_h = 14;     // Bar height and cheat list row pitch
static unsigned bar_dy = 1;     // Bar top - text Y

#define BAR_X0          4       // Selection bar horizontal span [BAR_X0, BAR_X1)
#define BAR_X1        232
#define LIST_TOP       32       // Top of the first cheat row
#define DIR_KEYS       (KEY_BUTTUP | KEY_BUTTDOWN | KEY_BUTTLEFT | KEY_BUTTRIGHT)
#define REPEAT_DELAY   18       // Frames a direction is held before it starts repeating
#define REPEAT_RATE     4       // Frames between repeats

// Frame counter. The timers are stopped while the menu runs and a loop iteration can take more
// than one frame (the cheat list draws many lines), so the frames are counted by watching VCOUNT
// wrap around: vtick() runs often enough (less than a frame apart) while rendering and waiting.
static unsigned vc_last, vframes;
static inline void vtick(void) {
  const unsigned v = REG_VCOUNT;
  if (v < vc_last)
    vframes++;
  vc_last = v;
}

// Clock for the file dates (save states, screenshots, save backups): the NDS clock that came
// when the game started, moved on by the play time each time the menu opens, plus the time
// spent in the menu (vframes since clock_vf). Without the NDS clock: 2024-01-01, as before.
static unsigned clock_vf;
// ingame_clock_ts sits in the payload's code area (EWRAM, filled by the loader): what the menu changes there is gone when
// it closes, so the next visit would start from the game's start time again. The live clock is kept in the saved data
// (the IWRAM .data/.bss that is written back on exit), taken from ingame_clock_ts at the first visit.
static uint32_t clock_live;
static bool clock_live_set;
static void clock_begin(void) {
  if (!clock_live_set) {
    clock_live = ingame_clock_ts;
    clock_live_set = true;
  }
}
DWORD get_fattime(void) {
  clock_begin();
  if (!clock_live)
    return ((DWORD)(2024 - 1980) << 25) | (1 << 21) | (1 << 16);
  t_dec_date d;
  timestamp2date(clock_live + (vframes - clock_vf) / 60, &d);
  return ((DWORD)(d.year + 20) << 25) | ((DWORD)d.month << 21) | ((DWORD)d.day << 16) |
         (d.hour << 11) | (d.min << 5) | (d.sec >> 1);
}

const uint8_t animspd_lut[] = {
  2,    //  8 pix/second
  3,    // 12 pix/second
  6,    // 24 pix/second
  8,    // 32 pix/second
  12,   // 48 pix/second
};

static int num_mem_savestates, num_dsk_savestates;

// Save states: one quick slot in memory (lost on power off) and the SD slots 1..5. Each SD slot
// keeps the state and its 3 older copies (every save pushes them up). Before a load, the game as
// it was goes to a memory slot of its own, so the load can be undone (one step, lost on power off).
#define SS_SLOTS       (1 + MAX_DISK_SLOTS)   // 0: the quick slot, 1..5: SD
#define SS_VERS        4                      // SD: the state and its 3 older copies
#define SS_TMP         SS_VERS                // (the file written before it takes the place)
#define SS_PTMAGIC     0x5450                 // Header pad: play time (pad[0..1]) is there
#define SS_UNDO_SLOT   1                      // Memory slot of the undo copy (the quick slot is 0)
enum { SS_OP_SAVE = 1, SS_OP_LOAD, SS_OP_UNDO };
static int ss_slot;                           // The slot under the cursor
static int ss_last = -1;                      // The slot last saved to or loaded from (the cursor starts there)
static uint8_t ss_ver[SS_SLOTS];              // The copy shown of each SD slot (0: the latest)
static int32_t ss_info[SS_SLOTS][SS_VERS];    // 0: not read, 1: empty, 2: saved, 3+: saved, played n-3 seconds
static uint8_t ss_arm;                        // A pressed once: 1 to overwrite, 2 to delete
static uint8_t ss_busy;                       // An SS_OP, done once its "saving" frame is on screen
static bool ss_undo;                          // The undo copy is there
static bool ss_shown;                         // The "saving" frame was drawn

void memory_set16(uint16_t *addr, uint16_t value, unsigned count) {
  while (count--)
    *addr++ = value;
}

void memory_copy16(uint16_t *addr, const uint16_t *src, unsigned count) {
  while (count--)
    *addr++ = *src++;
}

void memory_copy32(uint32_t *addr, const uint32_t *src, unsigned count) {
  while (count--)
    *addr++ = *src++;
}


// Save state management.

// Savestates take 388 KiB:
// VRAM(96KB) + IWRAM(32KB) + EWRAM(256KB) + PAL/OAM/IO(3KB) + regs... (1KB)
// CPU regs (16 regs) also include CPSR and SPSR (for each mode) and shadow regs.
#define SAVESTATE_SIZE_KB       388
_Static_assert(sizeof(t_savestate_snapshot) == SAVESTATE_SIZE_KB*1024, "Save state size is no bigger than 388KB");

static inline void* get_memslot_addr(unsigned slotnum) {
  return (void*)(scratch_base + ((slotnum * 388) << 10));
}

// The play time goes in the header (shown next to the slot)
static void ss_stamp(t_savestate_header *h) {
  h->pad[0] = play_secs;
  h->pad[1] = play_secs >> 16;
  h->pad[2] = SS_PTMAGIC;
}

static int32_t ss_hinfo(const t_savestate_header *h) {
  return h->pad[2] == SS_PTMAGIC ? 3 + (int32_t)(h->pad[0] | h->pad[1] << 16) : 2;
}

// The save state is a bit all over the place, since entering the menu only
// swaps some partial state (to save space and be faster).
void take_mem_snapshot(void *buffer) {
  // Memory layout in ingame.h

  const t_spilled_region *spill_ptr = (t_spilled_region*)spill_addr;
  t_savestate_snapshot *save_ptr = (t_savestate_snapshot*)buffer;

  // Copy the (partially) spilled buffers first.
  fast_mem_cpy_256(save_ptr->iwram, spill_ptr->low_iwram, sizeof(spill_ptr->low_iwram));
  fast_mem_cpy_256(save_ptr->ewram, spill_ptr->low_ewram, sizeof(spill_ptr->low_ewram));
  fast_mem_cpy_256(save_ptr->vram,  spill_ptr->low_vram,  sizeof(spill_ptr->low_vram));
  fast_mem_cpy_256(save_ptr->palette, spill_ptr->palette, sizeof(spill_ptr->palette));
  fast_mem_cpy_256(save_ptr->oamem, spill_ptr->oam, sizeof(spill_ptr->oam));

  // Copy the remaining memory chunks (high segments)
  const uint8_t *IWRAM_BUF = (uint8_t*)0x03000000;
  fast_mem_cpy_256(&save_ptr->iwram[sizeof(spill_ptr->low_iwram)], &IWRAM_BUF[sizeof(spill_ptr->low_iwram)],
                   32*1024 - sizeof(spill_ptr->low_iwram));

  const uint8_t *EWRAM_BUF = (uint8_t*)0x02000000;
  fast_mem_cpy_256(&save_ptr->ewram[sizeof(spill_ptr->low_ewram)], &EWRAM_BUF[sizeof(spill_ptr->low_ewram)],
                   256*1024 - sizeof(spill_ptr->low_ewram));

  const uint8_t *VRAM_BUF = (uint8_t*)0x06000000;
  fast_mem_cpy_256(&save_ptr->vram[sizeof(spill_ptr->low_vram)], &VRAM_BUF[sizeof(spill_ptr->low_vram)],
                   96*1024 - sizeof(spill_ptr->low_vram));

  const uint8_t *IORAM_BUF = (uint8_t*)0x04000000;
  fast_mem_cpy_256(save_ptr->ioram, IORAM_BUF, sizeof(save_ptr->ioram));

  // Some I/O registers have been spilled to the spill area, we copy them too.
  t_iomap *siomap = (t_iomap*)save_ptr->ioram;
  siomap->dispcnt  = spill_ptr->dispcnt;
  siomap->dispstat = spill_ptr->dispstat;
  siomap->bldcnt   = spill_ptr->bldcnt;
  siomap->bldalpha = spill_ptr->bldalpha;
  siomap->soundcnt = spill_ptr->soundcnt;
  for (unsigned i = 0; i < 4; i++) {
    siomap->tms[i].tm_cntl = spill_ptr->tm_cnt[i];
    siomap->dma[i].ctrl    = spill_ptr->dma_cnt[i];
    siomap->bg_cnt[i]      = spill_ptr->bg_cnt[i];
  }

  memory_copy32(save_ptr->regs.cpu_regs, spill_ptr->cpu_regs, sizeof(save_ptr->regs.cpu_regs) / 4);

  save_ptr->regs.cpsr = spill_ptr->cpsr;

  memory_copy32(save_ptr->regs.irq_regs, spill_ptr->irq_regs, sizeof(save_ptr->regs.irq_regs) / 4);
  memory_copy32(save_ptr->regs.fiq_regs, spill_ptr->fiq_regs, sizeof(save_ptr->regs.fiq_regs) / 4);
  memory_copy32(save_ptr->regs.sup_regs, spill_ptr->sup_regs, sizeof(save_ptr->regs.sup_regs) / 4);
  memory_copy32(save_ptr->regs.abt_regs, spill_ptr->abt_regs, sizeof(save_ptr->regs.abt_regs) / 4);
  memory_copy32(save_ptr->regs.und_regs, spill_ptr->und_regs, sizeof(save_ptr->regs.und_regs) / 4);

  // Complete the state by clearing empty regions and completing the header
  memory_set16(save_ptr->header.pad, 0, sizeof(save_ptr->header.pad) / 2);
  memory_set16(save_ptr->regs.pad, 0, sizeof(save_ptr->regs.pad) / 2);
  save_ptr->header.signature[0] = SIGNATURE_A;
  save_ptr->header.signature[1] = SIGNATURE_B;
  save_ptr->header.signature[2] = SIGNATURE_C;
  save_ptr->header.version = SAVESTATE_VERSION;
  ss_stamp(&save_ptr->header);
}

bool write_rom_buffer(FIL *fd, const void *buffer, unsigned size, void *tmpbuf) {
  // If the IGM is loaded in the higher 16MB of ROM space, the spill buffer
  // and the SD driver cannot be mapped simultaneously. So we just use
  // a tmp buffer to copy/write stuff.
  // tmpbuf is 1024 bytes long, size is a multiple of 1024 bytes.

  const uint8_t* ptr = (uint8_t*)buffer;
  for (unsigned off = 0; off < size; off += 1024) {
    set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can read spill area.
    memory_copy32((uint32_t*)tmpbuf, (uint32_t*)&ptr[off], 1024 / 4);
    set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can write to the SD card

    UINT wrbytes;
    if (FR_OK != f_write(fd, tmpbuf, 1024, &wrbytes) || wrbytes != 1024)
      return false;
  }

  return true;
}

// Same as above but we write directly to disk.
bool writefd_mem_snapshot(FIL *fd) {
  // Must write stuff in order, ideally in chunks multiple of 512 bytes.
  union {
    t_savestate_header header;
    t_savestate_regs regs;
    t_iomap iomap;
    uint8_t buf[1024];
  } tmp;
  _Static_assert(sizeof(tmp.header) == 512, "The header structure is 512 bytes in size");
  _Static_assert(sizeof(tmp.regs) == 512, "The regs structure is 512 bytes in size");
  _Static_assert(sizeof(tmp.iomap) == 1024, "The I/O structure is 1024 bytes in size");
  UINT wrbytes;
  const t_spilled_region *spill_ptr = (t_spilled_region*)spill_addr;

  memset(&tmp.header, 0, sizeof(tmp.header));
  tmp.header.signature[0] = SIGNATURE_A;
  tmp.header.signature[1] = SIGNATURE_B;
  tmp.header.signature[2] = SIGNATURE_C;
  tmp.header.version = SAVESTATE_VERSION;
  ss_stamp(&tmp.header);
  if (FR_OK != f_write(fd, &tmp.header, sizeof(tmp.header), &wrbytes) || wrbytes != sizeof(tmp.header))
    return false;

  set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can read spill area.
  memset(&tmp.regs, 0, sizeof(tmp.regs));
  tmp.regs.cpsr = spill_ptr->cpsr;
  memory_copy32(tmp.regs.cpu_regs, spill_ptr->cpu_regs, sizeof(tmp.regs.cpu_regs) / 4);
  memory_copy32(tmp.regs.irq_regs, spill_ptr->irq_regs, sizeof(tmp.regs.irq_regs) / 4);
  memory_copy32(tmp.regs.fiq_regs, spill_ptr->fiq_regs, sizeof(tmp.regs.fiq_regs) / 4);
  memory_copy32(tmp.regs.sup_regs, spill_ptr->sup_regs, sizeof(tmp.regs.sup_regs) / 4);
  memory_copy32(tmp.regs.abt_regs, spill_ptr->abt_regs, sizeof(tmp.regs.abt_regs) / 4);
  memory_copy32(tmp.regs.und_regs, spill_ptr->und_regs, sizeof(tmp.regs.und_regs) / 4);
  set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can write to the SD card
  if (FR_OK != f_write(fd, &tmp.regs, sizeof(tmp.regs), &wrbytes) || wrbytes != sizeof(tmp.regs))
    return false;

  // Write the I/O RAM but patch in the spilled registers too.
  const uint32_t *IORAM_BUF = (uint32_t*)0x04000000;
  memory_copy32((uint32_t*)&tmp.iomap, IORAM_BUF, 1024 / 4);
  set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can read spill area.
  tmp.iomap.dispcnt  = spill_ptr->dispcnt;
  tmp.iomap.dispstat = spill_ptr->dispstat;
  tmp.iomap.bldcnt   = spill_ptr->bldcnt;
  tmp.iomap.bldalpha = spill_ptr->bldalpha;
  tmp.iomap.soundcnt = spill_ptr->soundcnt;
  for (unsigned i = 0; i < 4; i++) {
    tmp.iomap.tms[i].tm_cntl = spill_ptr->tm_cnt[i];
    tmp.iomap.dma[i].ctrl    = spill_ptr->dma_cnt[i];
    tmp.iomap.bg_cnt[i]      = spill_ptr->bg_cnt[i];
  }
  set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can write to the SD card
  if (FR_OK != f_write(fd, &tmp.iomap, sizeof(tmp.iomap), &wrbytes) || wrbytes != sizeof(tmp.iomap))
    return false;

  if (!write_rom_buffer(fd, spill_ptr->palette, sizeof(spill_ptr->palette), tmp.buf))
    return false;

  if (!write_rom_buffer(fd, spill_ptr->oam, sizeof(spill_ptr->oam), tmp.buf))
    return false;

  // VRAM, spilled, then actual data
  const uint8_t *VRAM_BUF = (uint8_t*)0x06000000;
  const unsigned highsize = 96*1024 - sizeof(spill_ptr->low_vram);

  if (!write_rom_buffer(fd, spill_ptr->low_vram, sizeof(spill_ptr->low_vram), tmp.buf))
    return false;
  if (FR_OK != f_write(fd, &VRAM_BUF[sizeof(spill_ptr->low_vram)], highsize, &wrbytes) || wrbytes != highsize)
    return false;

  // Same for IWRAM and EWRAM
  const uint8_t *IWRAM_BUF = (uint8_t*)0x03000000;
  const unsigned highsize2 = 32*1024 - sizeof(spill_ptr->low_iwram);
  if (!write_rom_buffer(fd, spill_ptr->low_iwram, sizeof(spill_ptr->low_iwram), tmp.buf))
    return false;
  if (FR_OK != f_write(fd, &IWRAM_BUF[sizeof(spill_ptr->low_iwram)], highsize2, &wrbytes) || wrbytes != highsize2)
    return false;

  const uint8_t *EWRAM_BUF = (uint8_t*)0x02000000;
  const unsigned highsize3 = 256*1024 - sizeof(spill_ptr->low_ewram);
  if (!write_rom_buffer(fd, spill_ptr->low_ewram, sizeof(spill_ptr->low_ewram), tmp.buf))
    return false;
  if (FR_OK != f_write(fd, &EWRAM_BUF[sizeof(spill_ptr->low_ewram)], highsize3, &wrbytes) || wrbytes != highsize3)
    return false;

  return true;
}



bool load_mem_snapshot(const void *buffer) {

  t_spilled_region *spill_ptr = (t_spilled_region*)spill_addr;
  const t_savestate_snapshot *save_ptr = (t_savestate_snapshot*)buffer;

  if (save_ptr->header.signature[0] != SIGNATURE_A ||
      save_ptr->header.signature[1] != SIGNATURE_B ||
      save_ptr->header.signature[2] != SIGNATURE_C)
    return false;

  if (save_ptr->header.version != SAVESTATE_VERSION)
    return false;

  // Copy the (partially) spilled buffers first.
  fast_mem_cpy_256(spill_ptr->low_iwram, save_ptr->iwram, sizeof(spill_ptr->low_iwram));
  fast_mem_cpy_256(spill_ptr->low_ewram, save_ptr->ewram, sizeof(spill_ptr->low_ewram));
  fast_mem_cpy_256(spill_ptr->low_vram,  save_ptr->vram,  sizeof(spill_ptr->low_vram));
  fast_mem_cpy_256(spill_ptr->palette, save_ptr->palette, sizeof(spill_ptr->palette));
  fast_mem_cpy_256(spill_ptr->oam, save_ptr->oamem, sizeof(spill_ptr->oam));

  // Copy the remaining memory chunks (high segments)
  uint8_t *IWRAM_BUF = (uint8_t*)0x03000000;
  fast_mem_cpy_256(&IWRAM_BUF[sizeof(spill_ptr->low_iwram)], &save_ptr->iwram[sizeof(spill_ptr->low_iwram)],
                   32*1024 - sizeof(spill_ptr->low_iwram));

  uint8_t *EWRAM_BUF = (uint8_t*)0x02000000;
  fast_mem_cpy_256(&EWRAM_BUF[sizeof(spill_ptr->low_ewram)], &save_ptr->ewram[sizeof(spill_ptr->low_ewram)],
                   256*1024 - sizeof(spill_ptr->low_ewram));

  uint8_t *VRAM_BUF = (uint8_t*)0x06000000;
  fast_mem_cpy_256(&VRAM_BUF[sizeof(spill_ptr->low_vram)], &save_ptr->vram[sizeof(spill_ptr->low_vram)],
                   96*1024 - sizeof(spill_ptr->low_vram));

  // Write spilled-area I/O regs so they can be restored at menu-exit point.
  const t_iomap *saved_io = (t_iomap*)save_ptr->ioram;
  spill_ptr->dispcnt  = saved_io->dispcnt;
  spill_ptr->dispstat = saved_io->dispstat;
  spill_ptr->bldcnt   = saved_io->bldcnt;
  spill_ptr->bldalpha = saved_io->bldalpha;
  spill_ptr->soundcnt = saved_io->soundcnt;
  for (unsigned i = 0; i < 4; i++) {
    spill_ptr->tm_cnt[i]  = saved_io->tms[i].tm_cntl;
    spill_ptr->dma_cnt[i] = saved_io->dma[i].ctrl;
    spill_ptr->bg_cnt[i]  = saved_io->bg_cnt[i];
  }

  // We cannot restore the full I/O space, many read only, write only and weird registers.
  // Let's restore them a bit more selectively.
  t_iomap *curr_ro_io = (t_iomap*)0x04000000;
  curr_ro_io->winin  = saved_io->winin;            // LCD registers (the rest are write only!)
  curr_ro_io->winout = saved_io->winout;
  curr_ro_io->sound1cnt   = saved_io->sound1cnt;   // Sound registers
  curr_ro_io->sound1cnt_x = saved_io->sound1cnt_x;
  curr_ro_io->sound2cnt_l = saved_io->sound2cnt_l;
  curr_ro_io->sound3cnt   = saved_io->sound3cnt;
  curr_ro_io->sound3cnt_x = saved_io->sound3cnt_x;
  curr_ro_io->sound4cnt_l = saved_io->sound4cnt_l;
  curr_ro_io->soundcnt_x  = saved_io->soundcnt_x;
  curr_ro_io->keycnt  = saved_io->keycnt;          // Input regs
  curr_ro_io->reg_ie  = saved_io->reg_ie;          // IRQ regs
  curr_ro_io->master_ie  = saved_io->master_ie;

  for (unsigned i = 0; i < 4; i++)                 // Timers
    curr_ro_io->tms[i].tm_cnth  = saved_io->tms[i].tm_cnth;

  // TODO: Restore SIO registers too?

  // Register restore
  memory_copy32(spill_ptr->cpu_regs, save_ptr->regs.cpu_regs, sizeof(save_ptr->regs.cpu_regs) / 4);
  spill_ptr->cpsr = save_ptr->regs.cpsr;

  memory_copy32(spill_ptr->irq_regs, save_ptr->regs.irq_regs, sizeof(save_ptr->regs.irq_regs) / 4);
  memory_copy32(spill_ptr->fiq_regs, save_ptr->regs.fiq_regs, sizeof(save_ptr->regs.fiq_regs) / 4);
  memory_copy32(spill_ptr->sup_regs, save_ptr->regs.sup_regs, sizeof(save_ptr->regs.sup_regs) / 4);
  memory_copy32(spill_ptr->abt_regs, save_ptr->regs.abt_regs, sizeof(save_ptr->regs.abt_regs) / 4);
  memory_copy32(spill_ptr->und_regs, save_ptr->regs.und_regs, sizeof(save_ptr->regs.und_regs) / 4);

  return true;
}


bool read_rom_buffer(FIL *fd, void *buffer, unsigned size, void *tmpbuf) {
  // Similar to write_rom_buffer, but just in the other direction.
  uint8_t* ptr = (uint8_t*)buffer;
  for (unsigned off = 0; off < size; off += 1024) {
    set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can read from the SD card

    UINT rdbytes;
    if (FR_OK != f_read(fd, tmpbuf, 1024, &rdbytes) || rdbytes != 1024)
      return false;

    set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can write spill area.
    memory_copy32((uint32_t*)&ptr[off], (uint32_t*)tmpbuf, 1024 / 4);
  }

  set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can read from the SD card
  return true;
}


bool readfd_mem_snapshot(FIL *fd) {

  t_spilled_region *spill_ptr = (t_spilled_region*)spill_addr;

  union {
    t_savestate_header header;
    t_savestate_regs regs;
    t_iomap iomap;
    uint8_t buf[1024];
  } tmp;
  _Static_assert(sizeof(tmp.header) == 512, "The header structure is 512 bytes in size");
  _Static_assert(sizeof(tmp.regs) == 512, "The regs structure is 512 bytes in size");
  _Static_assert(sizeof(tmp.iomap) == 1024, "The I/O structure is 1024 bytes in size");
  UINT rdbytes;

  if (FR_OK != f_read(fd, &tmp.header, sizeof(tmp.header), &rdbytes) || rdbytes != sizeof(tmp.header))
    return false;

  if (tmp.header.signature[0] != SIGNATURE_A ||
      tmp.header.signature[1] != SIGNATURE_B ||
      tmp.header.signature[2] != SIGNATURE_C)
    return false;

  if (tmp.header.version != SAVESTATE_VERSION)
    return false;

  if (FR_OK != f_read(fd, &tmp.regs, sizeof(tmp.regs), &rdbytes) || rdbytes != sizeof(tmp.regs))
    return false;

  set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can write spill area.
  spill_ptr->cpsr = tmp.regs.cpsr;
  memory_copy32(spill_ptr->cpu_regs, tmp.regs.cpu_regs, sizeof(tmp.regs.cpu_regs) / 4);
  memory_copy32(spill_ptr->irq_regs, tmp.regs.irq_regs, sizeof(tmp.regs.irq_regs) / 4);
  memory_copy32(spill_ptr->fiq_regs, tmp.regs.fiq_regs, sizeof(tmp.regs.fiq_regs) / 4);
  memory_copy32(spill_ptr->sup_regs, tmp.regs.sup_regs, sizeof(tmp.regs.sup_regs) / 4);
  memory_copy32(spill_ptr->abt_regs, tmp.regs.abt_regs, sizeof(tmp.regs.abt_regs) / 4);
  memory_copy32(spill_ptr->und_regs, tmp.regs.und_regs, sizeof(tmp.regs.und_regs) / 4);
  set_supercard_mode(MAPPED_SDRAM, true, true);   // So we can read from the SD card

  if (FR_OK != f_read(fd, &tmp.iomap, sizeof(tmp.iomap), &rdbytes) || rdbytes != sizeof(tmp.iomap))
    return false;

  set_supercard_mode(MAPPED_SDRAM, true, false);   // Ensure we can write spill area.
  spill_ptr->dispcnt  = tmp.iomap.dispcnt;
  spill_ptr->dispstat = tmp.iomap.dispstat;
  spill_ptr->bldcnt   = tmp.iomap.bldcnt;
  spill_ptr->bldalpha = tmp.iomap.bldalpha;
  spill_ptr->soundcnt = tmp.iomap.soundcnt;
  for (unsigned i = 0; i < 4; i++) {
    spill_ptr->tm_cnt[i]  = tmp.iomap.tms[i].tm_cntl;
    spill_ptr->dma_cnt[i] = tmp.iomap.dma[i].ctrl;
    spill_ptr->bg_cnt[i]  = tmp.iomap.bg_cnt[i];
  }

  t_iomap *curr_ro_io = (t_iomap*)0x04000000;
  curr_ro_io->winin  = tmp.iomap.winin;            // LCD registers (the rest are write only!)
  curr_ro_io->winout = tmp.iomap.winout;
  curr_ro_io->sound1cnt   = tmp.iomap.sound1cnt;   // Sound registers
  curr_ro_io->sound1cnt_x = tmp.iomap.sound1cnt_x;
  curr_ro_io->sound2cnt_l = tmp.iomap.sound2cnt_l;
  curr_ro_io->sound3cnt   = tmp.iomap.sound3cnt;
  curr_ro_io->sound3cnt_x = tmp.iomap.sound3cnt_x;
  curr_ro_io->sound4cnt_l = tmp.iomap.sound4cnt_l;
  curr_ro_io->soundcnt_x  = tmp.iomap.soundcnt_x;
  curr_ro_io->keycnt  = tmp.iomap.keycnt;          // Input regs
  curr_ro_io->reg_ie  = tmp.iomap.reg_ie;          // IRQ regs
  curr_ro_io->master_ie  = tmp.iomap.master_ie;

  for (unsigned i = 0; i < 4; i++)                 // Timers
    curr_ro_io->tms[i].tm_cnth  = tmp.iomap.tms[i].tm_cnth;

  if (!read_rom_buffer(fd, spill_ptr->palette, sizeof(spill_ptr->palette), tmp.buf))
    return false;

  if (!read_rom_buffer(fd, spill_ptr->oam, sizeof(spill_ptr->oam), tmp.buf))
    return false;

  // Use aux function for OAM/VRAM since they don't take byte writes nicely.
  // VRAM, spilled, then actual data
  uint8_t *VRAM_BUF = (uint8_t*)0x06000000;
  const unsigned highsize = 96*1024 - sizeof(spill_ptr->low_vram);
  if (!read_rom_buffer(fd, spill_ptr->low_vram, sizeof(spill_ptr->low_vram), tmp.buf))
    return false;
  if (!read_rom_buffer(fd, &VRAM_BUF[sizeof(spill_ptr->low_vram)], highsize, tmp.buf))
    return false;

  // Same for IWRAM and EWRAM
  uint8_t *IWRAM_BUF = (uint8_t*)0x03000000;
  const unsigned highsize2 = 32*1024 - sizeof(spill_ptr->low_iwram);
  if (!read_rom_buffer(fd, spill_ptr->low_iwram, sizeof(spill_ptr->low_iwram), tmp.buf))
    return false;
  if (FR_OK != f_read(fd, &IWRAM_BUF[sizeof(spill_ptr->low_iwram)], highsize2, &rdbytes) || rdbytes != highsize2)
    return false;

  uint8_t *EWRAM_BUF = (uint8_t*)0x02000000;
  const unsigned highsize3 = 256*1024 - sizeof(spill_ptr->low_ewram);
  if (!read_rom_buffer(fd, spill_ptr->low_ewram, sizeof(spill_ptr->low_ewram), tmp.buf))
    return false;
  if (FR_OK != f_read(fd, &EWRAM_BUF[sizeof(spill_ptr->low_ewram)], highsize3, &rdbytes) || rdbytes != highsize3)
    return false;

  return true;
}

// ---- Rounded shapes (same look as the firmware menus) ----
// Pixels cut from the left and right of the rows of a corner (distance to the top/bottom edge: 0..3).
static const uint8_t round_inset[4] = { 3, 2, 1, 1 };

// Fills pixels [x0, x1) of a row. VRAM has no byte writes: odd ends are read-modify-write.
static void hspan(uint8_t *fb, unsigned y, unsigned x0, unsigned x1, uint8_t col) {
  volatile uint16_t *row = (volatile uint16_t*)&fb[y * SCREEN_WIDTH];
  if (x1 <= x0)
    return;
  if (x0 & 1) {
    row[x0 >> 1] = (row[x0 >> 1] & 0x00FF) | ((unsigned)col << 8);
    x0++;
  }
  if (x1 & 1) {
    x1--;
    row[x1 >> 1] = (row[x1 >> 1] & 0xFF00) | col;
  }
  for (; x0 < x1; x0 += 2)
    row[x0 >> 1] = dup8(col);
}

// Rounded box: 2 pixel outline, optional filling (-1: transparent). Right/bottom are exclusive.
static void round_box(uint8_t *fb, unsigned l, unsigned r, unsigned t, unsigned b, uint8_t outline, int fill) {
  const unsigned h = b - t;
  for (unsigned i = 0; i < h; i++) {
    const unsigned d = i < h - 1 - i ? i : h - 1 - i;
    const unsigned ins = d < 4 ? round_inset[d] : 0;
    const unsigned xa = l + ins, xb = r - ins;
    if (d < 2)
      hspan(fb, t + i, xa, xb, outline);
    else {
      hspan(fb, t + i, xa, xa + 2, outline);
      hspan(fb, t + i, xb - 2, xb, outline);
      if (fill >= 0)
        hspan(fb, t + i, xa + 2, xb - 2, fill);
    }
  }
}

void draw_text(const char *t, uint8_t *fb, unsigned x, unsigned y, unsigned color) {
  vtick();
  uint8_t *basept = (uint8_t*)&fb[y * SCREEN_WIDTH + x];
  draw_text_idx8_bus16(t, basept, SCREEN_WIDTH, color);
}

// Logo at the top left: the ink dragon and "longge." (src/res/logo.h), then a red line and the
// version under "longge.". The play time goes on the right of "longge.", above the line.
#define LOGO_X        4
#define LOGO_Y        2
#define LOGO_LINE_Y  15     // Red line (1 pixel)
#define LOGO_VER_Y   14     // Version text (top of the font cell, the glyphs start lower)
#define PLAYTIME_Y    0
static void clock_text(char *dst, unsigned size) {
  clock_begin();
  if (!clock_live) {
    npf_snprintf(dst, size, "--:--");
    return;
  }
  t_dec_date d;
  timestamp2date(clock_live + (vframes - clock_vf) / 60, &d);
  npf_snprintf(dst, size, "%02u:%02u", d.hour, d.min);
}
static void render_logo(uint8_t *fb) {
  spanimg_draw(logo_spans, fb, LOGO_X, LOGO_Y);
  char ver[48];
  npf_snprintf(ver, sizeof(ver), FW_VERSION_FMT, FW_VERSION_ARGS);
  const unsigned x = LOGO_X + LOGO_TEXT_X;
  draw_text(ver, fb, x, LOGO_VER_Y, LOGO_GREY);
  const unsigned w = MAX(font_width(ver), LOGO_W - LOGO_TEXT_X);
  for (unsigned i = 0; i < w; i++)
    spanimg_pixel(fb, x + i, LOGO_LINE_Y, LOGO_RED);
  // The clock (the NDS time the game started with, moved on), top right; "--:--" without one
  char tm[8];
  clock_text(tm, sizeof(tm));
  draw_text(tm, fb, SCREEN_WIDTH - 6 - font_width(tm), PLAYTIME_Y, HI_COLOR);
}

static void init_logo_palette(volatile uint16_t *pal) {
  for (unsigned i = 0; i < LOGO_PAL_N; i++)
    pal[i] = logo_pal[i];
}

static void draw_text_ovf(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw, unsigned color) {
  vtick();
  uint8_t *basept = (uint8_t*)&frame[y * SCREEN_WIDTH + x];
  unsigned twidth = font_width(t);
  if (twidth <= maxw)
    draw_text_idx8_bus16(t, basept, SCREEN_WIDTH, color);
  else {
    char tmpbuf[256];
    unsigned numchars = font_width_cap(t, maxw - THREEDOTS_WIDTH);
    memcpy(tmpbuf, t, numchars);
    memcpy(&tmpbuf[numchars], "...", 4);
    draw_text_idx8_bus16(tmpbuf, basept, SCREEN_WIDTH, color);
  }
}

static void draw_text_ovf_rotate(const char *t, volatile uint8_t *frame, unsigned x, unsigned y, unsigned maxw, unsigned color) {
  vtick();
  uint8_t *basept = (uint8_t*)&frame[y * SCREEN_WIDTH + x];
  unsigned twidth = font_width(t);
  if (twidth <= maxw)
    draw_text_idx8_bus16(t, basept, SCREEN_WIDTH, color);
  else {
    unsigned anim = franim > ANIM_INITIAL_WAIT ? (franim - ANIM_INITIAL_WAIT) >> 4 : 0;

    // Wrap around once the text end reaches the mid point aprox.
    char tmpbuf[540];
    strcpy(tmpbuf, t);
    strcat(tmpbuf, "      ");
    unsigned pixw = font_width(tmpbuf);
    if (anim > pixw)
      franim = ANIM_INITIAL_WAIT + ((anim - pixw) << 4);
    strcat(tmpbuf, t);

    draw_text_idx8_bus16_range(tmpbuf, basept, anim, maxw, SCREEN_WIDTH, color);
  }
}

void draw_text_center(const char *t, uint8_t *fb, unsigned x, unsigned y, unsigned color) {
  vtick();
  unsigned tw = font_width(t);
  unsigned cx = x - tw / 2;
  uint8_t *basept = (uint8_t*)&fb[y * SCREEN_WIDTH + cx];
  draw_text_idx8_bus16(t, basept, SCREEN_WIDTH, color);
}

void draw_popup(uint8_t *fb) {
  unsigned topy = popup.callback ? SCREEN_HEIGHT / 2 - 24 : SCREEN_HEIGHT / 2 - 16;
  unsigned boty = popup.callback ? SCREEN_HEIGHT / 2 + 24 : SCREEN_HEIGHT / 2 + 16;

  round_box(fb, 8, SCREEN_WIDTH - 8, topy, boty, HI_COLOR, FG_COLOR);

  draw_text_center(popup.msg, fb, SCREEN_WIDTH/2, topy + 8, HI_COLOR);
  if (popup.callback) {
    draw_text_center(msgs[ingame_menu_lang][IMENU_QC1_YES], fb, SCREEN_WIDTH/3,   topy + 24, HI_COLOR);
    draw_text_center(msgs[ingame_menu_lang][IMENU_QC0_NO],  fb, SCREEN_WIDTH*2/3, topy + 24, HI_COLOR);
    unsigned cx = SCREEN_WIDTH / 3 * (2 - popup.opt) - font_width(msgs[ingame_menu_lang][IMENU_QC0_NO + popup.opt]) / 2;
    draw_text("⯈", fb, cx - 10, topy + 24, HI_COLOR);
  }
  selbarpos = NOSELBAR;   // Disable bar to ensure we do not overdraw
}

#define MAIN_Y0     28          // Main menu: first row and row pitch (9 entries)
#define MAIN_DY     14
#define MAIN_N       9

static unsigned game_mode;      // The game's video mode (DISPCNT), read when the menu opens
static bool shot_possible(void);

void draw_main_menu(uint8_t *fb, unsigned framen) {
  bool havess = num_mem_savestates || num_dsk_savestates;
  // (no "resume game" entry: B goes back to the game)
  static const uint8_t lbls[MAIN_N] = { IMENU_MAIN6_GUIDE, IMENU_MAIN8_IMAGES, IMENU_MAIN9_SHOT, IMENU_MAIN1_RESET,
                                        IMENU_MAIN2_FLUSH_SAVE, IMENU_MAIN3_SSTATE, IMENU_MAIN4_RTC, IMENU_MAIN5_CHEATS,
                                        IMENU_MAIN7_SLEEP };
  static const uint8_t dscs[MAIN_N] = { IMENU_DSC_GUIDE, IMENU_DSC_IMAGES, IMENU_DSC_SHOT, IMENU_DSC_RESET,
                                        IMENU_DSC_SAVE, IMENU_DSC_SSTATE, IMENU_DSC_RTC, IMENU_DSC_CHEATS,
                                        IMENU_DSC_SLEEP };
  const bool avail[MAIN_N] = { guide_file[0], guide_file[0], shot_possible(), true, savefile_pattern[0], havess,
                               has_rtc_support, cheat_base_addr, true };
  for (unsigned i = 0; i < MAIN_N; i++) {
    draw_text(msgs[ingame_menu_lang][lbls[i]], fb, 24, MAIN_Y0 + MAIN_DY*i, avail[i] ? HI_COLOR : SH_COLOR);
    // A short description of each entry, dimmed, on the right
    const char *d = msgs[ingame_menu_lang][dscs[i]];
    const int room = BAR_X1 - 8 - (24 + font_width(msgs[ingame_menu_lang][lbls[i]]) + 10);
    const int w = MIN((int)font_width(d), room);
    if (w > 0)
      draw_text_ovf(d, fb, BAR_X1 - 8 - w, MAIN_Y0 + MAIN_DY*i, w, SH_COLOR);
  }

  // Play time, on the right of "longge." (above the logo line)
  if (play_secs) {
    char tmp[32];
    npf_snprintf(tmp, sizeof(tmp), msgs[ingame_menu_lang][IMENU_PLAYTIME], play_secs / 3600, (play_secs / 60) % 60);
    draw_text(tmp, fb, SCREEN_WIDTH - 6 - font_width("00:00") - 10 - font_width(tmp), PLAYTIME_Y, HI_COLOR);
  }

  selbarpos = MAIN_Y0 + MAIN_DY*copt;
}

void draw_reset_menu(uint8_t *fb, unsigned framen) {
  for (unsigned i = 0; i <= IMENU_RST2_DEVSKIP - IMENU_RST0_GAME; i++)
    draw_text(msgs[ingame_menu_lang][IMENU_RST0_GAME + i],  fb, 24, 36 + 19*i, HI_COLOR);
  draw_text(msgs[ingame_menu_lang][IMENU_GOBACK], fb, 24, 93, HI_COLOR);

  selbarpos = 36 + 19*copt;
}

void draw_save_menu(uint8_t *fb, unsigned framen) {
  for (unsigned i = 0; i <= IMENU_SAVE2_RST - IMENU_SAVE0_OW; i++)
    draw_text(msgs[ingame_menu_lang][i + IMENU_SAVE0_OW],  fb, 24, 36 + 19*i, HI_COLOR);
  draw_text(msgs[ingame_menu_lang][IMENU_GOBACK], fb, 24, 93, HI_COLOR);

  selbarpos = 36 + 19*copt;
}

void draw_rtc_menu(uint8_t *fb, unsigned framen) {
  char thour[3] = {'0' + rtc_date.hour/10, '0' + rtc_date.hour%10, 0};
  char tmins[3] = {'0' + rtc_date.min /10, '0' + rtc_date.min%10, 0};
  char tdays[3] = {'0' + rtc_date.day /10, '0' + rtc_date.day%10, 0};
  char tmont[3] = {'0' + rtc_date.month/10, '0' + rtc_date.month%10, 0};
  char tyear[5] = {'2', '0', '0' + rtc_date.year/10, '0' + rtc_date.year%10, 0};

  draw_text(tyear, fb,  54, 56, HI_COLOR);
  draw_text("-",   fb,  86, 56, HI_COLOR);
  draw_text(tmont, fb,  95, 56, HI_COLOR);
  draw_text("-",   fb, 111, 56, HI_COLOR);
  draw_text(tdays, fb, 120, 56, HI_COLOR);
  draw_text(thour, fb, 148, 56, HI_COLOR);
  draw_text(":",   fb, 165, 56, HI_COLOR);
  draw_text(tmins, fb, 170, 56, HI_COLOR);

  if (copt < 5) {
    const uint8_t cox[] = {
      68, 103, 127, 156, 178
    };
    draw_text_center("⯅", fb, cox[copt], 40, HI_COLOR);
    draw_text_center("⯆", fb, cox[copt], 70, HI_COLOR);
  } else if (copt == 5) {
    draw_text_center("⯅", fb, SCREEN_WIDTH/2, 77, HI_COLOR);
    draw_text_center("⯆", fb, SCREEN_WIDTH/2, 107, HI_COLOR);
  } else
    selbarpos = 130;

  char tmp[64];
  npf_snprintf(tmp, sizeof(tmp), "%s: %s",
    msgs[ingame_menu_lang][IMENU_RTCSPD],
    msgs[ingame_menu_lang][rtc_speed ? (IMENU_SPD0 + rtc_speed - 1) : IMENU_FRZRTC]);
  draw_text_center(tmp, fb, SCREEN_WIDTH/2, 92, HI_COLOR);

  draw_text_center(msgs[ingame_menu_lang][IMENU_UPDAT_RTC], fb, SCREEN_WIDTH/2, 130, HI_COLOR);
}

static unsigned cheat_rows() {
  return (SCREEN_HEIGHT - LIST_TOP) / row_h;
}

void draw_cheats_menu(uint8_t *fb, unsigned framen) {
  const unsigned num_cheats = *(uint32_t*)cheat_base_addr;
  const unsigned rows = cheat_rows();
  // Keep the selection around the middle of the list
  unsigned soff = 0;
  if (num_cheats > rows) {
    soff = copt > rows / 2 ? copt - rows / 2 : 0;
    if (soff > num_cheats - rows)
      soff = num_cheats - rows;
  }

  const unsigned ty0 = LIST_TOP - bar_dy;
  const int rh16 = row_h * 16;
  glide_step(&cscr16, soff * rh16);
  glide_step(&csel16, copt * rh16);
  const unsigned base = cscr16 / rh16, frac = (cscr16 % rh16) / 16;
  const int clip0 = ty0, clip1 = SCREEN_HEIGHT;
  unsigned off = 4;
  for (unsigned i = 0; i < num_cheats && i <= base + rows; i++) {
    t_cheathdr *e = (t_cheathdr*)(((uint8_t*)cheat_base_addr) + off);
    off += sizeof(t_cheathdr) + e->slen * 4 + e->codelen * 8;

    if (i >= base) {
      const int y = ty0 + row_h * (i - base) - frac;
      // Rows partly out of the list are cut (glyph rows outside of it are not drawn)
      uint16_t m = 0;
      for (int j = 0; j < 16; j++)
        if (y + j >= clip0 && y + j < clip1)
          m |= 1U << j;
      font_row_mask = m;
      draw_text(e->enabled ? "☑" : "☐", fb, 9, y, HI_COLOR);
      if (copt == i)
        draw_text_ovf_rotate((char*)e->data, fb, 24, y, BAR_X1 - 4 - 24, HI_COLOR);
      else
        draw_text_ovf((char*)e->data, fb, 24, y, BAR_X1 - 4 - 24, HI_COLOR);
    }
  }
  font_row_mask = 0xFFFF;

  // Scroll bar on the right
  if (num_cheats > rows) {
    const unsigned track = rows * row_h - 2;
    const unsigned th = MAX(track * rows / num_cheats, 6);
    const unsigned pos = (track - th) * soff / (num_cheats - rows);
    for (unsigned i = 0; i < track; i++)
      *(volatile uint16_t*)&fb[236 + (LIST_TOP + i) * SCREEN_WIDTH] =
        dup8((i >= pos && i < pos + th) ? HI_COLOR : FG_COLOR);
  }

  selbarpos = ty0 + (csel16 - cscr16) / 16;
  selbar_direct = true;
}

// Walks over the active cheats, produces a cheat table and updates
// the IRQ hook accordingly.
bool update_cheat_table() {
  unsigned num_cheats = *(uint32_t*)cheat_base_addr;
  unsigned off = 4, numenabled = 0;
  uint32_t *tptr = get_cheat_table();

  for (unsigned i = 0; i < num_cheats && numenabled < 63; i++) {
    t_cheathdr *e = (t_cheathdr*)(((uint8_t*)cheat_base_addr) + off);
    off += sizeof(t_cheathdr) + e->slen * 4 + e->codelen * 8;
    if (e->enabled) {
      *tptr++ = (uintptr_t)&e->data[e->slen * 4];
      numenabled++;
    }
  }
  *tptr = 0;    // End of list marker

  return numenabled > 0;
}

static void draw_icon(uint8_t *fb, unsigned iconn, unsigned x, unsigned y) {
  for (unsigned i = 0 ; i < 16; i++)
    memory_copy16((uint16_t*)&fb[x + (y + i) * SCREEN_WIDTH], (uint16_t*)&menu_icons[iconn][i][0], 8);
}

static bool ss_has(unsigned sl) {
  return sl ? num_dsk_savestates > 0 : num_mem_savestates > 0;
}

static bool ss_saved(unsigned sl) {
  return ss_info[sl][sl ? ss_ver[sl] : 0] >= 2;
}

#define SS_BOX_Y    46          // Save states: the row of slots, the line under it, the options
#define SS_INFO_Y   74
#define SS_OPT_Y    92
#define SS_OPT_DY   16

void draw_states_menu(uint8_t *fb, unsigned framen) {
  char tmp[64];
  const unsigned sl = ss_slot, v = sl ? ss_ver[sl] : 0;

  // The slot's name (and which copy), the row of slots
  if (sl) {
    char vs[24];
    if (v)
      npf_snprintf(vs, sizeof(vs), msgs[ingame_menu_lang][IMENU_SS_BACKUP], v);
    npf_snprintf(tmp, sizeof(tmp), msgs[ingame_menu_lang][IMENU_SS_SD], sl,
                 v ? vs : msgs[ingame_menu_lang][IMENU_SS_LATEST]);
  }
  draw_text_center(sl ? tmp : msgs[ingame_menu_lang][IMENU_SS_QUICK], fb, SCREEN_WIDTH / 2, 28, HI_COLOR);
  for (unsigned i = 0; i < SS_SLOTS; i++) {
    if (!ss_has(i))
      continue;
    const unsigned x = 13 + i * 36;
    round_box(fb, x, x + 33, SS_BOX_Y, SS_BOX_Y + 22, i == sl ? HI_COLOR : FG_COLOR, -1);
    const bool full = ss_info[i][0] >= 2;
    draw_icon(fb, i ? (full ? DISK_ICON : DISK_ICON_DISABLED) : (full ? MEM_ICON : MEM_ICON_DISABLED), x + 4, SS_BOX_Y + 3);
    if (i) {
      npf_snprintf(tmp, sizeof(tmp), "%u", i);
      draw_text(tmp, fb, x + 23, SS_BOX_Y + 4, i == sl ? HI_COLOR : FG_COLOR);
    }
  }

  // Empty / saved (play time), or what a second A does
  const int32_t inf = ss_info[sl][v];
  const char *info = msgs[ingame_menu_lang][ss_arm == 1 ? IMENU_SS_AGAIN_OW : ss_arm == 2 ? IMENU_SS_AGAIN_DEL :
                                            inf >= 2 ? IMENU_SS_SAVED : IMENU_SS_EMPTY];
  if (!ss_arm && inf >= 3 + 60) {
    npf_snprintf(tmp, sizeof(tmp), msgs[ingame_menu_lang][IMENU_PLAYTIME], (inf - 3) / 3600, ((inf - 3) / 60) % 60);
    info = tmp;
  }
  draw_text_center(info, fb, SCREEN_WIDTH / 2, SS_INFO_Y, ss_arm ? HI_COLOR : FG_COLOR);

  const bool av[4] = { true, ss_saved(sl), ss_saved(sl), ss_undo };
  static const uint8_t lbl[4] = { IMENU_SS_SAVE, IMENU_SS_LOAD, IMENU_SS_DEL, IMENU_SS_UNDO };
  for (unsigned i = 0; i < 4; i++)
    draw_text(msgs[ingame_menu_lang][lbl[i]], fb, 24, SS_OPT_Y + SS_OPT_DY * i, av[i] ? HI_COLOR : SH_COLOR);
  if (sl)
    draw_text(msgs[ingame_menu_lang][IMENU_SS_VERHINT], fb,
              BAR_X1 - 8 - font_width(msgs[ingame_menu_lang][IMENU_SS_VERHINT]), SS_OPT_Y + SS_OPT_DY * 3, SH_COLOR);

  if (ss_busy) {
    ss_shown = true;
    round_box(fb, 40, SCREEN_WIDTH - 40, SCREEN_HEIGHT / 2 - 14, SCREEN_HEIGHT / 2 + 14, HI_COLOR, FG_COLOR);
    draw_text_center(msgs[ingame_menu_lang][ss_busy == SS_OP_SAVE ? IMENU_SS_SAVING : IMENU_SS_LOADING],
                     fb, SCREEN_WIDTH / 2, SCREEN_HEIGHT / 2 - 6, HI_COLOR);
    selbarpos = NOSELBAR;
  } else
    selbarpos = SS_OPT_Y + SS_OPT_DY * copt;
}

enum { MenuMain = 0, MenuReset = 1, MenuSave = 2, MenuSState = 3, MenuRTC = 4, MenuCheats = 5, MenuGuide = 6, MenuImage = 7 };
typedef void(*menu_draw_fn)(uint8_t *fb, unsigned framen);
typedef void(*menu_key_fn)(uint16_t keyp);
typedef bool(*menu_action_fn)();
typedef unsigned (*menu_getoptcnt_fn)();

bool action_resume_game() {
  return true;
}

bool action_reset_game() {
  reset_game();
  return false;
}
// The firmware starts again with no clock of its own: leave it the one of the game, in the SDRAM
// (see t_lg_clock). Only below the in-game menu's payload.
static void leave_clock(void) {
  clock_begin();
  if (!clock_live)
    return;
  const uint32_t ts = clock_live + (vframes - clock_vf) / 60;
  set_supercard_mode(MAPPED_SDRAM, true, false);
  volatile t_lg_clock *c = (volatile t_lg_clock*)LGT_ADDR;
  c->ts = ts;
  c->check = ts ^ LGT_MAGIC ^ 0xA5A5A5A5u;
  c->magic = LGT_MAGIC;
}

static void reset_fw_clock(void) {
  leave_clock();
  reset_fw();
}

bool action_reset_fw() {
  reset_fw_clock();
  return false;
}
bool action_reset_fw_nosave() {
  // Skip saving on reboot!
  if (program_sram_dump(NULL, 0))
    reset_fw_clock();    // Go ahead and reboot to flash.

  popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEC];
  return false;
}

bool action_save_menu() {
  // If no file saving pattern has been filled it, saving is disabled
  if (!savefile_pattern[0])
    return false;

  submenu = MenuSave;
  copt = 0;
  return false;
}

// The file of an SD slot's copy (v: 0 the latest, 1..3 older ones, SS_TMP while writing)
static void ss_path(char *fn, unsigned sl, unsigned v) {
  static const char *const sfx[] = { "", ".bak1", ".bak2", ".bak3", ".tmp" };
  npf_snprintf(fn, 256, "%s.%u.state%s", savestate_pattern, sl, sfx[v]);
}

// Reads whether an SD slot's copy is there, and its play time (the card is mapped)
static void ss_read(unsigned sl, unsigned v) {
  char fn[256];
  FIL fd;
  ss_path(fn, sl, v);
  int32_t r = 1;
  if (FR_OK == f_open(&fd, fn, FA_READ)) {
    t_savestate_header h;
    UINT rd;
    r = (FR_OK == f_read(&fd, &h, sizeof(h), &rd) && rd == sizeof(h)) ? ss_hinfo(&h) : 2;
    f_close(&fd);
  }
  ss_info[sl][v] = r;
}

bool action_sstate_menu() {
  if (num_mem_savestates || num_dsk_savestates) {
    if (num_dsk_savestates)
      for (unsigned i = 1; i < SS_SLOTS; i++) {
        ss_read(i, 0);
        if (ss_ver[i])
          ss_read(i, ss_ver[i]);
      }
    ss_slot = (ss_last >= 0 && ss_has(ss_last)) ? ss_last : num_mem_savestates ? 0 : 1;
    ss_arm = 0;
    submenu = MenuSState;
    copt = 0;
  }
  return false;
}

bool action_reset_menu() {
  submenu = MenuReset;
  copt = 0;
  return false;
}

bool action_cheats_menu() {
  if (cheat_base_addr) {
    submenu = MenuCheats;
    copt = 0;
  }
  return false;
}

bool action_rtc_menu() {
  if (has_rtc_support) {
    submenu = MenuRTC;
    copt = 0;
  }
  return false;
}

void create_paths(const char *fn) {
  char dirp[256];
  file_dirname(fn, dirp);
  f_mkdir(dirp);
}

bool action_save_overw() {
  // Just overwrites the .sav file with our data. We use a tmp file for safety though.

  create_paths(savefile_pattern);     // Just in case it doesn't exist.
  if (write_save_sram_safe_overwrite(savefile_pattern))
    popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEC];
  else
    popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEERR];
  submenu = MenuMain;
  return false;
}

bool action_save_backup() {
  create_paths(savefile_pattern);     // Just in case it doesn't exist.

  // Write save generating a backup, honoring the backup_count.
  unsigned bc = MAX(savefile_backups, 1);
  if (write_save_sram_rotate(savefile_pattern, bc))
    popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEC];
  else
    popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEERR];

  return false;
}

bool action_save_reset() {
  submenu = MenuMain;

  // Update the sav file before
  create_paths(savefile_pattern);     // Just in case it doesn't exist.
  if (!write_save_sram_safe_overwrite(savefile_pattern))
    popup.msg = msgs[ingame_menu_lang][IMENU_MSG_SAVEERR];
  else {
    // Do not write any file on reboot (it's done already!)
    program_sram_dump(NULL, 0);
    // Go ahead and reboot to flash.
    reset_fw_clock();
  }
  return false;
}

bool cheat_active_action() {
  // We access the ROM-mapped data, need full access to the ROM.
  set_supercard_mode(MAPPED_SDRAM, true, false);

  unsigned off = 4;
  for (unsigned i = 0; i < copt; i++) {
    t_cheathdr *e = (t_cheathdr*)(((uint8_t*)cheat_base_addr) + off);
    off += sizeof(t_cheathdr) + e->slen * 4 + e->codelen * 8;
  }

  t_cheathdr *e = (t_cheathdr*)(((uint8_t*)cheat_base_addr) + off);
  e->enabled ^= 1;

  return false;
}

bool action_menu_back() {
  submenu = MenuMain;
  copt = 0;
  return false;
}

// Writes the game to an SD slot: to a new file first, then the older copies move up one place
// (the oldest goes) and the new file takes the slot.
static bool ss_write(unsigned sl) {
  char fn[256], fn2[256];
  ss_path(fn, sl, SS_TMP);
  create_paths(fn);
  FIL fd;
  bool ok = FR_OK == f_open(&fd, fn, FA_WRITE | FA_CREATE_ALWAYS);
  if (ok) {
    ok = writefd_mem_snapshot(&fd);
    ok = (FR_OK == f_close(&fd)) && ok;
  }
  if (!ok) {
    f_unlink(fn);
    return false;
  }
  for (int v = SS_VERS - 1; v >= 0; v--) {
    ss_path(fn, sl, v);
    if (v == SS_VERS - 1)
      f_unlink(fn);
    else {
      ss_path(fn2, sl, v + 1);
      f_rename(fn, fn2);
    }
    ss_info[sl][v] = v ? ss_info[sl][v - 1] : 0;
  }
  ss_path(fn2, sl, SS_TMP);
  ss_path(fn, sl, 0);
  ok = FR_OK == f_rename(fn2, fn);
  ss_read(sl, 0);
  ss_ver[sl] = 0;
  return ok;
}

// The work of A that takes a moment: done once the frame that says so is on screen (the card is mapped)
static void ss_run(void) {
  const unsigned sl = ss_slot, op = ss_busy;
  ss_busy = 0;
  if (op != SS_OP_UNDO)
    ss_last = sl;
  bool ok;
  if (op == SS_OP_SAVE) {
    if (sl) {
      ok = ss_write(sl);
      popup.msg = msgs[ingame_menu_lang][ok ? IMENU_WSTAF_OK : IMENU_WSTAF_ERR];
    } else {
      set_supercard_mode(MAPPED_SDRAM, true, false);
      take_mem_snapshot(get_memslot_addr(0));
      ss_info[0][0] = ss_hinfo(&((t_savestate_snapshot*)get_memslot_addr(0))->header);
      set_supercard_mode(MAPPED_SDRAM, true, true);
      popup.msg = msgs[ingame_menu_lang][IMENU_WSTAF_OK];
    }
    return;
  }
  // A load (or undoing one). The game as it is goes to the undo copy first.
  set_supercard_mode(MAPPED_SDRAM, true, false);
  if (op == SS_OP_UNDO)
    ok = load_mem_snapshot(get_memslot_addr(SS_UNDO_SLOT));
  else {
    if (num_mem_savestates > SS_UNDO_SLOT) {
      take_mem_snapshot(get_memslot_addr(SS_UNDO_SLOT));
      ss_undo = true;
    }
    if (!sl)
      ok = load_mem_snapshot(get_memslot_addr(0));
    else {
      set_supercard_mode(MAPPED_SDRAM, true, true);
      char fn[256];
      FIL fd;
      ss_path(fn, sl, ss_ver[sl]);
      ok = FR_OK == f_open(&fd, fn, FA_READ);
      if (ok) {
        ok = readfd_mem_snapshot(&fd);
        f_close(&fd);
      }
    }
  }
  set_supercard_mode(MAPPED_SDRAM, true, true);
  popup.msg = msgs[ingame_menu_lang][!ok ? IMENU_PLD_ERR : op == SS_OP_UNDO ? IMENU_SS_UNDONE : IMENU_QLD_OK];
}

// A: save (a second A to overwrite), load, delete (a second A), undo the last load
bool state_save() {
  if (ss_info[ss_slot][0] >= 2 && ss_arm != 1)
    ss_arm = 1;
  else {
    ss_arm = 0;
    ss_busy = SS_OP_SAVE;
  }
  return false;
}

bool state_load() {
  if (ss_saved(ss_slot))
    ss_busy = SS_OP_LOAD;
  return false;
}

bool state_delete() {
  const unsigned sl = ss_slot;
  if (!ss_saved(sl))
    return false;
  if (ss_arm != 2) {
    ss_arm = 2;
    return false;
  }
  ss_arm = 0;
  if (sl) {
    char fn[256];
    ss_path(fn, sl, ss_ver[sl]);
    f_unlink(fn);
  }
  ss_info[sl][sl ? ss_ver[sl] : 0] = 1;
  return false;
}

bool state_undo() {
  if (ss_undo)
    ss_busy = SS_OP_UNDO;
  return false;
}

// Left/Right: another slot. R/L: an older/newer copy of the SD slot. Any other key forgets a
// first A.
void sstkey(uint16_t keyp) {
  if (keyp & ~KEY_BUTTA)
    ss_arm = 0;
  int sl = ss_slot;
  if (keyp & (KEY_BUTTLEFT | KEY_BUTTRIGHT)) {
    do
      sl = (sl + ((keyp & KEY_BUTTLEFT) ? SS_SLOTS - 1 : 1)) % SS_SLOTS;
    while (!ss_has(sl));
    ss_slot = sl;
  }
  if (sl && (keyp & (KEY_BUTTL | KEY_BUTTR)))
    ss_ver[sl] = (ss_ver[sl] + ((keyp & KEY_BUTTR) ? 1 : SS_VERS - 1)) % SS_VERS;
  if (!ss_info[sl][ss_ver[sl]] && sl) {
    set_supercard_mode(MAPPED_SDRAM, true, true);
    ss_read(sl, ss_ver[sl]);
    set_supercard_mode(MAPPED_SDRAM, true, false);
  }
}

void rtckey(uint16_t keyp) {
  if (copt < 5) {
    uint8_t *rval = (uint8_t*)&rtc_date;
    if (keyp & KEY_BUTTUP)
      rval[copt]++;
    if (keyp & KEY_BUTTDOWN)
      rval[copt]--;

    fixdate(&rtc_date);
  } else if (copt == 5) {
    rtc_speed = ((keyp & KEY_BUTTUP)   ? (rtc_speed + 1) :
                 (keyp & KEY_BUTTDOWN) ? (rtc_speed + MAX_SPEED_OPTS - 1) :
                                          rtc_speed) % MAX_SPEED_OPTS;
  }
}

bool action_write_rtc() {
  // Write to the emulated RTC register
  set_undef_lrsp(date2timestamp(&rtc_date), rtc_speed);

  submenu = MenuMain;
  copt = 0;

  popup.msg = msgs[ingame_menu_lang][IMENU_MSG_RTCWR];

  return false;
}


// ---- Text guide -----------------------------------------------------------------------------------
// The .txt next to the ROM (UTF-8 only: the firmware menu converts other encodings). It is read
// from the SD card a window at a time; the lines on screen are laid out when the position changes
// (the menu redraws every frame, the layout reads the card).
#define GUIDE_X      6
#define GUIDE_W      (SCREEN_WIDTH - 12)
#define GUIDE_ROWS   12
#define GUIDE_TOP    18          // Top of the first line (the file name line is above, no logo)

static unsigned guide_rows(void) {
  return (SCREEN_HEIGHT - GUIDE_TOP) / row_h;
}

// (the buffers live in EWRAM, IWRAM is tiny)
#define EWRAM_BUF   __attribute__((section(".ewram")))
static FIL guide_fd EWRAM_BUF;
// Window of the file (in the box strip of the image guide: the two are never open at once)
#define IMG_OVW      72
#define IMG_OVH      16
static uint8_t img_strip[IMG_OVH][IMG_OVW] EWRAM_BUF __attribute__((aligned(4)));
#define GUIDE_WIN    1024
#define guide_win    ((uint8_t*)img_strip)
_Static_assert(sizeof(img_strip) >= GUIDE_WIN, "The guide window does not fit");
static unsigned guide_woff, guide_wlen;
static unsigned guide_start, guide_top, guide_next;
static unsigned guide_lstart[GUIDE_ROWS] EWRAM_BUF;          // Start of each line on screen
// (the lines live in the name list of the image guide: the two are never open at once, and both
// are filled again when opened)
#define IMG_MAXN     64
#define IMG_NAMELEN  32
static char img_names[IMG_MAXN][IMG_NAMELEN] EWRAM_BUF;
#define guide_lines  ((char (*)[TXT_LINE_MAX])img_names)
#define GUIDE_LSIZE  (GUIDE_ROWS * TXT_LINE_MAX)
_Static_assert(GUIDE_LSIZE <= sizeof(img_names), "The guide lines do not fit");
// Moves glide: the lines on screen before the last move are kept, the new ones are drawn guide_off
// pixels below their place (above if negative) and the offset goes to 0. The old lines are drawn
// guide_oldk rows above the new ones (below if negative), only where no new line is.
// (the old lines live in the row buffer of the image guide: the two are never open at once)
#define IMG_ROW_MAX  2048
static uint8_t img_row[IMG_ROW_MAX] EWRAM_BUF __attribute__((aligned(4)));
#define guide_old ((char (*)[TXT_LINE_MAX])img_row)
_Static_assert(GUIDE_LSIZE <= IMG_ROW_MAX, "The old guide lines do not fit");
static int guide_off, guide_oldk;
// The frame buffers keep the guide between frames: each one has the text at some offset (it is
// moved to the new one by copying the other buffer, only the rows coming into view are drawn),
// and the percentage of its top line. GUIDE_NONE: to be drawn whole.
#define GUIDE_NONE   0x40000000
static int guide_fbo[2] = { GUIDE_NONE, GUIDE_NONE };
static unsigned guide_fbp[2];

// The SD card interface is only mapped while the file is read: it takes the high 16MB of the
// ROM address space, where the font may live (it follows the game ROM), and measuring or drawing
// text with it mapped reads garbage.
static int guide_getb(unsigned off) {
  if (off - guide_woff >= guide_wlen) {
    // Reload the window around off (more before it when going backwards)
    const unsigned back = off < guide_woff ? GUIDE_WIN - 128 : 128;
    const unsigned base = off > back ? off - back : 0;
    UINT rd = 0;
    set_supercard_mode(MAPPED_SDRAM, true, true);
    if (FR_OK != f_lseek(&guide_fd, base) || FR_OK != f_read(&guide_fd, guide_win, GUIDE_WIN, &rd))
      rd = 0;
    set_supercard_mode(MAPPED_SDRAM, true, false);
    guide_woff = base;
    guide_wlen = rd;
    if (off - guide_woff >= guide_wlen)
      return '\n';
  }
  return guide_win[off - guide_woff];
}
static t_txtsrc guide_src = { guide_getb, 0 };

// Lays out the lines on screen (with the SD interface unmapped, guide_getb maps it to read).
static void guide_layout(void) {
  set_supercard_mode(MAPPED_SDRAM, true, false);
  unsigned p = guide_top;
  for (unsigned i = 0; i < GUIDE_ROWS; i++) {
    guide_lstart[i] = p;
    if (p < guide_src.len && i < guide_rows())
      p = txt_line(&guide_src, p, GUIDE_W, guide_lines[i]);
    else
      guide_lines[i][0] = 0;
  }
  guide_next = p;
}

// The position is also saved a few seconds after the last move (the console may be switched off
// with the guide open)
static unsigned guide_saved, guide_moved;

static char guide_txt[256] EWRAM_BUF;                        // The .txt in use
static bool guide_open(void);

bool action_guide_menu() {
  if (!guide_file[0])
    return false;
  if (!guide_open()) {
    popup.msg = msgs[ingame_menu_lang][IMENU_TXT_NONE];
    return false;
  }
  UINT rd = 0;
  if (FR_OK != f_read(&guide_fd, guide_win, GUIDE_WIN, &rd))
    rd = 0;
  // UTF-16 (BOM) or GBK: the firmware menu converts it
  if ((rd >= 2 && ((guide_win[0] == 0xFF && guide_win[1] == 0xFE) || (guide_win[0] == 0xFE && guide_win[1] == 0xFF))) ||
      !txt_is_utf8(guide_win, rd)) {
    f_close(&guide_fd);
    popup.msg = msgs[ingame_menu_lang][IMENU_TXT_NOTUTF8];
    return false;
  }
  guide_woff = 0;
  guide_wlen = rd;
  guide_src.len = f_size(&guide_fd);
  guide_start = (rd >= 3 && guide_win[0] == 0xEF && guide_win[1] == 0xBB && guide_win[2] == 0xBF) ? 3 : 0;

  // Back where it was left (the firmware menu reader shares the positions)
  unsigned pos = txt_pos_load(guide_txt);
  if (pos < guide_start || pos >= guide_src.len)
    pos = guide_start;
  while (pos > guide_start && (guide_getb(pos) & 0xC0) == 0x80)
    pos--;
  guide_top = pos;
  guide_saved = pos;

  submenu = MenuGuide;
  copt = 0;
  guide_layout();
  guide_off = 0;
  guide_fbo[0] = guide_fbo[1] = GUIDE_NONE;
  return false;
}

static void guide_close(void) {
  set_supercard_mode(MAPPED_SDRAM, true, true);
  txt_pos_save(guide_txt, guide_top);
  guide_saved = guide_top;
  f_close(&guide_fd);
  set_supercard_mode(MAPPED_SDRAM, true, false);
}

static unsigned guide_prev(unsigned off) {
  const unsigned p = txt_prev_line(&guide_src, off, GUIDE_W);
  return p < guide_start ? guide_start : p;
}

// Up/down one line, left/right one page, L/R a tenth of the text.
void guidekey(uint16_t keyp) {
  const unsigned old = guide_top, rows = guide_rows();
  if (!(keyp & (DIR_KEYS | KEY_BUTTL | KEY_BUTTR))) {
    // (called every frame)
    if (guide_top != guide_saved && vframes - guide_moved >= 180) {
      set_supercard_mode(MAPPED_SDRAM, true, true);
      txt_pos_save(guide_txt, guide_top);
      set_supercard_mode(MAPPED_SDRAM, true, false);
      guide_saved = guide_top;
    }
    return;
  }
  guide_moved = vframes;
  set_supercard_mode(MAPPED_SDRAM, true, false);
  int k = 0;                       // Rows the text moves up (down if negative)
  if (keyp & KEY_BUTTDOWN) {
    if (guide_next < guide_src.len && rows > 1)
      guide_top = guide_lstart[1];
    k = 1;
  }
  else if (keyp & KEY_BUTTUP) {
    if (guide_top > guide_start)
      guide_top = guide_prev(guide_top);
    k = -1;
  }
  else if (keyp & KEY_BUTTRIGHT) {
    if (guide_next < guide_src.len)
      guide_top = guide_next;
    k = rows;
  }
  else if (keyp & KEY_BUTTLEFT) {
    for (unsigned i = 0; i < rows && guide_top > guide_start; i++, k--)
      guide_top = guide_prev(guide_top);
  }
  else if (keyp & (KEY_BUTTL | KEY_BUTTR)) {
    const unsigned len = guide_src.len, step = MAX(1U, (len - guide_start) / 10);
    unsigned t = (keyp & KEY_BUTTL) ? (guide_top > guide_start + step ? guide_top - step : guide_start)
                                    : MIN(guide_top + step, len ? len - 1 : 0);
    t = txt_para_start(&guide_src, t, 4096);
    guide_top = MAX(guide_start, t);
    k = (keyp & KEY_BUTTL) ? -(int)rows : (int)rows;    // (another part of the text: a page away)
  }
  if (guide_top != old) {
    // (the offsets are counted from the new lines: what is on screen stays where it is, and a
    // move while the previous one glides goes on from there)
    memcpy(guide_old, guide_lines, GUIDE_LSIZE);
    guide_layout();
    guide_oldk = k;
    const int d = k * (int)row_h;
    if (keyp & (KEY_BUTTL | KEY_BUTTR)) {
      // Another part of the text: what is on screen is not next to it, the glide starts with the
      // old lines in place (the frame buffers do not have them all, they are drawn again)
      guide_off = (menu_anim_speed & IGM_NO_ANIM) ? 0 : d;
      guide_fbo[0] = guide_fbo[1] = GUIDE_NONE;
    } else {
      guide_off = (menu_anim_speed & IGM_NO_ANIM) ? 0 : guide_off + d;
      for (unsigned i = 0; i < 2; i++)
        if (guide_fbo[i] != GUIDE_NONE)
          guide_fbo[i] += d;
    }
  }
}

// One line of the guide at y, only its glyph rows in [clip0, clip1) and in its own row (a glyph
// reaching into the next row would be left there when the text moves)
static void guide_row(const char *t, uint8_t *fb, int y, int clip0, int clip1) {
  if (y + (int)row_h <= clip0 || y >= clip1 || !t[0])
    return;
  unsigned m = 0;
  for (int j = 0; j < (int)row_h; j++)
    if (y + j >= clip0 && y + j < clip1)
      m |= 1U << j;
  font_row_mask = m;
  draw_text(t, fb, GUIDE_X, y, HI_COLOR);
  font_row_mask = 0xFFFF;
}

// Rows [y0, y1) of fb: cleared / copied from the same rows of src (n rows below them)
static void guide_clr(uint8_t *fb, int y0, int y1) {
  const unsigned n = (y1 - y0) * SCREEN_WIDTH, f = n & ~255U;
  uint32_t *p = (uint32_t*)&fb[y0 * SCREEN_WIDTH];
  if (f)
    fast_mem_clr_256(p, dup16(dup8(BG_COLOR)), f);
  memory_set16((uint16_t*)&p[f / 4], dup8(BG_COLOR), (n - f) / 2);
}
static void guide_cpy(uint8_t *fb, const uint8_t *src, int y0, int y1, int n) {
  const unsigned c = (y1 - y0) * SCREEN_WIDTH, f = c & ~255U;
  uint32_t *p = (uint32_t*)&fb[y0 * SCREEN_WIDTH];
  const uint32_t *q = (const uint32_t*)&src[(y0 + n) * SCREEN_WIDTH];
  if (f)
    fast_mem_cpy_256(p, q, f);
  memory_copy32(&p[f / 4], &q[f / 4], (c - f) / 4);
}

// The guide lines (new and old) that fall in rows [clip0, clip1), on a cleared background
static void guide_rows_in(uint8_t *fb, int clip0, int clip1) {
  const int rows = guide_rows(), ty0 = GUIDE_TOP - bar_dy, rh = row_h;
  guide_clr(fb, clip0, clip1);
  for (int i = 0; i < rows; i++)
    guide_row(guide_lines[i], fb, ty0 + rh * i + guide_off, clip0, clip1);
  if (guide_off) {
    for (int j = 0; j < rows; j++) {
      const int p = j - guide_oldk;    // (row of the old line, counted from the new top line)
      if (p < 0 || p >= rows)
        guide_row(guide_old[j], fb, ty0 + rh * p + guide_off, clip0, clip1);
    }
  }
}

void draw_guide_menu(uint8_t *fb, unsigned framen) {
  selbarpos = NOSELBAR;
  const int ty0 = GUIDE_TOP - bar_dy, rh = row_h;
  // A pop-up message over it: everything is drawn again once it goes
  if (popup.msg)
    guide_fbo[0] = guide_fbo[1] = GUIDE_NONE;

  // The glide: a quarter of the way each frame, at least a row in REPEAT_RATE frames (a held key
  // scrolls evenly)
  const int minstep = (rh + REPEAT_RATE - 1) / REPEAT_RATE;
  for (unsigned f = 0; f < anim_el && guide_off; f++) {
    const int a = guide_off < 0 ? -guide_off : guide_off;
    const int d = MIN(a, MAX(minstep, a * 5 / 16));
    guide_off += guide_off < 0 ? d : -d;
  }

  // Top line: file name and position (instead of the logo), a line below them
  const unsigned span = guide_src.len > guide_start ? guide_src.len - guide_start : 1;
  const unsigned pc = txt_percent(guide_top - guide_start, span);
  if (guide_fbo[framen] == GUIDE_NONE || guide_fbp[framen] != pc) {
    char pct[8];
    npf_snprintf(pct, sizeof(pct), "%u%%", pc);
    const unsigned pw = font_width(pct);
    guide_clr(fb, 0, ty0);
    draw_text_ovf(file_basename(guide_txt), fb, GUIDE_X, 0, SCREEN_WIDTH - GUIDE_X - 10 - pw, HI_COLOR);
    draw_text(pct, fb, SCREEN_WIDTH - GUIDE_X - pw, 0, HI_COLOR);
    hspan(fb, 15, 4, SCREEN_WIDTH - 4, FG_COLOR);
    guide_fbp[framen] = pc;
  }

  // The text: the frame on screen moved by n rows (positive: up), the rows it leaves drawn
  const int fo = guide_fbo[framen ^ 1], n = fo - guide_off;
  if (guide_fbo[framen] == guide_off)
    ;                                   // (already there)
  else if (fo == GUIDE_NONE || n >= SCREEN_HEIGHT - ty0 || -n >= SCREEN_HEIGHT - ty0)
    guide_rows_in(fb, ty0, SCREEN_HEIGHT);
  else {
    const uint8_t *src = (const uint8_t*)&MEM_VRAM_U8[0xA000 * (framen ^ 1)];
    if (n > 0) {
      guide_cpy(fb, src, ty0, SCREEN_HEIGHT - n, n);
      guide_rows_in(fb, SCREEN_HEIGHT - n, SCREEN_HEIGHT);
    } else if (n < 0) {
      guide_cpy(fb, src, ty0 - n, SCREEN_HEIGHT, n);
      guide_rows_in(fb, ty0, ty0 - n);
    } else
      guide_cpy(fb, src, ty0, SCREEN_HEIGHT, 0);
  }
  guide_fbo[framen] = guide_off;
}

const menu_action_fn guideacts[] = {
  NULL,
};

// ---- Image guide ----------------------------------------------------------------------------------
// The BMP files (8, 4, 1 or 24 bit) in the folder named like the ROM (without extension) next to it,
// in natural order (2.bmp before 10.bmp). The picture is decoded from the card a row at a time
// straight into the frame buffers. 8 bit (and 4 / 1 bit) BMPs use their own palette (best: convert
// them with tools/guides/img2bmp.py); 24 bit ones go through a 6x6x6 color cube with a dither.
// Pictures that do not fit the screen are shrunk, small ones are enlarged by a whole factor.
// Left/right (or L/R) show the previous/next one.
#define IMG_MAXW     640
static char img_dir[256] EWRAM_BUF;
static char img_path[256 + IMG_NAMELEN] EWRAM_BUF;
static DIR img_dd EWRAM_BUF;
static FILINFO img_fno EWRAM_BUF;
#define img_fd guide_fd                 // (the text guide is closed while pictures show)
static uint8_t img_out[SCREEN_WIDTH] EWRAM_BUF __attribute__((aligned(4)));
static uint16_t img_pal[256] EWRAM_BUF;
static unsigned img_cnt, img_cur;
static bool img_dup;                    // The other frame buffer has to get a copy of the picture
static uint8_t *cur_fb;                 // The frame buffer being drawn (the loop sets it)

// The "3/14" box in the top right corner shows for a moment after a picture appears; what is
// under it is kept to put it back
#define IMG_OVX      168
#define IMG_OVFRAMES 90
static unsigned img_ovl, img_restore;   // Frames left of the box, frames left to put the picture back
static uint8_t img_dark, img_light;     // Darkest and lightest colors of the picture
// Pictures bigger than the screen open at original size, A goes 1:1 -> 2x -> the whole picture (shrunk
// or enlarged to fit); in the first two the D-pad moves around. Only the part on screen is read.
static unsigned img_zoom;               // 0: fit, 1: original size, 2: double size
static unsigned img_vx, img_vy;         // Top left of the part on screen
#define IMG_PAN      16
// Another picture slides in: the one on screen slides out and fades to black, the new one is read
// meanwhile (black screen), then it slides in from the other side and lights up. Only the hardware
// moves (BG2 reference point and brightness): the pictures are not redrawn for it. With a single
// picture it nudges and comes back.
#define IMG_SL_OUT    8
#define IMG_SL_IN    12
#define IMG_BOUNCE   12
static unsigned img_sph, img_st;        // Phase (1 out, 2 read, 3 in, 4 nudge), frames into it
static int img_sdir;                    // +1: the next picture, -1: the previous one
static int img_bgx;                     // Picture X shift (pixels, positive: moved left)
static unsigned img_bldy;               // Darkening (0..16)
#define IMG_BLK_TILE 640                // 64x64 256-color sprite, all color 255 of the OBJ palette
#define IMG_BLK_OAM   16                // (after the selection bar)

static unsigned img_rgb(unsigned r, unsigned g, unsigned b) {
  return (r >> 3) | (g >> 3) << 5 | (b >> 3) << 10;
}

// Decodes the open BMP into the frame buffer fb, then sets the palette. False if it is not usable.
static bool img_draw(uint8_t *fb, bool fresh) {
  static const uint8_t bay[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
  UINT rd = 0;
  t_bmpinfo bi;
  if (FR_OK != f_read(&img_fd, img_row, BMP_HDR_LEN, &rd) || !bmp_parse(img_row, rd, &bi))
    return false;
  const unsigned off = bi.off, dib = bi.dib, bpp = bi.bpp, stride = bi.stride, w = bi.w, h = bi.h;
  const bool top = bi.top;
  const uint8_t coff[3] = { bi.ro, bi.go, bi.bo };
  if (fresh) {
    img_zoom = (w > SCREEN_WIDTH || h > SCREEN_HEIGHT) ? 1 : 0;
    img_vx = w > SCREEN_WIDTH ? (w - SCREEN_WIDTH) / 2 : 0;
    img_vy = h > SCREEN_HEIGHT ? (h - SCREEN_HEIGHT) / 2 : 0;
  }
  if (!img_zoom && stride > IMG_ROW_MAX)     // (too wide to be read whole)
    img_zoom = 1;
  const unsigned zoom = img_zoom;

  // Palette: the file's own, or the color cube (and a black border)
  unsigned border = 0;
  if (bpp <= 8) {
    const unsigned n = bi.npal;
    if (FR_OK != f_lseek(&img_fd, 14 + dib) || FR_OK != f_read(&img_fd, img_row, n * 4, &rd) || rd != n * 4)
      return false;
    unsigned dark = ~0U, bright = 0;
    for (unsigned i = 0; i < n; i++) {
      const unsigned r = img_row[i * 4 + 2], g = img_row[i * 4 + 1], b = img_row[i * 4], lum = r * 3 + g * 5 + b * 2;
      img_pal[i] = img_rgb(r, g, b);
      if (lum < dark) {
        dark = lum;
        border = i;
      }
      if (lum >= bright) {
        bright = lum;
        img_light = i;
      }
    }
  } else {
    for (unsigned i = 0; i < 216; i++)
      img_pal[i] = ((i / 36) * 31 + 2) / 5 | ((i / 6 % 6) * 31 + 2) / 5 << 5 | ((i % 6) * 31 + 2) / 5 << 10;
    img_pal[216] = 0;
    border = 216;
    img_light = 215;
  }

  unsigned d = (w + SCREEN_WIDTH - 1) / SCREEN_WIDTH;
  if ((h + SCREEN_HEIGHT - 1) / SCREEN_HEIGHT > d)
    d = (h + SCREEN_HEIGHT - 1) / SCREEN_HEIGHT;
  if (zoom)
    d = 1;
  // (the part of the picture on screen: w1 x h1 pixels of it, each k x k on screen)
  const unsigned w1 = zoom ? MIN((unsigned)w, SCREEN_WIDTH / zoom) : (w + d - 1) / d;
  const unsigned h1 = zoom ? MIN((unsigned)h, SCREEN_HEIGHT / zoom) : (h + d - 1) / d;
  unsigned k = SCREEN_WIDTH / w1;
  if (SCREEN_HEIGHT / h1 < k)
    k = SCREEN_HEIGHT / h1;
  unsigned rb = 0, sb = 0;               // First byte read of a row, pixel of the row buffer where the part starts
  if (zoom) {
    k = zoom;
    img_vx = MIN(img_vx, (unsigned)w - w1);
    img_vy = MIN(img_vy, (unsigned)h - h1);
    rb = img_vx * bpp / 8;
    sb = img_vx - rb * 8 / bpp;
  }
  const unsigned ow = w1 * k, oh = h1 * k, ox = (SCREEN_WIDTH - ow) / 2, oy = (SCREEN_HEIGHT - oh) / 2;

  int cached = -1;
  for (unsigned y = 0; y < SCREEN_HEIGHT; y++) {
    memset(img_out, border, sizeof(img_out));
    if (y >= oy && y < oy + oh) {
      const unsigned sy = ((y - oy) / k) * d + (zoom ? img_vy : 0), row = top ? sy : (unsigned)h - 1 - sy;
      if ((int)row != cached) {
        const unsigned rlen = zoom ? ((sb + w1) * bpp + 7) / 8 : stride;
        if (FR_OK != f_lseek(&img_fd, off + row * stride + rb) || FR_OK != f_read(&img_fd, img_row, rlen, &rd) || rd != rlen)
          return false;
        cached = row;
      }
      unsigned x = ox;
      for (unsigned sx0 = 0; sx0 < w1 * d; sx0 += d) {
        const unsigned sx = sx0 + sb;
        for (unsigned j = 0; j < k; j++, x++) {
          unsigned c;
          if (bpp == 8)
            c = img_row[sx];
          else if (bpp == 4)
            c = (img_row[sx >> 1] >> ((sx & 1) ? 0 : 4)) & 15;
          else if (bpp == 1)
            c = (img_row[sx >> 3] >> (7 - (sx & 7))) & 1;
          else {
            const unsigned t = bay[(y & 3) * 4 + (x & 3)], o = sx * (bpp / 8);
            c = 0;
            for (unsigned ch = 0; ch < 3; ch++) {
              unsigned l = (((img_row[o + coff[ch]] * 321) >> 10) + t) >> 4;   // (R first: R*36 + G*6 + B)
              c = c * 6 + (l > 5 ? 5 : l);
            }
          }
          img_out[x] = c;
        }
      }
    }
    memory_copy16((uint16_t*)&fb[y * SCREEN_WIDTH], (const uint16_t*)img_out, SCREEN_WIDTH / 2);
  }
  img_dark = border;
  for (unsigned i = 0; i < 256; i++)
    if (bpp <= 8 ? i < (1U << bpp) : i <= 216)
      MEM_PALETTE[i] = img_pal[i];
  return true;
}

static bool img_show(unsigned idx, uint8_t *fb, bool fresh) {
  strcpy(img_path, img_dir);
  strcat(img_path, img_names[idx]);
  bool ok = FR_OK == f_open(&img_fd, img_path, FA_READ);
  if (ok) {
    ok = img_draw(fb, fresh);
    f_close(&img_fd);
  }
  if (ok) {
    for (unsigned y = 0; y < IMG_OVH; y++)
      memory_copy16((uint16_t*)img_strip[y], (const uint16_t*)&fb[y * SCREEN_WIDTH + IMG_OVX], IMG_OVW / 2);
    if (fresh) {
      img_ovl = IMG_OVFRAMES;
      img_restore = 0;
    }
  }
  return ok;
}

// Opens the text guide: the .txt next to the ROM, else NAME/NAME.txt, else the first .txt in the
// folder NAME (the folder of the image guide).
static bool guide_open(void) {
  strcpy(guide_txt, guide_file);
  if (FR_OK == f_open(&guide_fd, guide_txt, FA_READ))
    return true;
  char *dot = (char*)find_extension(guide_txt);
  if (!dot || dot <= guide_txt)
    return false;
  dot[-1] = 0;
  const char *base = guide_txt;
  for (const char *c = guide_txt; *c; c++)
    if (*c == '/')
      base = c + 1;
  const unsigned len = strlen(guide_txt), bl = strlen(base);
  if (len + bl + 6 >= sizeof(guide_txt))
    return false;
  guide_txt[len] = '/';
  strcpy(&guide_txt[len + 1], base);
  strcat(guide_txt, ".txt");
  if (FR_OK == f_open(&guide_fd, guide_txt, FA_READ))
    return true;
  guide_txt[len + 1] = 0;
  bool found = false;
  if (FR_OK == f_opendir(&img_dd, guide_txt)) {
    while (!found && FR_OK == f_readdir(&img_dd, &img_fno) && img_fno.fname[0]) {
      const char *ext = find_extension(img_fno.fname);
      if (!(img_fno.fattrib & AM_DIR) && ext && !strcasecmp(ext, "txt") && len + 1 + strlen(img_fno.fname) < sizeof(guide_txt)) {
        strcpy(&guide_txt[len + 1], img_fno.fname);
        found = true;
      }
    }
    f_closedir(&img_dd);
  }
  return found && FR_OK == f_open(&guide_fd, guide_txt, FA_READ);
}

bool action_images_menu() {
  if (!guide_file[0])
    return false;
  // The folder: the path of the .txt guide without the extension
  strcpy(img_dir, guide_file);
  char *dot = (char*)find_extension(img_dir);
  if (dot && dot > img_dir)
    dot[-1] = 0;
  strcat(img_dir, "/");
  img_cnt = 0;
  if (FR_OK == f_opendir(&img_dd, img_dir)) {
    while (img_cnt < IMG_MAXN && FR_OK == f_readdir(&img_dd, &img_fno) && img_fno.fname[0]) {
      const char *ext = find_extension(img_fno.fname);
      if ((img_fno.fattrib & AM_DIR) || !ext || strcasecmp(ext, "bmp") || strlen(img_fno.fname) >= IMG_NAMELEN)
        continue;
      unsigned i = img_cnt++;
      strcpy(img_names[i], img_fno.fname);
      // (insertion sort)
      for (; i > 0 && natural_cmp(img_names[i - 1], img_names[i]) > 0; i--) {
        char tmp[IMG_NAMELEN];
        strcpy(tmp, img_names[i]);
        strcpy(img_names[i], img_names[i - 1]);
        strcpy(img_names[i - 1], tmp);
      }
    }
    f_closedir(&img_dd);
  }
  if (!img_cnt) {
    popup.msg = msgs[ingame_menu_lang][IMENU_IMG_NONE];
    return false;
  }
  // Back to the picture seen last
  img_cur = img_pos_load(img_dir);
  if (img_cur >= img_cnt)
    img_cur = 0;
  if (!img_show(img_cur, cur_fb, true)) {
    popup.msg = msgs[ingame_menu_lang][IMENU_IMG_BAD];
    return false;
  }
  img_dup = true;
  img_sph = 0;
  img_bgx = img_bldy = 0;
  submenu = MenuImage;
  copt = 0;
  selbarpos = NOSELBAR;
  return false;
}

// Draws picture n in the frame buffer being drawn (the SD interface is mapped). If it fails the
// displayed frame is copied back (it leaves part of the other picture).
static bool img_go(unsigned n, bool fresh) {
  const bool ok = img_show(n, cur_fb, fresh);
  if (ok)
    img_dup = true;
  else
    memory_copy16((uint16_t*)cur_fb, (const uint16_t*)(cur_fb == &MEM_VRAM_U8[0] ? &MEM_VRAM_U8[0xA000] : &MEM_VRAM_U8[0]),
                  SCREEN_WIDTH * SCREEN_HEIGHT / 2);
  return ok;
}

static void img_next(int dir);
// Left/right (L/R): the previous/next picture. At original size the D-pad moves around instead.
void imagekey(uint16_t keyp) {
  if (img_zoom && (keyp & DIR_KEYS)) {
    const unsigned pan = IMG_PAN / img_zoom;
    if (keyp & KEY_BUTTLEFT)
      img_vx = img_vx > pan ? img_vx - pan : 0;
    else if (keyp & KEY_BUTTRIGHT)
      img_vx += pan;
    if (keyp & KEY_BUTTUP)
      img_vy = img_vy > pan ? img_vy - pan : 0;
    else if (keyp & KEY_BUTTDOWN)
      img_vy += pan;
    set_supercard_mode(MAPPED_SDRAM, true, true);
    img_go(img_cur, false);
    set_supercard_mode(MAPPED_SDRAM, true, false);
    return;
  }
  const int dir = (keyp & (KEY_BUTTLEFT | KEY_BUTTL)) ? -1 : (keyp & (KEY_BUTTRIGHT | KEY_BUTTR)) ? 1 : 0;
  if (!dir || img_sph)
    return;
  if (!(menu_anim_speed & IGM_NO_ANIM)) {
    fast_mem_clr_256((void*)&MEM_VRAM_U8[0x10000 + IMG_BLK_TILE * 32], 0xFFFFFFFF, 64 * 64);
    MEM_PALETTE[256 + 255] = 0;
    img_sdir = dir;
    img_sph = img_cnt < 2 ? 4 : 1;
    img_st = 0;
    return;
  }
  if (img_cnt < 2)
    return;
  img_next(dir);
}

// Reads the previous/next picture (into the frame buffer being drawn)
static void img_next(int dir) {
  const unsigned n = (img_cur + img_cnt + dir) % img_cnt;
  set_supercard_mode(MAPPED_SDRAM, true, true);
  if (img_go(n, true)) {
    img_cur = n;
    img_pos_save(img_dir, n);
  }
  set_supercard_mode(MAPPED_SDRAM, true, false);
}

// The slide, a step per frame (the registers are set when the frame is shown, img_regs)
static void img_slide_step(void) {
  if (!img_sph)
    return;
  img_st += anim_el;
  if (img_sph == 1) {
    const unsigned t = MIN(img_st, IMG_SL_OUT);
    img_bgx = img_sdir * (int)(240 * t * t / (IMG_SL_OUT * IMG_SL_OUT));
    img_bldy = 16 * t / IMG_SL_OUT;
    if (t == IMG_SL_OUT)
      img_sph = 2;                      // (read on the next frame: this black one is shown first)
  }
  else if (img_sph == 2) {
    img_next(img_sdir);                 // (slow: the screen stays black)
    img_sph = 3;
    img_st = 0;
    img_bgx = -img_sdir * 240;
    img_bldy = 16;
  }
  else if (img_sph == 3) {
    const unsigned r = IMG_SL_IN - MIN(img_st, IMG_SL_IN);
    img_bgx = -img_sdir * (int)(240 * r * r * r / (IMG_SL_IN * IMG_SL_IN * IMG_SL_IN));
    img_bldy = 16 * r / IMG_SL_IN;
    if (!r)
      img_sph = 0;
  }
  else {
    const unsigned t = MIN(img_st, IMG_BOUNCE);
    img_bgx = img_sdir * (int)(16 * 4 * t * (IMG_BOUNCE - t) / (IMG_BOUNCE * IMG_BOUNCE));
    if (t == IMG_BOUNCE)
      img_sph = 0;
  }
}

// Set at the flip (outside of the image guide: no shift, the menu blending). The screen side the
// picture leaves is covered with black sprites (the backdrop is color 0 of the picture).
static void img_regs(void) {
  const bool on = submenu == MenuImage;
  unsigned o = IMG_BLK_OAM;
  if (on && img_bgx) {
    const int x0 = img_bgx > 0 ? SCREEN_WIDTH - img_bgx : -img_bgx - 4 * 64;
    for (int x = x0; x < x0 + 4 * 64 && o < IMG_BLK_OAM + 12; x += 64)
      for (unsigned y = 0; y < SCREEN_HEIGHT; y += 64, o++) {
        MEM_OAM[o * 4 + 0] = y | 0x2000;
        MEM_OAM[o * 4 + 1] = (x & 0x1FF) | 0xC000;
        MEM_OAM[o * 4 + 2] = IMG_BLK_TILE;
      }
  }
  for (; o < IMG_BLK_OAM + 12; o++)
    MEM_OAM[o * 4] = 0x0200;            // (hidden)
  REG_BG2X = on ? (uint32_t)(img_bgx << 8) : 0;
  REG_BLDCNT = on && img_bldy ? 0x00E4 : 0x1F40;  // (darkening BG2 and the backdrop)
  REG_BLDY = on ? img_bldy : 0;
}

// A: original size / the whole picture
static bool action_image_zoom() {
  img_zoom = (img_zoom + 1) % 3;
  img_go(img_cur, false);
  return false;
}

void draw_image_menu(uint8_t *fb, unsigned framen) {
  selbarpos = NOSELBAR;
  img_slide_step();
  if (!img_ovl && !img_restore)
    return;
  // (both frame buffers get the picture back when the box goes)
  for (unsigned y = 0; y < IMG_OVH; y++)
    memory_copy16((uint16_t*)&fb[y * SCREEN_WIDTH + IMG_OVX], (const uint16_t*)img_strip[y], IMG_OVW / 2);
  if (!img_ovl) {
    img_restore--;
    return;
  }
  if (!--img_ovl)
    img_restore = 2;
  char tmp[16];
  npf_snprintf(tmp, sizeof(tmp), img_zoom == 0 ? "%u/%u A:1:1" : img_zoom == 1 ? "%u/%u A:2x" : "%u/%u A:Fit", img_cur + 1, img_cnt);
  for (unsigned y = 0; y < IMG_OVH; y++)
    for (unsigned x = 0; x < IMG_OVW; x += 2)
      *(volatile uint16_t*)&fb[y * SCREEN_WIDTH + IMG_OVX + x] = dup8(img_dark);
  draw_text(tmp, fb, IMG_OVX + (IMG_OVW - font_width(tmp)) / 2, 0, img_light);
}

const menu_action_fn imageacts[] = {
  action_image_zoom,
};

// Sleep: the screen goes off and the CPU stops (BIOS Stop, the lowest power mode) until L+R+SELECT
// are held, then the game goes on. The keypad interrupt wakes the CPU up; IME stays off so no
// interrupt handler runs (the game's ones are not touched). The sound is silent already (the menu
// stopped it), and SOUNDCNT_X must not be cleared (that resets all the sound registers).
#define REG_KEYCNT_     (*((volatile uint16_t *) 0x04000132))
#define KEYS_ALL        0x03FF
#define WAKE_KEYS       (KEY_BUTTL | KEY_BUTTR | KEY_BUTTSEL)

static void wait_frame(void) {
  while (REG_VCOUNT != 160);
  while (REG_VCOUNT == 160);
}

// Screen off and BIOS Stop until the keypad interrupt (keycnt) wakes it up
static void stop_until(uint16_t keycnt) {
  const uint16_t dispcnt = REG_DISPCNT, ie = REG_IE, ime = REG_IME, keycnt0 = REG_KEYCNT_;
  REG_IME = 0;
  REG_DISPCNT = dispcnt | 0x80;                  // Forced blank before stopping
  REG_KEYCNT_ = keycnt;
  REG_IE = 0x1000;
  REG_IF = 0x1000;
  __asm__ volatile ("swi 0x03" ::: "r0", "r1", "r2", "r3", "memory");     // BIOS Stop
  REG_IF = 0x1000;
  REG_KEYCNT_ = keycnt0;
  REG_IE = ie;
  REG_DISPCNT = dispcnt;
  REG_IME = ime;

  // The game must not see the wake up keys
  while (~REG_KEYINPUT & KEYS_ALL)
    wait_frame();
}

bool action_sleep() {
  // Message on the frame on screen (and no selection bar), then wait a moment and for all the
  // keys to be released (a held key could wake it up right away)
  uint8_t *fb = (uint8_t*)&MEM_VRAM_U8[(REG_DISPCNT & 0x10) ? 0xA000 : 0];
  fast_mem_clr_256((uint16_t*)fb, dup16(dup8(BG_COLOR)), SCREEN_WIDTH * SCREEN_HEIGHT);
  draw_text_center(msgs[ingame_menu_lang][IMENU_SLEEP_MSG], fb, SCREEN_WIDTH / 2, SCREEN_HEIGHT / 2 - 8, HI_COLOR);
  for (unsigned i = 0; i < 16; i++)
    MEM_OAM[i * 4] = 0x0200;
  for (unsigned f = 0; f < 60 || (~REG_KEYINPUT & KEYS_ALL); f++)
    wait_frame();

  stop_until(0xC000 | WAKE_KEYS);                // Keypad IRQ when all of them are held
  return true;                                   // Back to the game
}

// Screenshot of the game's screen (to /screenshots, a 24 bit BMP). Only the bitmap modes (3, 4, 5)
// can be rebuilt exactly: in the tile modes the BG scroll registers are write-only, so nobody can
// read where the game had scrolled them to.
#define SHOT_DIR      "/screenshots"

static bool shot_possible(void) {
  return game_mode >= 3 && game_mode <= 5;
}

// What the line renderer reads, copied out of the spill area (it is in SDRAM, the SD card
// interface may need it unmapped): palette, OAM, the low KiB of the OBJ tiles and a bitmap row.
typedef struct {
  uint16_t pal[512];
  uint16_t oam[512];
  uint8_t objlo[1024];          // OBJ VRAM 0x14000-0x143FF (the rest was not spilled)
  uint16_t row[SCREEN_WIDTH];
  unsigned dispcnt, bgp;
} t_shot;

static inline unsigned shot_obj8(const t_shot *st, unsigned off) {     // off: from 0x10000
  return off < 0x4000 ? 0 : off < 0x4400 ? st->objlo[off - 0x4000] : MEM_VRAM_U8[0x10000 + off];
}

// Renders screen line y (GBA colors) with the bitmap BG and the sprites
static void shot_line(const t_shot *st, unsigned y, uint16_t *col) {
  static const uint8_t osz[3][4][2] = {
    { {8, 8}, {16, 16}, {32, 32}, {64, 64} },
    { {16, 8}, {32, 8}, {32, 16}, {64, 32} },
    { {8, 16}, {8, 32}, {16, 32}, {32, 64} },
  };
  uint8_t prio[SCREEN_WIDTH];
  const unsigned dcnt = st->dispcnt, mode = dcnt & 7;
  const unsigned back = st->pal[0];

  for (unsigned x = 0; x < SCREEN_WIDTH; x++) {
    int c = -1;
    if (dcnt & 0x400) {
      if (mode == 3)
        c = st->row[x] & 0x7FFF;
      else if (mode == 4) {
        unsigned i = ((const uint8_t*)st->row)[x];
        if (i)
          c = st->pal[i];
      }
      else if (x < 160 && y < 128)
        c = st->row[x] & 0x7FFF;
    }
    col[x] = c < 0 ? back : c;
    prio[x] = c < 0 ? 4 : st->bgp;
  }

  if (!(dcnt & 0x1000))
    return;
  for (int o = 127; o >= 0; o--) {
    const unsigned a0 = st->oam[o * 4], a1 = st->oam[o * 4 + 1], a2 = st->oam[o * 4 + 2];
    const bool aff = a0 & 0x100;
    if ((!aff && (a0 & 0x200)) || ((a0 >> 10) & 3) == 2 || (a0 >> 14) == 3)
      continue;                               // Hidden, an OBJ window or a bad shape
    const unsigned w = osz[a0 >> 14][a1 >> 14][0], h = osz[a0 >> 14][a1 >> 14][1];
    const unsigned dbl = (aff && (a0 & 0x200)) ? 2 : 1, bw = w * dbl, bh = h * dbl;
    int sy = a0 & 0xFF, sx = a1 & 0x1FF;
    if (sy >= 160) sy -= 256;
    if (sx >= 240) sx -= 512;
    const int ly = (int)y - sy;
    if (ly < 0 || ly >= (int)bh)
      continue;
    const unsigned tile = a2 & 0x3FF, op = (a2 >> 10) & 3, bank = (a2 >> 12) << 4;
    if (tile < 512)
      continue;                               // (not shown in the bitmap modes)
    const bool c8 = a0 & 0x2000;
    const unsigned tstep = c8 ? 2 : 1, rowt = (dcnt & 0x40) ? (w / 8) * tstep : 32;
    int pa = 256, pb = 0, pc = 0, pd = 256;
    if (aff) {
      const unsigned g = ((a1 >> 9) & 31) * 16;
      pa = (int16_t)st->oam[g + 3]; pb = (int16_t)st->oam[g + 7];
      pc = (int16_t)st->oam[g + 11]; pd = (int16_t)st->oam[g + 15];
    }
    for (unsigned px = 0; px < bw; px++) {
      const int x = sx + (int)px;
      if (x < 0 || x >= SCREEN_WIDTH || op > prio[x])
        continue;
      int tx, ty;
      if (aff) {
        const int dx = (int)px - (int)bw / 2, dy = ly - (int)bh / 2;
        tx = ((pa * dx + pb * dy) >> 8) + (int)w / 2;
        ty = ((pc * dx + pd * dy) >> 8) + (int)h / 2;
        if (tx < 0 || ty < 0 || tx >= (int)w || ty >= (int)h)
          continue;
      } else {
        tx = (a1 & 0x1000) ? (int)w - 1 - (int)px : (int)px;
        ty = (a1 & 0x2000) ? (int)h - 1 - ly : ly;
      }
      const unsigned t = (tile + (ty >> 3) * rowt + (tx >> 3) * tstep) & 0x3FF;
      unsigned i;
      if (c8)
        i = shot_obj8(st, t * 32 + (ty & 7) * 8 + (tx & 7));
      else {
        i = shot_obj8(st, t * 32 + (ty & 7) * 4 + ((tx & 7) >> 1));
        i = (tx & 1) ? i >> 4 : i & 15;
        if (i)
          i += bank;
      }
      if (i) {
        col[x] = st->pal[256 + i];
        prio[x] = op;
      }
    }
  }
}

bool action_screenshot() {
  if (!shot_possible()) {
    popup.msg = msgs[ingame_menu_lang][IMENU_SHOT_TILE];
    return false;
  }
  // File name: the ROM's name and the first free number
  char base[128] = "shot";
  if (guide_file[0]) {
    strncpy(base, file_basename(guide_file), sizeof(base) - 1);
    base[sizeof(base) - 1] = 0;
    char *dot = (char*)find_extension(base);
    if (dot && dot > base)
      dot[-1] = 0;
  }
  char fn[192];
  f_mkdir(SHOT_DIR);
  unsigned n = 1;
  for (; n < 1000; n++) {
    npf_snprintf(fn, sizeof(fn), SHOT_DIR "/%s %03u.bmp", base, n);
    if (!check_file_exists(fn))
      break;
  }
  FIL fd;
  if (n >= 1000 || FR_OK != f_open(&fd, fn, FA_WRITE | FA_CREATE_ALWAYS)) {
    popup.msg = msgs[ingame_menu_lang][IMENU_SHOT_ERR];
    return false;
  }

  static const uint8_t hdr[54] __attribute__((aligned(4))) = {
    'B', 'M', 0x36, 0xC2, 0x01, 0, 0, 0, 0, 0, 54, 0, 0, 0,       // 115254 bytes, pixels at 54
    40, 0, 0, 0, 240, 0, 0, 0, 160, 0, 0, 0, 1, 0, 24, 0,         // 240x160 (bottom-up), 24 bit
    0, 0, 0, 0, 0, 0xC2, 0x01, 0, 0x13, 0x0B, 0, 0, 0x13, 0x0B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  };
  t_shot st;
  uint16_t col[SCREEN_WIDTH];
  const t_spilled_region *sp = (const t_spilled_region*)spill_addr;
  const unsigned mode = game_mode;
  set_supercard_mode(MAPPED_SDRAM, true, false);         // (the spill area)
  memory_copy32((uint32_t*)st.pal, (const uint32_t*)sp->palette, sizeof(st.pal) / 4);
  memory_copy32((uint32_t*)st.oam, (const uint32_t*)sp->oam, sizeof(st.oam) / 4);
  memory_copy32((uint32_t*)st.objlo, (const uint32_t*)&sp->low_vram[0x14000], sizeof(st.objlo) / 4);
  st.dispcnt = sp->dispcnt;
  st.bgp = sp->bg_cnt[2] & 3;
  set_supercard_mode(MAPPED_SDRAM, true, true);
  const unsigned page = (st.dispcnt & 0x10) ? 0xA000 : 0;
  const unsigned rbytes = mode == 3 ? 480 : mode == 4 ? 240 : 320;
  const unsigned rbase = mode == 3 ? 0 : page;

  // Written in whole aligned 512 byte blocks: FatFs passes the caller's buffer straight to the SD
  // driver for whole sectors, and the driver needs it aligned.
  uint32_t wbuf[128];
  uint8_t *wb = (uint8_t*)wbuf;
  unsigned wn = sizeof(hdr);
  memcpy(wb, hdr, sizeof(hdr));
  UINT wr;
  bool ok = true;
  for (int y = SCREEN_HEIGHT - 1; ok && y >= 0; y--) {
    if (mode != 5 || y < 128) {
      set_supercard_mode(MAPPED_SDRAM, true, false);
      memory_copy32((uint32_t*)st.row, (const uint32_t*)&sp->low_vram[rbase + y * rbytes], rbytes / 4);
      set_supercard_mode(MAPPED_SDRAM, true, true);
    }
    shot_line(&st, y, col);
    for (unsigned x = 0; x < SCREEN_WIDTH; x++)
      for (unsigned sh = 10; (int)sh >= 0; sh -= 5) {       // B, G, R
        const unsigned c = (col[x] >> sh) & 31;
        wb[wn++] = (c << 3) | (c >> 2);
        if (wn == sizeof(wbuf)) {
          ok = ok && FR_OK == f_write(&fd, wb, wn, &wr) && wr == wn;
          wn = 0;
        }
      }
  }
  if (wn)
    ok = ok && FR_OK == f_write(&fd, wb, wn, &wr) && wr == wn;
  ok = (FR_OK == f_close(&fd)) && ok;
  if (!ok)
    f_unlink(fn);
  popup.msg = msgs[ingame_menu_lang][ok ? IMENU_SHOT_OK : IMENU_SHOT_ERR];
  return false;
}

const menu_action_fn mainacts[] = {
  action_guide_menu,
  action_images_menu,
  action_screenshot,
  action_reset_menu,
  action_save_menu,
  action_sstate_menu,
  action_rtc_menu,
  action_cheats_menu,
  action_sleep,
};
const menu_action_fn resetacts[] = {
  action_reset_game,
  action_reset_fw,
  action_reset_fw_nosave,
  action_menu_back,
};
const menu_action_fn saveacts[] = {
  action_save_overw,
  action_save_backup,
  action_save_reset,
  action_menu_back,
};
const menu_action_fn statesacts[] = {
  state_save,
  state_load,
  state_delete,
  state_undo,
};
const menu_action_fn rtcacts[] = {
  NULL,
  NULL,
  NULL,
  NULL,
  NULL,
  NULL,
  action_write_rtc,  // Apply RTC time.
};

const menu_action_fn cheatsacts[] = {
  cheat_active_action,
};

unsigned cheats_cnt() {
  return *(uint32_t*)cheat_base_addr;
}

// Left/Right: previous/next page of cheats (stops at the ends).
void cheatkey(uint16_t keyp) {
  const unsigned n = cheats_cnt(), pg = cheat_rows();
  if (keyp & KEY_BUTTLEFT) {
    copt = copt > pg ? copt - pg : 0;
    franim = 0;
  }
  else if (keyp & KEY_BUTTRIGHT) {
    copt = MIN(copt + pg, n - 1);
    franim = 0;
  }
}

typedef struct {
  const menu_draw_fn draw_fn;          // Draw function
  const menu_action_fn *actions;       // Action callback for A button
  const menu_key_fn key_fn;            // Key press function
  const unsigned opt_count;            // Total option count
  const menu_getoptcnt_fn optcnt_cb;   // Total option count (callback)
  bool vertical;                       // Menu can be vert/hor
} t_menu_def;

const t_menu_def menudata [] = {
  { draw_main_menu,   mainacts,   NULL,   MAIN_N, NULL,  true },
  { draw_reset_menu,  resetacts,  NULL,   4, NULL,  true },
  { draw_save_menu,   saveacts,   NULL,   4, NULL,  true },
  { draw_states_menu, statesacts, sstkey, 4, NULL,  true },
  { draw_rtc_menu,    rtcacts,    rtckey, 7, NULL, false },
  { draw_cheats_menu, cheatsacts, cheatkey, 0, cheats_cnt, true },
  { draw_guide_menu,  guideacts,  guidekey, 1, NULL,  true },
  { draw_image_menu,  imageacts,  imagekey, 1, NULL,  true },
};

// True if the font pack has 10px glyph blocks (the firmware unpacks it when the 10px font is set).
static bool font_pack_10px() {
  const uint8_t *hdr = (const uint8_t*)font_base_addr;
  const uint32_t *blks = (const uint32_t*)&hdr[8];     // 16 bytes each: start, end, flags, offset
  for (unsigned i = 0; i < hdr[3]; i++)
    if (blks[i * 4 + 2] & 0x4)                          // FLAG_FW10
      return true;
  return false;
}

// The selection bar is made of 16x16 256-color sprites (blended over the menu): a middle piece
// and the two ends with rounded corners. Rows below h are transparent (color 0).
static void setup_selbar_tiles(unsigned h) {
  for (unsigned s = 0; s < 3; s++) {          // 0: middle, 1: left end, 2: right end
    volatile uint16_t *t = (volatile uint16_t*)&MEM_VRAM_OBJS[s * 256];
    for (unsigned y = 0; y < 16; y++) {
      const unsigned d = y < h - 1 - y ? y : h - 1 - y;
      const unsigned ins = (s && d < 4) ? round_inset[d] : 0;
      for (unsigned x = 0; x < 16; x += 2) {
        uint16_t v = 0;
        for (unsigned k = 0; k < 2; k++) {
          const unsigned edge = (s == 2) ? 15 - (x + k) : (x + k);   // Distance to the rounded side
          if (y < h && edge >= ins)
            v |= BL_COLOR << (8 * k);
        }
        // 1D mapping: four 8x8 tiles (64 bytes each), left to right, top to bottom
        t[(((y >> 3) * 2 + (x >> 3)) * 64 + (y & 7) * 8 + (x & 7)) / 2] = v;
      }
    }
  }
}

// The menu palette (the image guide borrows all of it)
static void setup_menu_palette(void) {
  init_logo_palette(&MEM_PALETTE[1]);
  MEM_PALETTE[FG_COLOR] = ingame_menu_palette[0];
  MEM_PALETTE[BG_COLOR] = ingame_menu_palette[1];
  MEM_PALETTE[HI_COLOR] = ingame_menu_palette[2];
  MEM_PALETTE[SH_COLOR] = ingame_menu_palette[3];
  MEM_PALETTE[256 + BL_COLOR] = ingame_menu_palette[4];

  memory_copy16((uint16_t*)&MEM_PALETTE[ICON_PAL], menu_icons_pal, sizeof(menu_icons_pal) >> 1);
  MEM_PALETTE[ICON_PAL] = MEM_PALETTE[BG_COLOR]; // Transparent color to BG color
}

void setup_video_frame() {
  // Setup video mode
  // Mode 4, the layers stay off (backdrop only) until the first menu frame is ready: the game's
  // VRAM would show as garbage meanwhile. BG2 + OBJs are enabled when flipping.
  REG_DISPCNT = 0x0044;
  REG_BGxCNT(2) = 0x80;   // 256 color mode
  REG_BLDCNT = 0x1F40;    // Blending enabled (2nd target = all)
  REG_BLDALPHA = 0x0808;  // 50% alpha
  REG_BGxHOFS(2) = 0;
  REG_BGxVOFS(2) = 0;

  REG_BG2PA = 0x100;
  REG_BG2PD = 0x100;
  REG_BG2PB = 0;
  REG_BG2PC = 0;
  REG_BG2X = 0;
  REG_BG2Y = 0;

  setup_menu_palette();
  MEM_PALETTE[0] = ingame_menu_palette[1];     // Backdrop: the menu background

  // Initialize OAM (to display a selection bar)
  fast_mem_clr_256((uint16_t*)MEM_OAM, 0, 1024);

  // Font pack with 10px glyphs: shorter rows (same metrics as the firmware file list)
  if (font_pack_10px()) {
    row_h = 12;
    bar_dy = 2;
  }
  setup_selbar_tiles(row_h);
}

void ingame_menu_blocked(uint32_t *use_cheats_hook) {
  // (auto sleep while a save is being written: not now, back to the game, it tries again later)
  if (fiq_idle_take() >= ingame_sleep_frames)
    return;
  setup_video_frame();

  // Display frame 0 (empty)
  REG_DISPCNT = (REG_DISPCNT & ~0x10);

  uint8_t *fb = (uint8_t*)&MEM_VRAM_U8[0xA000];
  fast_mem_clr_256((uint16_t*)fb, dup16(dup8(BG_COLOR)), SCREEN_WIDTH * SCREEN_HEIGHT);
  render_logo(fb);

  // Render the "no-save" icon in the corner, if the menu is rendered during a save operation.
  const unsigned SAVE_ICON_X = (SCREEN_WIDTH - 64) / 2;
  const unsigned SAVE_ICON_Y = (SCREEN_HEIGHT - 64) / 2;

  for (unsigned i = 0; i < 16; i++) {
    for (unsigned j = 0; j < 16; j++) {
      uint16_t val = menu_icons[SAVE_ICON][i][j];
      for (unsigned k = 0; k < 4; k++)
        for (unsigned l = 0; l < 4; l++)
          *(uint16_t*)&fb[SAVE_ICON_X + SCREEN_WIDTH * (i*4 + l + SAVE_ICON_Y) + (j*4) + k] = dup8(val);
    }
  }

  // Show an user message
  draw_text_center(msgs[ingame_menu_lang][IMENU_SAVING_BLOCKED], fb, SCREEN_WIDTH / 2, SCREEN_HEIGHT - 32, HI_COLOR);

  // Wait for VBlank (with some leeway)
  while ((REG_VCOUNT & ~7) != 160);
  // Display frame 1, just rendered
  REG_DISPCNT = (REG_DISPCNT | 0x1410);

  // Wait for the user to press any button
  uint16_t pk = 0xFFFF;
  while (1) {
    uint16_t k = ~REG_KEYINPUT;
    uint16_t pressed = k & ~pk;
    pk = k;

    // Wait for VBlank (with some leeway)
    while ((REG_VCOUNT & ~7) != 160);

    if (pressed & (KEY_BUTTA | KEY_BUTTB))
      break;
  }
}


void ingame_menu_loop(uint32_t *use_cheats_hook) {
  // Auto sleep: no key was down for ingame_sleep_frames V-blanks (the hook entered the menu for
  // it). The screen goes off right away, any key wakes it up and the game goes on.
  if (fiq_idle_take() >= ingame_sleep_frames) {
    stop_until(0x4000 | KEYS_ALL);               // Keypad IRQ when any of them is pressed
    return;
  }

  setup_video_frame();

  unsigned framen = 0;

  num_mem_savestates = MIN(MAX_MEM_SLOTS, (scratch_size >> 10) / SAVESTATE_SIZE_KB);
  num_dsk_savestates = savestate_pattern[0] ? MAX_DISK_SLOTS : 0;

  set_supercard_mode(MAPPED_SDRAM, true, false);   // (the spill area)
  game_mode = ((const t_spilled_region*)spill_addr)->dispcnt & 7;

  // Read RTC values and speed
  timestamp2date(get_undef_lr(), &rtc_date);
  rtc_speed = get_undef_sp();

  // Lazy intialization of the SD card, to avoid blocking the menu
  FATFS fs;
  f_mount(&fs, "0:", 0);   // Does not actually mount stuff nor access the card

  // Play time: the V-blanks counted since the last time go to the file (whole seconds; the
  // frames left over stay in the counter). The file is updated once the first frame of the menu
  // is on screen: the card access takes a moment, and until then the screen shows the game VRAM
  // as a bitmap (garbage).
  // The GBA shows 59.73 frames a second (not 60): 597 frames are 10 seconds. The frames left over
  // stay in the counter.
  const uint32_t pt_frames = fiq_frames_swap(0);
  uint32_t pt_secs = 0;
  if (pt_frames <= 30 * 24 * 3600 * 60) {
    pt_secs = pt_frames * 10 / 597;
    fiq_frames_swap(pt_frames - pt_secs * 597 / 10);
  }                        // (else not a sane count: the counter was not set)
  clock_begin();
  if (clock_live) {        // The clock: the game time since the last visit, and the menu time
    const unsigned msecs = (vframes - clock_vf) / 60;
    clock_live += pt_secs + msecs;
    clock_vf += msecs * 60;
  }
  bool pt_pending = guide_file[0] != 0;

  uint16_t pk = 0xFFFF;    // Ensure we capture keys completely (avoid bouncing).
  unsigned hold = 0;       // Frames the current direction keys have been held
  unsigned next_rep = 0;   // Value of hold for the next repeat
  vc_last = REG_VCOUNT;
  unsigned lastf = vframes, animf = vframes, lastsub = ~0U;
  copt = 0;
  submenu = 0;
  memset(&popup, 0, sizeof(popup));

  while (1) {
    // Render a new frame into the back-buffer
    framen ^= 1;
    // Clear the screen & draw logo at the top
    uint8_t *fb = (uint8_t*)&MEM_VRAM_U8[0xA000 * framen];
    cur_fb = fb;
    vtick();
    if (submenu == MenuImage) {
      // (the picture stays in both frame buffers; a new one is drawn in one and copied to the other)
      if (img_dup) {
        memory_copy16((uint16_t*)fb, (const uint16_t*)&MEM_VRAM_U8[0xA000 * (framen ^ 1)], SCREEN_WIDTH * SCREEN_HEIGHT / 2);
        img_dup = false;
      }
    } else if (submenu != MenuGuide) {  // (the guide keeps its frame buffers, it redraws what changes)
      fast_mem_clr_256((uint16_t*)fb, dup16(dup8(BG_COLOR)), SCREEN_WIDTH * SCREEN_HEIGHT);
      vtick();
      render_logo(fb);
    }
    vtick();
    selbarpos = NOSELBAR;
    selbar_direct = false;
    anim_el = MIN(vframes - animf, 6);
    animf = vframes;
    if (submenu != lastsub)
      bar16 = csel16 = cscr16 = -1;      // (a new page: no gliding from the previous one)
    lastsub = submenu;

    // Render the current menu
    menudata[submenu].draw_fn(fb, framen);

    // Render Popup message if available
    if (popup.msg)
      draw_popup(fb);

    // Process input
    uint16_t k = ~REG_KEYINPUT;
    uint16_t pressed = k & ~pk;
    // Holding a direction repeats it (timed in frames, whatever long the rendering takes)
    vtick();
    const unsigned elapsed = vframes - lastf;
    lastf = vframes;
    bool repeated = false;
    if ((k & DIR_KEYS) && (k & DIR_KEYS) == (pk & DIR_KEYS)) {
      hold += elapsed;
      if (hold >= next_rep) {
        pressed |= k & DIR_KEYS;
        repeated = true;
        next_rep = hold + REPEAT_RATE;
      }
    } else {
      hold = 0;
      // (a picture at original size keeps moving while the key is held, with no first wait)
      next_rep = (submenu == MenuImage && img_zoom) ? REPEAT_RATE : REPEAT_DELAY;
    }
    pk = k;
    if (popup.msg) {
      if (pressed & (KEY_BUTTA | KEY_BUTTB)) {
        void (*cb)() = popup.opt ? popup.callback : NULL;
        memset(&popup, 0, sizeof(popup));

        if ((pressed & KEY_BUTTA) && cb) {
          set_supercard_mode(MAPPED_SDRAM, true, true);
          cb();
          set_supercard_mode(MAPPED_SDRAM, true, false);
        }
      }
      else if (!repeated && (pressed & (KEY_BUTTLEFT | KEY_BUTTRIGHT)))
        popup.opt ^= 1;
    } else {
      if (pressed & KEY_BUTTB) {
        if (submenu == MenuMain)
          break;            // Back to the game
        if (submenu == MenuGuide)
          guide_close();    // (remembers the reading position)
        if (submenu == MenuImage)
          setup_menu_palette();
        submenu = 0;
        copt = 0;
      }
      else if (pressed & KEY_BUTTA) {
        unsigned cbnum = menudata[submenu].opt_count ? copt : 0;

        set_supercard_mode(MAPPED_SDRAM, true, true);
        const menu_action_fn cb = menudata[submenu].actions[cbnum];
        bool retn = cb ? cb() : false;
        set_supercard_mode(MAPPED_SDRAM, true, false);
        if (retn)
          break;
      }
      else {
        unsigned dec_but = menudata[submenu].vertical ? KEY_BUTTUP   : KEY_BUTTLEFT;
        unsigned inc_but = menudata[submenu].vertical ? KEY_BUTTDOWN : KEY_BUTTRIGHT;
        unsigned opcnt = menudata[submenu].opt_count ?: menudata[submenu].optcnt_cb();
        // Wraps around at the ends, but not while the key is held (repeating)
        if (pressed & dec_but) {
          if (!repeated || copt > 0)
            copt = (copt + opcnt - 1) % opcnt;
          franim = 0;
        }
        else if (pressed & inc_but) {
          if (!repeated || copt + 1 < opcnt)
            copt = (copt + 1) % opcnt;
          franim = 0;
        }
        // Left/Right in a list with no use for them: a page back/forward (the whole list fits a
        // page, so it goes to the first/last row)
        else if (menudata[submenu].vertical && !menudata[submenu].key_fn &&
                 (pressed & (KEY_BUTTLEFT | KEY_BUTTRIGHT))) {
          copt = (pressed & KEY_BUTTLEFT) ? 0 : opcnt - 1;
          franim = 0;
        }
        else
          franim += animspd_lut[menu_anim_speed & 0xFF] << 2;
      }

      // Process any input if necessary
      if (menudata[submenu].key_fn)
        menudata[submenu].key_fn(pressed);
    }

    // Wait for VBlank (with some leeway)
    while ((REG_VCOUNT & ~7) != 160)
      vtick();
    // Update OAM
    // Selection bar: left end, 13 middle pieces, right end (overlaps the last middle piece)
    unsigned bary = NOSELBAR;
    if (selbarpos == NOSELBAR)
      bar16 = -1;
    else {
      if (selbar_direct)
        bar16 = selbarpos * 16;
      else
        glide_step(&bar16, selbarpos * 16);
      bary = (bar16 / 16 + bar_dy) & 0xFF;
    }
    for (unsigned i = 0; i < 15; i++) {
      const unsigned piece = i == 0 ? 1 : i == 14 ? 2 : 0;
      const unsigned x = i == 14 ? BAR_X1 - 16 : BAR_X0 + i * 16;
      MEM_OAM[i*4+0] = bary | 0x2000 | 0x0400;   // Use 256 entries palette + transparency
      MEM_OAM[i*4+1] = x | 0x4000;               // Size 16x16
      MEM_OAM[i*4+2] = 512 + piece * 8;          // OBJ numbers start at 512 for Mode 4
    }
    MEM_OAM[15*4+0] = 0x0200;                    // Unused piece: hidden

    // Flip frame
    REG_DISPCNT = (REG_DISPCNT & ~0x10) | 0x1400 | (framen << 4);
    img_regs();

    if (ss_busy && ss_shown) {
      ss_shown = false;
      set_supercard_mode(MAPPED_SDRAM, true, true);
      ss_run();
      set_supercard_mode(MAPPED_SDRAM, true, false);
    }

    if (pt_pending) {
      pt_pending = false;
      set_supercard_mode(MAPPED_SDRAM, true, true);
      play_secs = playtime_add(playtime_key(guide_file), pt_secs);
      set_supercard_mode(MAPPED_SDRAM, true, false);
    }
  }

  // Unmount the device, ensure everything is in order
  set_supercard_mode(MAPPED_SDRAM, true, true);
  f_unmount("0:");
  set_supercard_mode(MAPPED_SDRAM, true, false);

  if (cheat_base_addr)
    *use_cheats_hook = update_cheat_table();
}

