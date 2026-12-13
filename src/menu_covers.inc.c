// Fork: the cover grid. A full screen page (bitmap mode) with the covers of the current game tab,
// four by two a page. The thumbnails are made between frames (one at a time, the page on screen
// first) and kept in a ring cache in the SDRAM; their colors go through the color cube of the
// picture viewer (the palette of the menu is put back when the grid closes).
// In the file browser the folders are in the grid too: A opens them, B goes back up (to the
// folder the grid was opened in, then B closes the grid).

#define CV_COLS     4
#define CV_ROWS     2
#define CV_PAGE     (CV_COLS * CV_ROWS)
#define CV_CW       60                       // Cell size
#define CV_CH       64
#define CV_TOP      16                       // First row of cells (below the title bar)
#define CV_TX       ((CV_CW - CV_TW) / 2)    // Thumbnail in the cell
#define CV_TY       ((CV_CH - CV_TW) / 2)
#define CV_BAR_Y    (CV_TOP + CV_ROWS * CV_CH)

static struct {
  uint8_t tab;                  // Game tab the grid shows
  uint8_t depth;                // File browser: folder depth when the grid was opened
  int sel;                      // Selected item
  uint16_t tag[CV_SLOTS];       // Item + 1 that a cache slot holds (0: none)
  uint8_t state[CV_SLOTS];      // 1: picture, 2: no picture (the label is drawn instead)
  char label[CV_SLOTS][6];
} cg __attribute__((section(".ewram")));

static void keypress_menu_recent(unsigned newkeys);
static void keypress_menu_browse(unsigned newkeys);
int movedir_up();

SIZE_OPT static int cg_count(void) {
  switch (cg.tab) {
  case MENUTAB_RECENT:    return smenu.recent.maxentries;
  case MENUTAB_FAVS:      return fav_cnt;
  case MENUTAB_ROMBROWSE: return smenu.browser.dispentries;
  }
  return 0;
}

// Path of an item. False if it is not a file on the SD card (a game in the NOR flash).
SIZE_OPT static bool cg_path(int i, char *out, bool *isdir) {
  *isdir = false;
  out[0] = 0;
  switch (cg.tab) {
  case MENUTAB_RECENT: {
    const t_rentry *e = &sdr_state->rentries[i];
    strncpy(out, e->fpath, MAX_FN_LEN - 1);
    out[MAX_FN_LEN - 1] = 0;
    #ifdef SUPPORT_NORGAMES
    if (e->flags & FLAG_RECENT_NOR)
      return false;
    #endif
    return true;
  }
  case MENUTAB_FAVS:
    strcpy(out, XA->favs[i].path);
    return true;
  case MENUTAB_ROMBROWSE: {
    const t_centry *e = sdr_state->filefilter[i];
    npf_snprintf(out, MAX_FN_LEN, "%s%s", smenu.browser.cpath, e->fname);
    *isdir = e->isdir;
    return true;
  }
  }
  return false;
}

SIZE_OPT static unsigned cg_depth(void) {
  unsigned d = 0;
  for (const char *p = smenu.browser.cpath; *p; p++)
    d += *p == '/';
  return d;
}

SIZE_OPT static int cg_tab_sel(void) {
  switch (cg.tab) {
  case MENUTAB_RECENT:    return smenu.recent.selector;
  case MENUTAB_FAVS:      return favm.selector - 1;
  case MENUTAB_ROMBROWSE: return smenu.browser.selector;
  }
  return 0;
}

SIZE_OPT static void cg_place(int *sel, int *off, int rows, int v) {
  *sel = v;
  if (v < *off)
    *off = v;
  else if (v >= *off + rows)
    *off = v - rows + 1;
}

// The list of the tab follows the grid (it shows the same game when the grid closes).
SIZE_OPT static void cg_sync_tab(void) {
  switch (cg.tab) {
  case MENUTAB_RECENT:    cg_place(&smenu.recent.selector, &smenu.recent.seloff, RECENT_ROWS, cg.sel); break;
  case MENUTAB_FAVS:      cg_place(&favm.selector, &favm.seloff, RECENT_ROWS, cg.sel + 1); break;
  case MENUTAB_ROMBROWSE: cg_place(&smenu.browser.selector, &smenu.browser.seloff, BROWSER_ROWS, cg.sel); break;
  }
  listanim[cg.tab].valid = false;
}

// The list changed: the cached thumbnails belong to other items now.
SIZE_OPT static void cg_reset(void) {
  memset(cg.tag, 0, sizeof(cg.tag));
  const int cnt = cg_count();
  cg.sel = MAX(0, MIN(cg.sel, cnt - 1));
}

SIZE_OPT static void covers_open(void) {
  const unsigned t = smenu.menu_tab;
  if (t != MENUTAB_RECENT && t != MENUTAB_FAVS && t != MENUTAB_ROMBROWSE) {
    spop.alert_msg = msgs[lang_id][MSG_COVERS_TAB];
    return;
  }
  cg.tab = t;
  if (!cg_count()) {
    spop.alert_msg = msgs[lang_id][MSG_COVERS_EMPTY];
    return;
  }
  cg.depth = cg_depth();
  cg.sel = cg_tab_sel();
  cg_reset();

  // The color cube of the picture viewer (the menu palette is kept where the viewer keeps it)
  txt_mem(true);
  for (unsigned i = IMG_PAL0; i <= IMG_BORDER; i++)
    IMG_SAVED[i] = MEM_PALETTE[i];
  txt_mem(false);
  for (unsigned i = 0; i < 216; i++)
    MEM_PALETTE[IMG_PAL0 + i] = fade_buf[IMG_PAL0 + i] =
      ((i / 36) * 31 + 2) / 5 | ((i / 6 % 6) * 31 + 2) / 5 << 5 | ((i % 6) * 31 + 2) / 5 << 10;
  spop.pop_num = POPUP_COVERS;
  spop.anim = 0;
}

SIZE_OPT static void covers_close(void) {
  txt_mem(true);
  for (unsigned i = IMG_PAL0; i <= IMG_BORDER; i++)
    MEM_PALETTE[i] = fade_buf[i] = IMG_SAVED[i];
  txt_mem(false);
  spop.pop_num = POPUP_NONE;
  cg_sync_tab();
  // art_pix was used to read the covers: the side panel looks its picture up again
  art.loaded = art.resolved = false;
  art.key = ~0U;
}

// Makes the thumbnail of an item: its cover (or the picture of its system), scaled to fit the
// square (averaging the pixels), dithered to the color cube.
static void cg_make(int i) {
  const unsigned slot = i % CV_SLOTS;
  char path[MAX_FN_LEN], ap[48], code[5];
  bool isdir, transp, ok = false;
  uint8_t ver;
  uint32_t size;
  uint16_t pal[ART_MAX_COLORS];
  unsigned w, h, n;
  const bool sd = cg_path(i, path, &isdir);
  if (sd && !isdir && art_read_header(path, code, &ver, &size)) {
    npf_snprintf(ap, sizeof(ap), SUPERFW_DIR "/art/%c/%c/%c%c%c%c.img",
                 code[0], code[1], code[0], code[1], code[2], code[3]);
    ok = art_read_raw(ap, art_pix, pal, &w, &h, &n, &transp);
  }
  if (!ok) {
    npf_snprintf(ap, sizeof(ap), SUPERFW_DIR "/art/sys/%s.img",
                 art_sys(sd ? path : "x.gba", isdir, cg.label[slot]));
    ok = art_read_raw(ap, art_pix, pal, &w, &h, &n, &transp);
  }
  cg.tag[slot] = i + 1;
  cg.state[slot] = ok ? 1 : 2;
  if (!ok)
    return;

  unsigned tw, th;
  if (w >= h) {
    tw = CV_TW;
    th = MAX(1U, h * CV_TW / w);
  } else {
    th = CV_TW;
    tw = MAX(1U, w * CV_TW / h);
  }
  const unsigned ox = (CV_TW - tw) / 2, oy = (CV_TW - th) / 2;
  const unsigned bgc = MEM_PALETTE[BG_COLOR];
  uint32_t buf32[CV_TW * CV_TW / 4];
  uint8_t *buf = (uint8_t*)buf32;
  memset(buf, BG_COLOR, sizeof(buf32));
  for (unsigned y = 0; y < th; y++) {
    const unsigned sy0 = y * h / th, sy1 = MAX(sy0 + 1, (y + 1) * h / th);
    for (unsigned x = 0; x < tw; x++) {
      const unsigned sx0 = x * w / tw, sx1 = MAX(sx0 + 1, (x + 1) * w / tw);
      unsigned r = 0, g = 0, b = 0, cnt = 0, clear = 0;
      for (unsigned sy = sy0; sy < sy1; sy++)
        for (unsigned sx = sx0; sx < sx1; sx++) {
          const unsigned v = art_pix[sy * w + sx];
          unsigned c;
          if (transp && !v) {
            c = bgc;
            clear++;
          } else
            c = v < n ? pal[v] : 0;
          r += c & 31;
          g += (c >> 5) & 31;
          b += (c >> 10) & 31;
          cnt++;
        }
      buf[(oy + y) * CV_TW + ox + x] = clear == cnt ? BG_COLOR :
        img_dith((r / cnt) | (g / cnt) << 5 | (b / cnt) << 10, x, y);
    }
  }
  dma_memcpy16(XA->cthumb[slot], buf, sizeof(buf32) / 2);
}

// Makes one missing thumbnail: of the page on screen, then the next one, then the one before.
SIZE_OPT static bool covers_background(void) {
  if (spop.pop_num != POPUP_COVERS || spop.qpop.message || spop.alert_msg)
    return false;
  if (curr_pressed_keys() & keyrep)       // (moving around stays smooth)
    return false;
  const int cnt = cg_count(), p0 = cg.sel / CV_PAGE * CV_PAGE;
  static const int8_t order[] = { 0, CV_PAGE, -CV_PAGE };
  for (unsigned o = 0; o < sizeof(order); o++)
    for (int i = p0 + order[o]; i < p0 + order[o] + CV_PAGE; i++)
      if (i >= 0 && i < cnt && cg.tag[i % CV_SLOTS] != i + 1) {
        cg_make(i);
        return !o;
      }
  return false;
}

// Name of an item without the folder and the extension (folders keep theirs).
SIZE_OPT static void cg_name(const char *path, bool isdir, char *out) {
  strcpy(out, file_basename(path));
  char *dot = isdir ? NULL : strrchr(out, '.');
  if (dot && dot != out)
    *dot = 0;
}

SIZE_OPT static void render_covers(volatile uint8_t *frame) {
  const int cnt = cg_count();
  const int p0 = cg.sel / CV_PAGE * CV_PAGE;
  clip_y0 = 0;
  clip_y1 = SCREEN_HEIGHT;
  dma_memset16(&frame[0], dup8(FG_COLOR), SCREEN_WIDTH * CV_TOP / 2);
  dma_memset16(&frame[CV_TOP * SCREEN_WIDTH], dup8(BG_COLOR), SCREEN_WIDTH * (CV_BAR_Y - CV_TOP) / 2);
  dma_memset16(&frame[CV_BAR_Y * SCREEN_WIDTH], dup8(FG_COLOR), SCREEN_WIDTH * (SCREEN_HEIGHT - CV_BAR_Y) / 2);

  // Title bar: the tab (the folder in the file browser) and the page
  char pg[16];
  npf_snprintf(pg, sizeof(pg), "%d/%d", p0 / CV_PAGE + 1, (cnt + CV_PAGE - 1) / CV_PAGE);
  const unsigned pw = font_width(pg) + 8;
  draw_rightj_text(pg, frame, SCREEN_WIDTH - 4, 0);
  if (cg.tab == MENUTAB_ROMBROWSE)
    draw_text_leftovf(smenu.browser.cpath, frame, 4, 0, SCREEN_WIDTH - 8 - pw);
  else
    draw_text_ovf(msgs[lang_id][game_tab_names[cg.tab]], frame, 4, 0, SCREEN_WIDTH - 8 - pw);

  char path[MAX_FN_LEN];
  bool isdir;
  for (int k = 0; k < CV_PAGE && p0 + k < cnt; k++) {
    const int i = p0 + k;
    const unsigned slot = i % CV_SLOTS;
    const int cx = (k % CV_COLS) * CV_CW, cy = CV_TOP + (k / CV_COLS) * CV_CH;
    const int tx = cx + CV_TX, ty = cy + CV_TY;
    if (i == cg.sel)
      round_box(frame, tx - 4, tx + CV_TW + 4, ty - 4, ty + CV_TW + 4, HI_COLOR, -1);
    if (cg.tag[slot] == i + 1 && cg.state[slot] == 1) {
      for (int r = 0; r < CV_TW; r++)
        dma_memcpy16(&frame[(ty + r) * SCREEN_WIDTH + tx], &XA->cthumb[slot][r * CV_TW], CV_TW / 2);
    } else {
      round_box(frame, tx, tx + CV_TW, ty, ty + CV_TW, FG_COLOR, -1);
      if (cg.tag[slot] == i + 1)
        draw_central_text(cg.label[slot], frame, tx + CV_TW / 2, ty + CV_TW / 2 - 8);
    }
    // Starred games get a mark in the corner (all the games of the favorites tab are)
    if (cg.tab != MENUTAB_FAVS && cg_path(i, path, &isdir) && !isdir && fav_find(path) >= 0) {
      for (int r = 0; r < 12; r++) {          // (a folded corner)
        span8(frame, ty + r, tx + CV_TW - 12 + r, tx + CV_TW, HI_COLOR);
        span8(frame, ty + r, tx + CV_TW - 13 + r, tx + CV_TW - 12 + r, FT_COLOR);
      }
    }
  }

  // Bottom bar: the name of the selected item, its play time
  if (cg.sel < cnt) {
    char name[MAX_FN_LEN], pt[16];
    const bool sd = cg_path(cg.sel, path, &isdir);
    cg_name(path, isdir, name);
    unsigned rw = 0;
    const uint32_t secs = sd && !isdir ? playtime_get(playtime_key(path)) : 0;
    if (secs) {
      fmt_playtime(pt, sizeof(pt), secs);
      rw = font_width(pt) + 8;
      draw_rightj_text(pt, frame, SCREEN_WIDTH - 4, CV_BAR_Y);
    }
    draw_text_ovf(name, frame, 4, CV_BAR_Y, SCREEN_WIDTH - 8 - rw);
  }
}

SIZE_OPT static void keypress_popup_covers(unsigned newkeys) {
  const int cnt = cg_count();
  if (!cnt) {
    covers_close();
    return;
  }
  int s = cg.sel;
  if (newkeys & KEY_BUTTLEFT)
    s = s > 0 ? s - 1 : cnt - 1;
  if (newkeys & KEY_BUTTRIGHT)
    s = s + 1 < cnt ? s + 1 : 0;
  if ((newkeys & KEY_BUTTUP) && s >= CV_COLS)
    s -= CV_COLS;
  if ((newkeys & KEY_BUTTDOWN) && s + CV_COLS < cnt)
    s += CV_COLS;
  else if ((newkeys & KEY_BUTTDOWN) && s / CV_COLS < (cnt - 1) / CV_COLS)
    s = cnt - 1;             // (the last row is not full)
  if (newkeys & KEY_BUTTL)
    s = MAX(0, (s / CV_PAGE - 1) * CV_PAGE + s % CV_PAGE);
  if (newkeys & KEY_BUTTR)
    s = MIN(cnt - 1, (s / CV_PAGE + 1) * CV_PAGE + s % CV_PAGE);
  cg.sel = s;

  char path[MAX_FN_LEN];
  bool isdir;
  const bool sd = cg_path(cg.sel, path, &isdir);
  if (newkeys & KEY_BUTTA) {
    cg_sync_tab();
    if (cg.tab == MENUTAB_ROMBROWSE && isdir) {
      keypress_menu_browse(KEY_BUTTA);     // Into the folder (the grid stays)
      cg.sel = 0;
      cg_reset();
      return;
    }
    covers_close();
    if (cg.tab == MENUTAB_RECENT)
      keypress_menu_recent(KEY_BUTTA);
    else if (cg.tab == MENUTAB_FAVS)
      keypress_menu_favs(KEY_BUTTA);
    else
      keypress_menu_browse(KEY_BUTTA);
  }
  else if (newkeys & KEY_BUTTB) {
    if (cg.tab == MENUTAB_ROMBROWSE && cg_depth() > cg.depth) {
      keypress_menu_browse(KEY_BUTTB);     // Back up (the grid stays)
      cg.sel = smenu.browser.selector;
      cg_reset();
    } else
      covers_close();
  }
  else if ((newkeys & KEY_BUTTSEL) && sd && !isdir) {
    if (cg.tab == MENUTAB_FAVS) {
      void cg_favdel_cb(bool confirm) {
        if (confirm && cg.sel < (int)fav_cnt) {
          fav_remove(cg.sel);
          if (!fav_save())
            spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
          listanim[MENUTAB_FAVS].valid = false;
          art_gen++;
          cg_reset();
          if (!fav_cnt)
            covers_close();
        }
      }
      spop.qpop.message = msgs[lang_id][MSG_Q_FAVDEL];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = cg_favdel_cb;
      spop.qpop.clear_popup_ok = false;
    } else
      fav_toggle(path);
  }
}
