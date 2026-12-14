// Fork: extra pages of the menu (included by menu.c, it uses its state and helpers).
//  - Favorites: a game tab with the starred games, and a row that picks one of them at random.
//  - Full page lists (MENUTAB_XLIST): the play time ranking and the save backups of a game.
// The rows of these lists live in the SDRAM (t_xentry), written with 16 bit stores.

void menu_render(unsigned fcnt);
void menu_flip();

#define FAV_FILE        SUPERFW_DIR "/favorites.txt"
#define PLAYNAMES_FILE  SUPERFW_DIR "/playnames.txt"

static unsigned fav_cnt;
static struct { int selector, seloff; } favm;

// Full page list state
enum { XL_STATS, XL_BAKGAMES, XL_BACKUPS, XL_NDSINFO };
static struct {
  uint8_t kind;
  uint8_t back_tab;               // Tab B goes back to
  int selector, seloff, total;
  int parent_sel;                 // Selected row of the games list (backups opened from it)
  bool from_games;                // The backups list was opened from the games list
  char templ[MAX_FN_LEN];         // Backups list: the save file name without its extension
  char foot[64];                  // Footer text
} xl __attribute__((section(".ewram")));

static uint32_t xrand(void) {
  static uint32_t s = 0x2545F491;
  s ^= frame_count;
  s ^= s << 13; s ^= s >> 17; s ^= s << 5;
  return s;
}

// Writes a row (built on the stack, the SDRAM takes no byte stores).
static void xe_put(t_xentry *dst, unsigned icon, const char *path, int name_off, const char *right, uint32_t aux) {
  t_xentry t;
  memset(&t, 0, sizeof(t));
  t.icon = icon;
  t.aux = aux;
  strncpy(t.path, path, sizeof(t.path) - 1);
  t.name_off = name_off < 0 ? (unsigned)(file_basename(t.path) - t.path) : (unsigned)name_off;
  if (right)
    strncpy(t.right, right, sizeof(t.right) - 1);
  dma_memcpy16(dst, &t, sizeof(t) / 2);
}

static void xe_right(t_xentry *dst, const char *right) {
  char tmp[16];
  memset(tmp, 0, sizeof(tmp));
  strncpy(tmp, right, sizeof(tmp) - 1);
  dma_memcpy16(dst->right, tmp, sizeof(tmp) / 2);
}

static void fmt_playtime(char *s, unsigned ml, uint32_t secs) {
  npf_snprintf(s, ml, "%luh%02lum", (unsigned long)(secs / 3600), (unsigned long)((secs / 60) % 60));
}

// Draws a row: icon, name and the right column text.
static void xe_row(volatile uint8_t *frame, const t_xentry *e, int top, bool sel, bool inside, unsigned sbw) {
  const int ty = top - lay.cell_dy;
  if (inside)
    render_icon(2, ty, e->icon);
  const unsigned rw = e->right[0] ? font_width(e->right) + 4 : 0;
  if (rw)
    draw_rightj_text(e->right, frame, SCREEN_WIDTH - 2 - sbw, ty);
  const char *name = &e->path[e->name_off];
  if (sel)
    draw_text_ovf_rotate(name, frame, 20, ty, SCREEN_WIDTH - 24 - sbw - rw, &smenu.anim_state);
  else
    draw_text_ovf(name, frame, 20, ty, SCREEN_WIDTH - 24 - sbw - rw);
}

// Reads a text file line by line (lines up to MAX_FN_LEN - 1 bytes, longer ones are cut).
static void read_lines(const char *fn, void (*cb)(const char *line, void *arg), void *arg) {
  FIL fd;
  if (FR_OK != f_open(&fd, fn, FA_READ))
    return;
  char line[MAX_FN_LEN], buf[128];
  unsigned n = 0;
  UINT rd;
  while (FR_OK == f_read(&fd, buf, sizeof(buf), &rd) && rd) {
    for (unsigned i = 0; i < rd; i++) {
      const char c = buf[i];
      if (c == '\n' || c == '\r') {
        if (n) {
          line[n] = 0;
          cb(line, arg);
          n = 0;
        }
      } else if (n < sizeof(line) - 1)
        line[n++] = c;
    }
  }
  if (n) {
    line[n] = 0;
    cb(line, arg);
  }
  f_close(&fd);
}

// ---- Favorites -------------------------------------------------------------------------------
static void fav_push(const char *p, void *arg) {
  (void)arg;
  if (fav_cnt >= FAV_MAX)
    return;
  if (!strncmp(p, FAV_NOR, FAV_NOR_LEN))    // (a game in the NOR flash)
    xe_put(&XA->favs[fav_cnt++], ICON_GBACART, p, FAV_NOR_LEN, NULL, 0);
  else
    xe_put(&XA->favs[fav_cnt++], guessicon(p), p, -1, NULL, 0);
}

static void fav_load(void) {
  fav_cnt = 0;
  read_lines(FAV_FILE, fav_push, NULL);
  listanim[MENUTAB_FAVS].valid = false;
}

static bool fav_save(void) {
  FIL fd;
  f_mkdir(SUPERFW_DIR);
  if (FR_OK != f_open(&fd, FAV_FILE, FA_WRITE | FA_CREATE_ALWAYS))
    return false;
  bool ok = true;
  for (unsigned i = 0; i < fav_cnt && ok; i++) {
    char tmp[MAX_FN_LEN + 1];
    const unsigned l = strlen(XA->favs[i].path);
    memcpy(tmp, XA->favs[i].path, l);
    tmp[l] = '\n';
    UINT wr;
    ok = FR_OK == f_write(&fd, tmp, l + 1, &wr) && wr == l + 1;
  }
  f_close(&fd);
  return ok;
}

static int fav_find(const char *p) {
  for (unsigned i = 0; i < fav_cnt; i++)
    if (!strcmp(XA->favs[i].path, p))
      return i;
  return -1;
}

static void fav_remove(unsigned i) {
  for (; i + 1 < fav_cnt; i++)
    dma_memcpy16(&XA->favs[i], &XA->favs[i + 1], sizeof(t_xentry) / 2);
  fav_cnt--;
}

// Stars or un-stars a file (shows a toast).
static void fav_toggle(const char *p) {
  const int i = fav_find(p);
  if (i >= 0)
    fav_remove(i);
  else if (fav_cnt >= FAV_MAX) {
    spop.alert_msg = msgs[lang_id][MSG_FAV_FULL];
    return;
  } else
    fav_push(p, NULL);
  if (!fav_save())
    spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
  else
    show_toast(msgs[lang_id][i >= 0 ? MSG_FAV_REMOVED : MSG_FAV_ADDED]);
  listanim[MENUTAB_FAVS].valid = false;
  art_gen++;
}

// The first row picks a game at random (when there are any).
static int fav_rows(void) {
  return fav_cnt ? fav_cnt + 1 : 0;
}

static const char *fav_sel_path(void) {
  const int s = favm.selector;
  return (s >= 1 && s <= (int)fav_cnt) ? XA->favs[s - 1].path : NULL;
}

static void fav_row(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw) {
  if (idx == 0) {
    const int ty = top - lay.cell_dy;
    if (inside)
      render_icon(2, ty, ICON_RECENT);
    draw_text_ovf(msgs[lang_id][MSG_FAV_RANDOM], frame, 20, ty, SCREEN_WIDTH - 24 - sbw);
    return;
  }
  xe_row(frame, &XA->favs[idx - 1], top, sel, inside, sbw);
}

void render_favs(volatile uint8_t *frame) {
  const int total = fav_rows();
  const char *where = NULL;
  char dir[MAX_FN_LEN];
  if (!total)
    draw_empty_state(frame, msgs[lang_id][MSG_FAV_EMPTY], msgs[lang_id][MSG_FAV_EMPTY_H]);
  else {
    render_list(frame, MENUTAB_FAVS, favm.selector, favm.seloff, total, fav_row);
    const char *p = fav_sel_path();
    if (p && !strncmp(p, FAV_NOR, FAV_NOR_LEN))
      where = "NOR";
    else if (p) {
      unsigned n = MIN((unsigned)(file_basename(p) - p), (unsigned)sizeof(dir) - 1);
      memcpy(dir, p, n);
      dir[n] = 0;
      where = dir;
    }
  }
  render_list_footer(frame, MSG_HINT_FAVS);
  render_topbar_info(frame, where);
}

static void open_path(const char *p) {
  #ifdef SUPPORT_NORGAMES
  if (!strncmp(p, FAV_NOR, FAV_NOR_LEN)) {   // A game of the NOR flash (if it is still there)
    for (unsigned i = 0; i < sdr_state->nordata.gamecnt; i++) {
      const t_flash_game_entry *fe = &sdr_state->nordata.games[i];
      if (!strcmp(p + FAV_NOR_LEN, fe->game_name)) {
        browser_open_nor(fe);
        return;
      }
    }
    spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
    return;
  }
  #endif
  FILINFO info;
  if (FR_OK == f_stat(p, &info))
    browser_open(p, info.fsize);
  else
    spop.alert_msg = msgs[lang_id][MSG_ERR_READ];
}

static void keypress_menu_favs(unsigned newkeys) {
  const int total = fav_rows();
  if (total) {
    if (newkeys & KEY_BUTTUP)
      favm.selector = MAX(0, favm.selector - 1);
    else if (newkeys & KEY_BUTTDOWN)
      favm.selector = MIN(total - 1, favm.selector + 1);
    if (newkeys & KEY_BUTTLEFT) {
      favm.selector = MAX(0, favm.selector - RECENT_ROWS);
      favm.seloff = MAX(0, favm.seloff - RECENT_ROWS);
    } else if (newkeys & KEY_BUTTRIGHT) {
      favm.selector = MIN(total - 1, favm.selector + RECENT_ROWS);
      favm.seloff = MIN(total - 1, favm.seloff + RECENT_ROWS);
    }
    if (newkeys & KEY_BUTTA) {
      if (favm.selector == 0) {
        // Random pick: the bar glides to the game and its loading window opens (B to pick again)
        unsigned r = xrand() % fav_cnt;
        if (fav_cnt > 1 && (int)r + 1 == favm.selector)
          r = (r + 1) % fav_cnt;
        favm.selector = r + 1;
        if (favm.selector >= favm.seloff + RECENT_ROWS)
          favm.seloff = favm.selector - RECENT_ROWS + 1;
        if (ui_anim && menu_ready) {          // (let the bar get there first)
          for (unsigned i = 0; i < 14; i++) {
            const unsigned f0 = frame_count;
            menu_render(1);
            menu_flip();
            while (frame_count == f0);
          }
        }
      }
      open_path(fav_sel_path());
    } else if ((newkeys & KEY_BUTTSEL) && fav_sel_path()) {
      void fav_del_cb(bool confirm) {
        if (confirm && fav_sel_path()) {
          fav_remove(favm.selector - 1);
          if (!fav_save())
            spop.alert_msg = msgs[lang_id][MSG_ERR_GENERIC];
          favm.selector = MIN(favm.selector, fav_rows() - 1);
          favm.selector = MAX(favm.selector, 0);
          listanim[MENUTAB_FAVS].valid = false;
          art_gen++;
        }
      }
      spop.qpop.message = msgs[lang_id][MSG_Q_FAVDEL];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = fav_del_cb;
      spop.qpop.clear_popup_ok = false;
    }
  }
  if (favm.selector < favm.seloff)
    favm.seloff = favm.selector;
  else if (favm.selector >= favm.seloff + RECENT_ROWS)
    favm.seloff = favm.selector - RECENT_ROWS + 1;
}

// ---- Full page lists -------------------------------------------------------------------------
static void xl_open(unsigned kind) {
  if (smenu.menu_tab != MENUTAB_XLIST)
    xl.back_tab = smenu.menu_tab;
  xl.kind = kind;
  xl.selector = xl.seloff = 0;
  smenu.menu_tab = MENUTAB_XLIST;
  listanim[MENUTAB_XLIST].valid = false;
  spop.pop_num = POPUP_NONE;
}

static void xl_close(void) {
  smenu.menu_tab = xl.back_tab;
}

// Play time ranking. The play time table only has hashes of the paths: the names come from the
// list the loader keeps (playnames.txt) and from the recent games.
typedef struct {
  uint32_t key[XLIST_MAX];
  uint32_t secs[XLIST_MAX];
  uint32_t ord[XLIST_MAX];       // Rank -> record
  uint32_t named[XLIST_MAX];     // Record has a name
} t_stats_work;

#define stw ((t_stats_work*)XA->xwork)

static void stats_name(unsigned rec, const char *path) {
  if (stw->named[rec])
    return;
  for (unsigned r = 0; r < (unsigned)xl.total; r++)
    if (stw->ord[r] == rec) {
      char tm[16];
      fmt_playtime(tm, sizeof(tm), stw->secs[rec]);
      xe_put(&XA->xl[r], guessicon(path), path, -1, tm, stw->secs[rec]);
      stw->named[rec] = 1;
      return;
    }
}

static int stats_find(uint32_t key) {
  for (unsigned i = 0; i < (unsigned)xl.total; i++)
    if (stw->key[stw->ord[i]] == key)
      return stw->ord[i];
  return -1;
}

static void stats_nameline(const char *line, void *arg) {
  (void)arg;
  // "xxxxxxxx /path/game.gba"
  uint32_t k = 0;
  unsigned i = 0;
  for (; i < 8; i++) {
    const char c = line[i];
    unsigned v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : 16;
    if (v > 15)
      return;
    k = k << 4 | v;
  }
  if (line[8] != ' ' || line[9] != '/')
    return;
  const int rec = stats_find(k);
  if (rec >= 0)
    stats_name(rec, &line[9]);
}

SIZE_OPT static void stats_build(void) {
  show_loading();
  const unsigned n = playtime_read_all(stw->key, stw->secs, XLIST_MAX);
  unsigned cnt = 0;
  uint32_t total = 0;
  for (unsigned i = 0; i < n; i++) {
    stw->named[i] = 0;
    if (!stw->secs[i])
      continue;
    total += stw->secs[i];
    // Insertion by play time (most played first)
    unsigned j = cnt++;
    while (j && stw->secs[stw->ord[j - 1]] < stw->secs[i]) {
      stw->ord[j] = stw->ord[j - 1];
      j--;
    }
    stw->ord[j] = i;
  }
  xl.total = cnt;
  for (unsigned r = 0; r < cnt; r++) {
    char tm[16];
    fmt_playtime(tm, sizeof(tm), stw->secs[stw->ord[r]]);
    xe_put(&XA->xl[r], ICON_GBACART, msgs[lang_id][MSG_STATS_UNKNOWN], 0, tm, stw->secs[stw->ord[r]]);
  }
  read_lines(PLAYNAMES_FILE, stats_nameline, NULL);
  for (unsigned i = 0; i < (unsigned)smenu.recent.maxentries; i++) {
    const t_rentry *e = &sdr_state->rentries[i];
    if (e->flags & FLAG_RECENT_NOR)
      continue;
    const int rec = stats_find(playtime_key(e->fpath));
    if (rec >= 0)
      stats_name(rec, e->fpath);
  }
  char tt[16];
  fmt_playtime(tt, sizeof(tt), total);
  npf_snprintf(xl.foot, sizeof(xl.foot), msgs[lang_id][MSG_STATS_FOOT], cnt, tt);
}

// Save backups: name.1.sav (newest) ... name.N.sav next to the save.
static void bak_template(const char *rom, char *templ) {
  sram_filename_calc(rom, templ, save_path_default);
  replace_extension(templ, "");
}

static unsigned bak_count(const char *templ, uint32_t *cursz) {
  char fn[MAX_FN_LEN + 16];
  FILINFO info;
  npf_snprintf(fn, sizeof(fn), "%s.sav", templ);
  *cursz = FR_OK == f_stat(fn, &info) ? info.fsize : 0xFFFFFFFF;
  unsigned n = 0;
  for (unsigned i = 1; i <= MAX_BACKUP_CNT + 1; i++) {
    npf_snprintf(fn, sizeof(fn), "%s.%u.sav", templ, i);
    if (FR_OK != f_stat(fn, &info))
      break;
    n = i;
  }
  return n;
}

static void bak_build(void) {
  char fn[MAX_FN_LEN + 16], lbl[64], sz[16];
  const char *templ = xl.templ;
  uint32_t cursz;
  const unsigned n = bak_count(templ, &cursz);
  if (cursz != 0xFFFFFFFF)
    human_size(sz, sizeof(sz), cursz);
  else
    strcpy(sz, "-");
  xe_put(&XA->xl[0], ICON_DISK, msgs[lang_id][MSG_BAK_CURRENT], 0, sz, 0);
  for (unsigned i = 1; i <= n; i++) {
    FILINFO info;
    npf_snprintf(fn, sizeof(fn), "%s.%u.sav", templ, i);
    f_stat(fn, &info);
    human_size(sz, sizeof(sz), info.fsize);
    npf_snprintf(lbl, sizeof(lbl), msgs[lang_id][i == 1 ? MSG_BAK_NTH_NEW : MSG_BAK_NTH], i);
    xe_put(&XA->xl[i], ICON_DISK, lbl, 0, sz, i);
  }
  xl.total = n + 1;
  if (!backup_sram_default)
    strcpy(xl.foot, msgs[lang_id][MSG_BAK_OFF]);
  else if (!n)
    strcpy(xl.foot, msgs[lang_id][MSG_BAK_NONE]);
  else
    strcpy(xl.foot, msgs[lang_id][MSG_HINT_BAK]);
}

static void bak_open(const char *templ, bool from_games) {
  strcpy(xl.templ, templ);
  xl.from_games = from_games;
  xl_open(XL_BACKUPS);
  bak_build();
  xl.selector = xl.total > 1 ? 1 : 0;
}

// Games that have save backups: the ".1.sav" files of the save folder (or, with the saves next to
// the ROMs, those of the recent games). The rows hold the save file names without extension.
static unsigned bakgames_add(unsigned n, const char *templ) {
  char cnt[16];
  uint32_t cursz;
  const unsigned b = bak_count(templ, &cursz);
  if (b && n < XLIST_MAX) {
    npf_snprintf(cnt, sizeof(cnt), "%u", b);
    xe_put(&XA->xl[n++], ICON_DISK, templ, -1, cnt, b);
  }
  return n;
}

static void bakgames_build(void) {
  show_loading();
  unsigned n = 0;
  if (save_path_default != SaveRomName) {
    DIR d;
    const char *dir = save_paths[save_path_default];
    if (FR_OK == f_opendir(&d, dir)) {
      FILINFO info;
      while (n < XLIST_MAX && FR_OK == f_readdir(&d, &info) && info.fname[0]) {
        const unsigned l = strlen(info.fname);
        if ((info.fattrib & AM_DIR) || l <= 6 || strcasecmp(&info.fname[l - 6], ".1.sav"))
          continue;
        char templ[MAX_FN_LEN];
        npf_snprintf(templ, sizeof(templ), "%s%s", dir, info.fname);
        templ[strlen(templ) - 6] = 0;
        n = bakgames_add(n, templ);
      }
      f_closedir(&d);
    }
  } else {
    for (unsigned i = 0; i < (unsigned)smenu.recent.maxentries; i++) {
      const t_rentry *e = &sdr_state->rentries[i];
      if (!(e->flags & FLAG_RECENT_NOR)) {
        char templ[MAX_FN_LEN];
        bak_template(e->fpath, templ);
        n = bakgames_add(n, templ);
      }
    }
  }
  xl.total = n;
  strcpy(xl.foot, msgs[lang_id][!backup_sram_default ? MSG_BAK_OFF : n ? MSG_HINT_BAKG : MSG_BAK_NOGAMES]);
}

static void bak_restore(unsigned num) {
  char templ[MAX_FN_LEN], src[MAX_FN_LEN + 16], dst[MAX_FN_LEN + 16];
  strcpy(templ, xl.templ);
  npf_snprintf(src, sizeof(src), "%s.%u.sav", templ, num);
  npf_snprintf(dst, sizeof(dst), "%s.tmp.sav", templ);
  // Copy the backup to the temporary file, then rotate: the current save becomes the newest backup
  FIL fi, fo;
  bool ok = false;
  if (FR_OK == f_open(&fi, src, FA_READ)) {
    if (FR_OK == f_open(&fo, dst, FA_WRITE | FA_CREATE_ALWAYS)) {
      ok = true;
      uint8_t buf[512];
      while (ok) {
        UINT rd, wr;
        if (FR_OK != f_read(&fi, buf, sizeof(buf), &rd)) {
          ok = false;
          break;
        }
        if (!rd)
          break;
        ok = FR_OK == f_write(&fo, buf, rd, &wr) && wr == rd;
      }
      f_close(&fo);
    }
    f_close(&fi);
  }
  if (ok) {
    uint32_t cursz;
    const unsigned have = bak_count(templ, &cursz);
    ok = rotate_savefile(templ, MAX(have + 1, (unsigned)backup_sram_default));   // (nothing is lost)
  } else
    f_unlink(dst);
  spop.alert_msg = msgs[lang_id][ok ? MSG_BAK_RESTORED : MSG_ERR_GENERIC];
  bak_build();
  listanim[MENUTAB_XLIST].valid = false;
}

static void xl_row(volatile uint8_t *frame, int idx, int top, bool sel, bool inside, unsigned sbw) {
  xe_row(frame, &XA->xl[idx], top, sel, inside, sbw);
}

static const char *xl_title(void) {
  if (xl.kind == XL_BACKUPS)
    return file_basename(xl.templ);
  return msgs[lang_id][xl.kind == XL_STATS ? MSG_TOOLS_STATS : xl.kind == XL_NDSINFO ? MSG_TOOLS_NDSINFO :
                       MSG_TOOLS_SAVBAK];
}

void render_xlist(volatile uint8_t *frame) {
  if (!xl.total) {
    if (xl.kind == XL_NDSINFO)
      draw_empty_state(frame, msgs[lang_id][MSG_NDS_NONE], "");
    else
      draw_empty_state(frame, msgs[lang_id][xl.kind == XL_STATS ? MSG_STATS_EMPTY : MSG_BAK_NOGAMES], "");
  } else
    render_list(frame, MENUTAB_XLIST, xl.selector, xl.seloff, xl.total, xl_row);
  render_footer_text(frame, xl.foot);
}

static void keypress_menu_xlist(unsigned newkeys) {
  if (xl.total) {
    if (newkeys & KEY_BUTTUP)
      xl.selector = MAX(0, xl.selector - 1);
    else if (newkeys & KEY_BUTTDOWN)
      xl.selector = MIN(xl.total - 1, xl.selector + 1);
    if (newkeys & KEY_BUTTLEFT) {
      xl.selector = MAX(0, xl.selector - RECENT_ROWS);
      xl.seloff = MAX(0, xl.seloff - RECENT_ROWS);
    } else if (newkeys & KEY_BUTTRIGHT) {
      xl.selector = MIN(xl.total - 1, xl.selector + RECENT_ROWS);
      xl.seloff = MIN(xl.total - 1, xl.seloff + RECENT_ROWS);
    }
  }
  if ((newkeys & KEY_BUTTA) && xl.total) {
    const t_xentry *e = &XA->xl[xl.selector];
    if (xl.kind == XL_STATS) {
      if (e->path[0] == '/')
        open_path(e->path);
    } else if (xl.kind == XL_BAKGAMES) {
      xl.parent_sel = xl.selector;
      char templ[MAX_FN_LEN];
      strcpy(templ, e->path);
      bak_open(templ, true);
    } else if (e->aux) {    // (a backup: the NDS info rows have none)
      void bak_restore_cb(bool confirm) {
        if (confirm)
          bak_restore(XA->xl[xl.selector].aux);
      }
      spop.qpop.message = msgs[lang_id][MSG_Q_BAKRESTORE];
      spop.qpop.default_button = msgs[lang_id][MSG_Q_NO];
      spop.qpop.confirm_button = msgs[lang_id][MSG_Q_YES];
      spop.qpop.option = 0;
      spop.qpop.callback = bak_restore_cb;
      spop.qpop.clear_popup_ok = false;
    }
  }
  if (newkeys & KEY_BUTTB) {
    if (xl.kind == XL_BACKUPS && xl.from_games) {
      xl.kind = XL_BAKGAMES;
      bakgames_build();
      xl.selector = MIN(xl.parent_sel, MAX(xl.total - 1, 0));
      xl.seloff = 0;
      listanim[MENUTAB_XLIST].valid = false;
    } else
      xl_close();
  }
  if (xl.selector < xl.seloff)
    xl.seloff = xl.selector;
  else if (xl.selector >= xl.seloff + RECENT_ROWS)
    xl.seloff = xl.selector - RECENT_ROWS + 1;
}

static void tools_open_stats(void) {
  xl_open(XL_STATS);
  stats_build();
}

// ---- NDS info: what the NDS launcher passed at this boot -------------------------------------
// The rows come from the launcher, written in English and Chinese: they stay in the SDRAM (see
// ndshandoff.h).
SIZE_OPT static void tools_open_ndsinfo(void) {
  xl_open(XL_NDSINFO);
  xl.total = 0;
  xl.foot[0] = 0;
  if (!nds_info.valid) {
    // What was at the handoff address at boot, and how much of the launcher's test blocks
    // was still there: tells a block never written from one lost or overwritten on the way.
    char row[64];
    xe_put(&XA->xl[xl.total++], ICON_INFO, msgs[lang_id][MSG_NDS_NONE], 0, NULL, 0);
    npf_snprintf(row, sizeof(row), "%08x %08x/%08x %u %u %u", (unsigned)nds_info.d_magic,
                 (unsigned)nds_info.d_sum, (unsigned)nds_info.d_calc,
                 nds_info.d_can[0], nds_info.d_can[1], nds_info.d_can[2]);
    xe_put(&XA->xl[xl.total++], ICON_INFO, row, 0, NULL, 0);
    return;
  }
  const char (*rows)[48] = ((t_lg_handoff*)LGH_ADDR)->rows[lang_codes[lang_id] == 0x687a ? 1 : 0];
  // (the rows of the list are in the lower SDRAM: they are written with the SD interface off too)
  set_supercard_mode(MAPPED_SDRAM, true, false);
  for (unsigned i = 0; i < LGH_ROWS; i++) {
    uint32_t v32[(48 + 32) / 4];      // (room for the clock)
    for (unsigned j = 0; j < 48 / 4; j++)
      v32[j] = ((volatile uint32_t*)rows[i])[j];
    char *row = (char*)v32;
    row[47] = 0;
    const unsigned l = strlen(row);
    if (l >= 2 && row[l - 2] == '@' && row[l - 1] == 'T') {
      t_dec_date d;
      timestamp2date(nds_time_now(), &d);
      npf_snprintf(&row[l - 2], 32, "%d-%02d-%02d %02d:%02d:%02d",
                   d.year + 2000, d.month, d.day, d.hour, d.min, d.sec);
    }
    if (row[0])
      xe_put(&XA->xl[xl.total++], ICON_INFO, row, 0, NULL, 0);
  }
  set_supercard_mode(MAPPED_SDRAM, true, true);
}

static void tools_open_bakgames(void) {
  xl_open(XL_BAKGAMES);
  bakgames_build();
}

// The firmware flashing used the end of the scratch area: the lists are gone.
static void xmb_assets(void);
static void xarea_lost(void) {
  fav_load();
  xmb_assets();
  if (smenu.menu_tab == MENUTAB_XLIST)
    xl_close();
}
