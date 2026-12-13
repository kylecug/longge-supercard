/*
 * Longge SC rescue loader (second stage).
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 */

// Runs from EWRAM, copied there by stage0.S (the first 128KiB of the flash, which normal firmware
// updates never touch) when L is held at boot or when the main firmware is incomplete.
// It flashes /longge-rescue.fw (a full Longge SC image with this loader in front) from the SD card
// root, keeping its own sector: only the main firmware (from 128KiB on) is erased and written, and
// its header goes last, so an interrupted write still lands here at the next boot.
//
// It is kept small and self contained: no fonts (texts are pre-rendered by tools/rescue-text.c),
// no interrupts, a mode 3 screen.

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "gbahw.h"
#include "supercard_driver.h"
#include "flash.h"
#include "sha256.h"
#include "fatfs/ff.h"
#include "autogen/rescue_text.h"

#define MAIN_OFF        0x20000
#define FW_MAX_SIZE     (FW_MAX_SIZE_KB * 1024)
#define RESCUE_FN       "0:/longge-rescue.fw"
// Where the file is loaded (SDRAM). Not at the start: when this image was chain-loaded the SDRAM
// start holds it (and its main firmware, that "B" boots).
#define LOAD_ADDR       0x08800000
#define LOAD_PTR        ((uint8_t*)LOAD_ADDR)

#define HDR_SIZE_OFF    0xCC
#define HDR_LG_OFF      0xD8
#define HDR_RC_OFF      0xDC
#define HDR_CHK_OFF     0xE0
#define HDR_MAGIC_OFF   0xF0

// Needed by the SD driver
bool isgba = true;
bool slowsd = true;
t_flash_info flashinfo;

#define REG_TM2D_       (*((volatile uint16_t *) 0x04000108))
#define REG_TM2CNT_     (*((volatile uint16_t *) 0x0400010A))
#define REG_TM3D_       (*((volatile uint16_t *) 0x0400010C))
#define REG_TM3CNT_     (*((volatile uint16_t *) 0x0400010E))

// Milliseconds since start (timers 2 and 3 cascaded, 16384 ticks a second), used by flash.c
uint32_t systime() {
  uint16_t hi, lo;
  do {
    hi = REG_TM3D_;
    lo = REG_TM2D_;
  } while (hi != REG_TM3D_);
  uint32_t ticks = (hi << 16) | lo;
  return (uint32_t)(((uint64_t)ticks * 1000) >> 14);
}

void wait_ms(unsigned ms) {
  uint32_t t = systime() + ms + 1;
  while (systime() < t);
}

void memcpy32(void *restrict dst, const void *restrict src, unsigned count) {
  uint32_t *d = (uint32_t*)dst;
  const uint32_t *s = (const uint32_t*)src;
  for (unsigned i = 0; i < count; i += 4)
    *d++ = *s++;
}

void dma_memcpy32(volatile void *dst, const void *src, uint16_t count) {
  // (flash.c uses it on small buffers, no need for the DMA)
  volatile uint32_t *d = (volatile uint32_t*)dst;
  const uint32_t *s = (const uint32_t*)src;
  while (count--)
    *d++ = *s++;
}

// Screen (mode 3)
#define VRAM          ((volatile uint16_t*)0x06000000)
#define RGB(r, g, b)  ((r) | ((g) << 5) | ((b) << 10))
#define COL_BG        RGB(2, 3, 7)
#define COL_BAR       RGB(4, 8, 18)
#define COL_TXT       RGB(31, 31, 31)
#define COL_DIM       RGB(20, 22, 25)
#define COL_OK        RGB(12, 31, 12)
#define COL_ERR       RGB(31, 10, 8)
#define COL_WARN      RGB(31, 26, 8)
#define COL_PBG       RGB(6, 7, 12)
#define COL_PFG       RGB(31, 14, 6)

#define LINE_H        16

static void fill_rect(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c) {
  for (unsigned j = y; j < y + h && j < 160; j++)
    for (unsigned i = x; i < x + w && i < 240; i++)
      VRAM[j * 240 + i] = c;
}

static void clear_line(unsigned y) {
  fill_rect(0, y, 240, LINE_H, COL_BG);
}

// When set, the drawing functions only measure (they return the x after the text)
static bool measuring;

// Draws a pre-rendered text, returns the x after it
static unsigned draw_rt(unsigned x, unsigned y, unsigned id, uint16_t color) {
  if (measuring)
    return x + rt_off[id + 1] - rt_off[id];
  for (unsigned c = rt_off[id]; c < rt_off[id + 1] && x < 240; c++, x++) {
    uint16_t bits = rt_cols[c];
    for (unsigned r = 0; r < 16; r++)
      if (bits & (1 << r))
        VRAM[(y + r) * 240 + x] = color;
  }
  return x;
}

static unsigned rt_width(unsigned id) {
  return rt_off[id + 1] - rt_off[id];
}

static void draw_rt_center(unsigned y, unsigned id, uint16_t color) {
  unsigned w = rt_width(id);
  draw_rt(w < 240 ? (240 - w) / 2 : 0, y, id, color);
}

// Number with thousands separators ("1,123")
static unsigned draw_num(unsigned x, unsigned y, unsigned n, bool commas, uint16_t color) {
  char tmp[12];
  unsigned l = 0;
  do {
    tmp[l++] = n % 10;
    n /= 10;
  } while (n);
  while (l--) {
    x = draw_rt(x, y, RT_D0 + tmp[l], color) + 1;
    if (commas && l && (l % 3) == 0)
      x = draw_rt(x, y, RT_COMMA, color) + 1;
  }
  return x;
}

// Keys
static uint16_t keys_prev = 0x3FF;
static void wait_vblank() {
  while (REG_VCOUNT >= 160);
  while (REG_VCOUNT < 160);
}

static unsigned keys_pressed() {
  uint16_t k = ~REG_KEYINPUT & 0x3FF;
  uint16_t newk = k & ~keys_prev;
  keys_prev = k;
  return newk;
}

static unsigned wait_key(unsigned mask) {
  while (1) {
    wait_vblank();
    unsigned k = keys_pressed() & mask;
    if (k)
      return k;
  }
}

// Screen layout
#define Y_TITLE     2
#define Y_WHY       22
#define Y_MSG1      44
#define Y_MSG2      62
#define Y_STEP      84
#define Y_BAR       104
#define Y_NUMS      114
#define Y_HINT1     128
#define Y_HINT2     144

#define BAR_X       20
#define BAR_W       200
#define BAR_H       8

static void draw_frame(unsigned why) {
  fill_rect(0, 0, 240, 160, COL_BG);
  fill_rect(0, 0, 240, 18, COL_BAR);
  draw_rt_center(Y_TITLE, RT_TITLE, COL_TXT);
  draw_rt_center(Y_WHY, why == 1 ? RT_WHY_KEY : RT_WHY_BAD, COL_DIM);
}

static void clear_body() {
  fill_rect(0, Y_MSG1, 240, 160 - Y_MSG1, COL_BG);
}

static void msg(unsigned y, unsigned id, uint16_t color) {
  clear_line(y);
  draw_rt_center(y, id, color);
}

// Progress: "第 n/5 步：<name>", a bar and "done K / total K"
static unsigned cur_step;
static uint32_t cur_total, last_px;

static void step_start(unsigned step, uint32_t total) {
  cur_step = step;
  cur_total = total;
  last_px = ~0U;
  fill_rect(0, Y_STEP, 240, Y_HINT1 - Y_STEP, COL_BG);
  // "第 n/5 步：name", centered (measured first)
  unsigned x = 0;
  for (unsigned pass = 0; pass < 2; pass++) {
    measuring = !pass;
    unsigned x0 = pass ? (240 - x) / 2 : 0;
    x = draw_rt(x0, Y_STEP, RT_STEP_PRE, COL_TXT) + 4;
    x = draw_rt(x, Y_STEP, RT_D0 + step, COL_TXT) + 1;
    x = draw_rt(x, Y_STEP, RT_STEP_POST, COL_TXT) + 6;
    x = draw_rt(x, Y_STEP, RT_STEP1 + step - 1, COL_WARN) - x0;
  }
  measuring = false;
  fill_rect(BAR_X - 1, Y_BAR - 1, BAR_W + 2, BAR_H + 2, COL_DIM);
  fill_rect(BAR_X, Y_BAR, BAR_W, BAR_H, COL_PBG);
}

static void step_progress(uint32_t done) {
  if (done > cur_total)
    done = cur_total;
  unsigned px = cur_total ? (unsigned)(((uint64_t)done * BAR_W) / cur_total) : BAR_W;
  if (px == last_px && done != cur_total)
    return;
  last_px = px;
  fill_rect(BAR_X, Y_BAR, px, BAR_H, COL_PFG);
  unsigned dk = done == cur_total ? (cur_total + 1023) / 1024 : done / 1024;
  unsigned tk = (cur_total + 1023) / 1024;
  fill_rect(0, Y_NUMS, 240, LINE_H, COL_BG);
  // "1,123K / 1,662K", centered (measured first)
  unsigned x = 0;
  for (unsigned pass = 0; pass < 2; pass++) {
    measuring = !pass;
    unsigned x0 = pass ? (240 - x) / 2 : 0;
    x = draw_num(x0, Y_NUMS, dk, true, COL_TXT);
    x = draw_rt(x, Y_NUMS, RT_K, COL_TXT);
    x = draw_rt(x, Y_NUMS, RT_SLASH, COL_DIM) + 4;
    x = draw_num(x, Y_NUMS, tk, true, COL_TXT);
    x = draw_rt(x, Y_NUMS, RT_K, COL_TXT) - x0;
  }
  measuring = false;
}

static uint32_t rd32(const uint8_t *p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

static const char hdr_magic[16] = "SUPERFW~DAVIDGF";

// Header checks of the file (whole image + the main firmware inside)
static unsigned check_headers(const uint8_t *h, const uint8_t *mh, uint32_t fsize) {
  if (memcmp(&h[HDR_MAGIC_OFF], hdr_magic, 16) || (rd32(&h[HDR_RC_OFF]) >> 16) != 0x5243 ||
      (rd32(&h[HDR_LG_OFF]) >> 16) != 0x4C47 || memcmp(&mh[HDR_MAGIC_OFF], hdr_magic, 16))
    return RT_ERR_TYPE;
  if (!validate_superfw_variant(h) || !validate_superfw_variant(mh))
    return RT_ERR_VAR;
  // (the main firmware may be followed by padding)
  uint32_t msize = rd32(&mh[HDR_SIZE_OFF]);
  if (rd32(&h[HDR_SIZE_OFF]) != fsize || msize < 1024 || msize > fsize - MAIN_OFF || (msize & 511))
    return RT_ERR_SIZE;
  return 0;
}

// Same as validate_superfw_checksum (flash.c), with progress
static bool check_sum(const uint8_t *fw, uint32_t fsize) {
  uint8_t hash[32] = {0};
  SHA256_State st;
  sha256_init(&st);
  sha256_transform(&st, fw, HDR_CHK_OFF);
  sha256_transform(&st, hash, 16);
  for (uint32_t off = HDR_MAGIC_OFF; off < fsize; ) {
    uint32_t n = fsize - off < 16*1024 ? fsize - off : 16*1024;
    sha256_transform(&st, &fw[off], n);
    off += n;
    step_progress(off);
  }
  sha256_finalize(&st, hash);
  return !memcmp(&fw[HDR_CHK_OFF], hash, 16);
}

static FATFS sdfs;
static FIL fd;
static uint32_t rdbuf[32*1024 / 4];

// Reads the file to SDRAM. Returns an error text or 0.
static unsigned load_file(uint32_t fsize) {
  if (f_lseek(&fd, 0) != FR_OK)
    return RT_ERR_READ;
  for (uint32_t off = 0; off < fsize; ) {
    UINT rd;
    uint32_t n = fsize - off < sizeof(rdbuf) ? fsize - off : sizeof(rdbuf);
    if (f_read(&fd, rdbuf, n, &rd) != FR_OK || rd != n)
      return RT_ERR_READ;
    set_supercard_mode(MAPPED_SDRAM, true, true);
    memcpy32(&LOAD_PTR[off], rdbuf, (n + 3) & ~3U);
    off += n;
    step_progress(off);
  }
  return 0;
}

// Writes the main firmware (msize bytes at 128KiB in the loaded file)
static unsigned flash_main(uint32_t msize) {
  const uint32_t base = 0x08000000 + MAIN_OFF;
  const unsigned nsect = (msize + flashinfo.blksize - 1) / flashinfo.blksize;

  // 3: erase (only from 128KiB on, this loader stays)
  step_start(3, nsect * flashinfo.blksize);
  for (unsigned i = 0; i < nsect; i++) {
    if (!flash_erase_sector(base + i * flashinfo.blksize))
      return RT_ERR_ERASE;
    step_progress((i + 1) * flashinfo.blksize);
  }

  // 4: write, the header (first 512 bytes) last
  step_start(4, msize);
  const unsigned chunk = 32*1024;
  for (uint32_t off = 512; off < msize; ) {
    uint32_t n = msize - off < chunk ? msize - off : chunk;
    bool ok = flashinfo.blkwrite ?
      flash_program_buffered(base + off, &LOAD_PTR[MAIN_OFF + off], n, flashinfo.blkwrite) :
      flash_program(base + off, &LOAD_PTR[MAIN_OFF + off], n);
    if (!ok)
      return RT_ERR_PROG;
    off += n;
    step_progress(off - 512);
  }
  bool ok = flashinfo.blkwrite ?
    flash_program_buffered(base, &LOAD_PTR[MAIN_OFF], 512, flashinfo.blkwrite) :
    flash_program(base, &LOAD_PTR[MAIN_OFF], 512);
  if (!ok)
    return RT_ERR_PROG;
  step_progress(msize);

  // 5: verify
  step_start(5, msize);
  for (uint32_t off = 0; off < msize; ) {
    uint32_t n = msize - off < 64*1024 ? msize - off : 64*1024;
    if (!flash_verify(base + off, &LOAD_PTR[MAIN_OFF + off], n))
      return RT_ERR_VERIFY;
    off += n;
    step_progress(off);
  }
  return 0;
}

static void boot_main(unsigned bootmode) {
  // As left by stage0: flash (4) or SDRAM (5, chain-loaded)
  write_supercard_mode(bootmode);
  ((void (*)(void))(0x08000000 + MAIN_OFF))();
}

static void reboot_flash() {
  // Boot from the flash, through stage0 (BIOS soft reset to the ROM)
  set_supercard_mode(MAPPED_FIRMWARE, false, false);
  *(volatile uint8_t*)0x03007FFA = 0;
  asm volatile("swi 0x00" ::: "memory");
  while (1);
}

// Shows an error and waits: A retries, B boots the main firmware (when it is there)
static bool error_wait(unsigned id, bool show_failed, bool main_ok) {
  msg(Y_MSG1, id, COL_ERR);
  if (show_failed)
    msg(Y_MSG2, RT_FAILED, COL_WARN);
  msg(Y_HINT1, RT_RETRY, COL_TXT);
  if (main_ok)
    msg(Y_HINT2, RT_ASK_MAIN, COL_DIM);
  return wait_key(KEY_BUTTA | (main_ok ? KEY_BUTTB : 0)) == KEY_BUTTA;
}

void rescue_main(unsigned why, unsigned bootmode) {
  REG_IME = 0;
  REG_TM2CNT_ = 0;
  REG_TM3CNT_ = 0;
  REG_TM2D_ = 0;
  REG_TM3D_ = 0;
  REG_TM3CNT_ = 0x84;        // Cascade, enabled
  REG_TM2CNT_ = 0x83;        // 1/1024 prescaler, enabled

  // Main firmware there? (stage0 left the image mapped)
  bool main_ok = !memcmp((const void*)(0x08000000 + MAIN_OFF + HDR_MAGIC_OFF), hdr_magic, 16);

  REG_DISPCNT = 0x0403;      // Mode 3, BG2
  keys_prev = ~REG_KEYINPUT & 0x3FF;   // (L is likely still held)

  while (1) {
    draw_frame(why);
    msg(Y_MSG1, RT_SDINIT, COL_TXT);

    t_card_info info;
    set_supercard_mode(MAPPED_SDRAM, true, true);
    if (sdcard_init(&info)) {
      if (error_wait(RT_ERR_SD, false, main_ok)) continue;
      break;
    }
    if (f_mount(&sdfs, "0:", 1) != FR_OK) {
      if (error_wait(RT_ERR_FAT, false, main_ok)) continue;
      break;
    }
    if (f_open(&fd, RESCUE_FN, FA_READ) != FR_OK) {
      if (error_wait(RT_ERR_NOFILE, false, main_ok)) continue;
      break;
    }
    uint32_t fsize = f_size(&fd);
    if (fsize < MAIN_OFF + 1024 || fsize > FW_MAX_SIZE || (fsize & 511)) {
      f_close(&fd);
      if (error_wait(RT_ERR_SIZE, false, main_ok)) continue;
      break;
    }

    // Both headers
    UINT rd;
    static uint8_t hdr[512], mhdr[512];
    unsigned err = 0;
    if (f_read(&fd, hdr, 512, &rd) != FR_OK || rd != 512 ||
        f_lseek(&fd, MAIN_OFF) != FR_OK ||
        f_read(&fd, mhdr, 512, &rd) != FR_OK || rd != 512)
      err = RT_ERR_READ;
    if (!err)
      err = check_headers(hdr, mhdr, fsize);
    // The flash must allow erasing from 128KiB on without touching this sector
    if (!err) {
      flash_identify(&flashinfo);
      #ifdef EMU_SD
      // (test build: the emulator has no CFI flash, pretend the SuperChis one to test the screens)
      flashinfo = (t_flash_info){ 0x0089227e, 128 << 20, 1, 128 << 10, 1024, 0 };
      #endif
      if (!flashinfo.size || !flashinfo.blksize || flashinfo.blksize > MAIN_OFF ||
          (MAIN_OFF % flashinfo.blksize) || flashinfo.size < FW_MAX_SIZE)
        err = RT_ERR_FLASH;
    }
    if (err) {
      f_close(&fd);
      if (error_wait(err, false, main_ok)) continue;
      break;
    }

    // Found: show its version and size, ask
    clear_body();
    msg(Y_MSG1, RT_FOUND, COL_OK);
    clear_line(Y_MSG2);
    {
      // "Longge SC v0.59   大小 1,761K", centered (measured first)
      unsigned lgver = rd32(&hdr[HDR_LG_OFF]) & 0xFFFF;
      unsigned x = 0;
      for (unsigned pass = 0; pass < 2; pass++) {
        measuring = !pass;
        unsigned x0 = pass ? (240 - x) / 2 : 0;
        x = draw_rt(x0, Y_MSG2, RT_VERPRE, COL_TXT) + 1;
        x = draw_num(x, Y_MSG2, lgver, false, COL_TXT) + 10;
        x = draw_rt(x, Y_MSG2, RT_SIZE, COL_DIM) + 4;
        x = draw_num(x, Y_MSG2, (fsize + 1023) / 1024, true, COL_TXT);
        x = draw_rt(x, Y_MSG2, RT_K, COL_TXT) - x0;
      }
      measuring = false;
    }
    msg(Y_STEP, RT_WARN, COL_WARN);
    msg(Y_STEP + LINE_H, RT_KEEP, COL_DIM);
    msg(Y_HINT1, RT_ASK_GO, COL_TXT);
    if (main_ok)
      msg(Y_HINT2, RT_ASK_MAIN, COL_DIM);

    if (wait_key(KEY_BUTTA | (main_ok ? KEY_BUTTB : 0)) != KEY_BUTTA) {
      f_close(&fd);
      break;
    }

    // Go: 1 read, 2 check, 3 erase, 4 write, 5 verify
    clear_line(Y_HINT1);
    clear_line(Y_HINT2);
    msg(Y_HINT2, RT_WARN, COL_WARN);
    step_start(1, fsize);
    err = load_file(fsize);
    f_close(&fd);
    if (!err) {
      step_start(2, fsize);
      set_supercard_mode(MAPPED_SDRAM, true, true);
      if (!check_sum(LOAD_PTR, fsize))
        err = RT_ERR_CHK;
    }
    bool flashed = false;
    if (!err) {
      flashed = true;
      err = flash_main(rd32(&mhdr[HDR_SIZE_OFF]));
    }
    if (err) {
      // A failed write leaves no main firmware header: B is not offered then
      if (flashed)
        main_ok = false;
      clear_line(Y_HINT2);
      if (error_wait(err, flashed, main_ok)) continue;
      break;
    }

    clear_line(Y_HINT2);
    msg(Y_MSG1, RT_DONE, COL_OK);
    clear_line(Y_MSG2);
    clear_line(Y_HINT1);
    wait_key(KEY_BUTTA);
    reboot_flash();
  }

  // B: boot the main firmware as it is
  REG_DISPCNT = 0x0080;      // Forced blank while it starts
  boot_main(bootmode);
}
