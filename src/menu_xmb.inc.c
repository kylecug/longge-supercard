// Fork: the XMB layout of the main page (picked in the settings, the classic tabs stay the default).
// A row of categories (left/right) and the list of the selected one (up/down), drawn in bitmap mode
// over a background with a wave. L/R jump to the next or previous first letter of the names (the
// first pinyin letter for Chinese characters). The START window and the pop-ups work as usual.
//
// The game, book and picture lists come from a scan of the SD card that runs between frames, a few
// directory entries at a time while the menu is idle: switching categories never waits for the card.
// The files found go to a pool in the extra area (kept until the area is lost or scanned again).

enum { XC_SET, XC_RECENT, XC_FAVS, XC_GBA, XC_OTHER, XC_FILES, XC_READ, XC_IMG, XC_TOOLS, XC_CNT };

// Kinds of files of the library (bit numbers of the folder masks)
enum { XK_GBA, XK_GB, XK_GBC, XK_NES, XK_SMS, XK_GG, XK_SG, XK_SV, XK_NGP, XK_PCE, XK_WS, XK_TXT, XK_IMG, XK_CNT };
static const struct { const char *ext; uint8_t kind; } xk_exts[] = {
  {"gba", XK_GBA}, {"agb", XK_GBA}, {"gb", XK_GB}, {"gbc", XK_GBC}, {"nes", XK_NES}, {"sms", XK_SMS},
  {"gg", XK_GG}, {"sg", XK_SG}, {"sv", XK_SV}, {"ngp", XK_NGP}, {"ngc", XK_NGP}, {"pce", XK_PCE},
  {"ws", XK_WS}, {"wsc", XK_WS}, {"pc2", XK_WS}, {"txt", XK_TXT}, {"bmp", XK_IMG}, {"jpg", XK_IMG},
  {"jpeg", XK_IMG},
};
static const char * const xk_names[XK_TXT] = {
  "GBA", "Game Boy", "Game Boy Color", "NES", "Master System", "Game Gear", "SG-1000",
  "Supervision", "Neo Geo Pocket", "PC Engine", "WonderSwan",
};

#define XMB_DX      44           // Distance between the category icons
#define XMB_IX      20           // Selected category icon (left edge)
#define XMB_IY      18
#define XMB_LY      72           // First row of the list
#define XMB_RH      18           // Row height
#define XMB_TX      62           // List texts
#define XMB_ART_X   160          // Cover of the selected game
#define XMB_ART_Y   78
#define XMB_HELP_Y  144          // Help line of the settings
#define XMB_SCAN_N  8            // Directory entries read between two frames
#define XMB_SETINFO (SetGrpCNT)  // Settings: the info row (after the groups)
#define XMB_INFO_N  12           // Info lines (4 pages of 3), then the flashing button

// Palette entries (the cover uses 96.., the viewers save 20..239 and put them back)
#define XP_GRAD     160          // 16 background shades, top to bottom
#define XP_WAVE     176          // Wave: band, two edges
#define XP_ICON     180          // Selected category icon: 3 shades (pixel values 1..3)
#define XP_IDIM     183          // Other categories
#define XP_TEXT     186          // Text
#define XP_TDIM     187          // Text of the rows that are not selected
#define XP_HI       188          // Selection

// A file of the pool: kind, first letter, folder, then the name (NUL ended, padded to 2 bytes)
typedef struct { uint8_t kind, initial; uint16_t dir; char name[]; } t_xfile;

static struct {
  uint8_t cat, level;
  uint8_t sub;                     // Level 1: folder or kind (other games) or settings group
  int sel0[XC_CNT];                // Selected rows of the categories that keep no list of their own
  int sel1;                        // Selected row inside a folder / system / settings group
  // The scan (breadth first, the directories found are visited in order)
  bool scanned;                    // Started at least once
  bool walking;
  bool dir_open;
  bool pyin_ok;                    // The first letter table is there (Chinese fonts only)
  unsigned ndirs, nvisit, poolsz;
  uint32_t mask;                   // Of the directory being read
  unsigned ngba;
  DIR dir;
  // The list shown (view): rows of the pool (or folder numbers), sorted
  unsigned vkey, vpool, vcnt, vtime;
  unsigned moved;                  // frame_count of the last key
  unsigned jump_t;                 // A letter jump (shown for a while)
  char jump_ch;
  char cnt[8];
  t_glide cat_g, row_g;
} xm __attribute__((section(".ewram")));

static void set_sync_selector();
static void keypress_menu_settings(unsigned newkeys);
static void keypress_menu_tools(unsigned newkeys);
static int settings_row(unsigned idx, const char **label, const char **value, char *vb, unsigned vbsz);
static void info_lines(unsigned page, char *l0, char *l1, char *l2);

static bool xmb_on(void) {
  return ui_layout && smenu.menu_tab != MENUTAB_XLIST;
}

static unsigned xk_kind(const char *fname) {
  const char *ext = find_extension(fname);
  if (ext)
    for (unsigned i = 0; i < sizeof(xk_exts) / sizeof(xk_exts[0]); i++)
      if (!strcasecmp(ext, xk_exts[i].ext))
        return xk_exts[i].kind + 1;
  return 0;
}

// ---- First letters (L/R jump) ---------------------------------------------------------------

static char xmb_initial(const char *s) {
  const uint8_t *u = (const uint8_t*)s;
  if (u[0] < 0x80)
    return (u[0] >= 'a' && u[0] <= 'z') ? u[0] - 32 : (u[0] >= 'A' && u[0] <= 'Z') ? u[0] : '#';
  if ((u[0] & 0xF0) == 0xE0 && u[1] && u[2]) {
    const unsigned cp = (u[0] & 15) << 12 | (u[1] & 63) << 6 | (u[2] & 63);
    if (xm.pyin_ok && cp >= 0x4E00 && cp <= 0x9FFF) {
      const char c = XA->pyin[cp - 0x4E00];
      return c ? c : '#';
    }
  }
  return '#';
}

// ---- The scan --------------------------------------------------------------------------------
static void xdir_put(unsigned i, const char *path, unsigned depth) {
  t_libdir d;
  memset(&d, 0, sizeof(d));
  d.depth = depth;
  strcpy(d.path, path);
  dma_memcpy16(&XA->dirs[i], &d, sizeof(d) / 2);
}

static void xmb_scan_start(void) {
  if (xm.dir_open)
    f_closedir(&xm.dir);
  xm.dir_open = false;
  xdir_put(0, "/", 0);
  xm.ndirs = 1;
  xm.nvisit = xm.poolsz = 0;
  xm.walking = xm.scanned = true;
  xm.vkey = ~0U;
}

static const t_xfile *xf_at(unsigned off) {
  return (const t_xfile*)&((const uint8_t*)XA->pool)[off];
}

// Reads a few entries of the directory being scanned. True if something was found.
SIZE_OPT static bool xmb_scan_step(void) {
  if (!xm.dir_open) {
    if (xm.nvisit >= xm.ndirs) {
      xm.walking = false;
      return true;
    }
    if (FR_OK != f_opendir(&xm.dir, XA->dirs[xm.nvisit].path)) {
      xm.nvisit++;
      return false;
    }
    xm.dir_open = true;
    xm.mask = xm.ngba = 0;
  }
  bool found = false;
  for (unsigned n = 0; n < XMB_SCAN_N; n++) {
    FILINFO fi;
    if (FR_OK != f_readdir(&xm.dir, &fi) || !fi.fname[0]) {
      f_closedir(&xm.dir);
      xm.dir_open = false;
      XA->dirs[xm.nvisit].mask = xm.mask;           // (16 and 32 bit writes)
      XA->dirs[xm.nvisit].ngba = xm.ngba;
      xm.nvisit++;
      return found;
    }
    if ((fi.fattrib & (AM_HID | AM_SYS)) || fi.fname[0] == '.')
      continue;
    char tmp[MAX_FN_LEN + 8];
    strcpy(tmp, XA->dirs[xm.nvisit].path);
    const unsigned pl = strlen(tmp), nl = strlen(fi.fname);
    if (fi.fattrib & AM_DIR) {
      const unsigned depth = XA->dirs[xm.nvisit].depth;
      if (depth < 4 && xm.ndirs < XDIR_MAX && pl + nl + 2 <= sizeof(((t_libdir*)0)->path)) {
        strcpy(&tmp[pl], fi.fname);
        strcat(tmp, "/");
        xdir_put(xm.ndirs++, tmp, depth + 1);
      }
      continue;
    }
    const unsigned k = xk_kind(fi.fname);
    const unsigned sz = (sizeof(t_xfile) + nl + 2) & ~1U;
    if (!k || xm.poolsz + sz > sizeof(XA->pool))
      continue;
    t_xfile *f = (t_xfile*)tmp;
    f->kind = k - 1;
    f->initial = xmb_initial(fi.fname);
    f->dir = xm.nvisit;
    memcpy(f->name, fi.fname, nl + 1);
    dma_memcpy16(&((uint8_t*)XA->pool)[xm.poolsz], tmp, sz / 2);
    xm.poolsz += sz;
    xm.mask |= 1U << (k - 1);
    xm.ngba += k - 1 == XK_GBA;
    found = true;
  }
  return found;
}

static uint32_t lib_kinds(void) {
  uint32_t m = 0;
  for (unsigned i = 0; i < xm.nvisit; i++)
    m |= XA->dirs[i].mask;
  return m;
}

static int bit_nth(uint32_t m, unsigned n) {
  for (unsigned b = 0; b < 32; b++)
    if (((m >> b) & 1) && !n--)
      return b;
  return -1;
}

static unsigned bit_count(uint32_t m) {
  unsigned n = 0;
  for (; m; m &= m - 1)
    n++;
  return n;
}

// ---- The views ---------------------------------------------------------------------------------
// The list a view shows from the scan (0: none): 1 the GBA folders, else the kind + 2 and a folder
// (0xFF: all of them)
static unsigned xmb_view_key(void) {
  if (xm.cat == XC_GBA)
    return xm.level ? (XK_GBA + 2) << 8 | xm.sub : 1;
  if (xm.cat == XC_OTHER && xm.level)
    return (xm.sub + 2) << 8 | 0xFF;
  if (xm.cat == XC_READ)
    return (XK_TXT + 2) << 8 | 0xFF;
  if (xm.cat == XC_IMG)
    return (XK_IMG + 2) << 8 | 0xFF;
  return 0;
}

static int xf_cmp(const void *a, const void *b) {
  const t_xfile *x = xf_at(*(const uint32_t*)a), *y = xf_at(*(const uint32_t*)b);
  const int d = x->initial - y->initial;
  return d ? d : strcasecmp(x->name, y->name);
}

static int xd_cmp(const void *a, const void *b) {
  return strcasecmp(XA->dirs[*(const uint32_t*)a].path, XA->dirs[*(const uint32_t*)b].path);
}

// (only memory: the scan read the card already)
SIZE_OPT static void xmb_view_build(unsigned key) {
  unsigned n = 0;
  if (key == 1) {
    for (unsigned i = 0; i < xm.nvisit && n < XVIEW_MAX; i++)
      if (XA->dirs[i].mask & 1)
        XA->view[n++] = i;
    heapsort4(XA->view, n, 1, xd_cmp);
  } else {
    const unsigned kind = (key >> 8) - 2, dir = key & 0xFF;
    for (unsigned off = 0; off < xm.poolsz && n < XVIEW_MAX; ) {
      const t_xfile *f = xf_at(off);
      if (f->kind == kind && (dir == 0xFF || f->dir == dir))
        XA->view[n++] = off;
      off += (sizeof(t_xfile) + strlen(f->name) + 2) & ~1U;
    }
    heapsort4(XA->view, n, 1, xf_cmp);
  }
  xm.vcnt = n;
  xm.vkey = key;
  xm.vpool = xm.poolsz + xm.nvisit;
  xm.vtime = frame_count;
  art.key = ~0U;                  // (the rows changed: the cover is looked up again)
  art.resolved = false;
}

// Tools rows: the tools of the START window but the cover grid (a classic page feature), then scan
static unsigned xmb_tool(int i) {
  return i < ToolsCovers ? (unsigned)i : (unsigned)i + 1;
}

static int *xmb_selp(void) {
  switch (xm.cat) {
  case XC_RECENT: return &smenu.recent.selector;
  case XC_FAVS:   return &favm.selector;
  case XC_FILES:  return &smenu.browser.selector;
  }
  return xm.level ? &xm.sel1 : &xm.sel0[xm.cat];
}

// Rows of the view.
static int xmb_count(void) {
  const unsigned key = xmb_view_key();
  if (key) {
    if (!xm.scanned)
      xmb_scan_start();
    // (while the scan goes on the list grows: built again now and then)
    if (key != xm.vkey || (xm.vpool != xm.poolsz + xm.nvisit && frame_count - xm.vtime > 30))
      xmb_view_build(key);
    return xm.vcnt + (key == 1);           // (GBA folders: + scan again)
  }
  switch (xm.cat) {
  case XC_SET:
    return xm.level ? (xm.sub == XMB_SETINFO ? XMB_INFO_N + 1 : (int)set_group_len(xm.sub) + 1) : SetGrpCNT + 1;
  case XC_RECENT: return smenu.recent.maxentries;
  case XC_FAVS:   return fav_rows();
  case XC_FILES:  return smenu.browser.dispentries;
  case XC_TOOLS:  return ToolsMAX;                    // (- cover grid + scan again)
  case XC_OTHER:
    if (!xm.scanned)
      xmb_scan_start();
    return bit_count(lib_kinds() & ((1U << XK_TXT) - 2));
  }
  return 0;
}

// Path of a row that is a file (false otherwise). *isdir for the folders of the file browser.
static bool xmb_path(int i, char *out, bool *isdir) {
  *isdir = false;
  const unsigned key = xmb_view_key();
  if (key > 1) {
    const t_xfile *f = xf_at(XA->view[i]);
    strcpy(out, XA->dirs[f->dir].path);
    strcat(out, f->name);
    return true;
  }
  if (key)
    return false;
  switch (xm.cat) {
  case XC_RECENT: {
    const t_rentry *e = &sdr_state->rentries[i];
    #ifdef SUPPORT_NORGAMES
    if (e->flags & FLAG_RECENT_NOR)
      return false;
    #endif
    strcpy(out, e->fpath);
    return true;
  }
  case XC_FAVS:
    if (!i)
      return false;
    strcpy(out, XA->favs[i - 1].path);
    return true;
  case XC_FILES: {
    const t_centry *e = sdr_state->filefilter[i];
    npf_snprintf(out, MAX_FN_LEN, "%s%s", smenu.browser.cpath, e->fname);
    *isdir = e->isdir;
    return true;
  }
  }
  return false;
}

// Text, icon and right column of a row (buf: MAX_FN_LEN bytes at least).
// The name of a scanned folder (its path minus the last slash)
static const char *xdir_name(const t_libdir *d, char *buf) {
  const char *p = d->path;
  unsigned l = strlen(p);
  if (l > 1)
    l--;
  unsigned s = l;
  while (s > 0 && p[s - 1] != '/')
    s--;
  memcpy(buf, &p[s], l - s);
  buf[l - s] = 0;
  if (!buf[0])
    strcpy(buf, "/");
  return buf;
}

SIZE_OPT static const char *xmb_row(int i, char *buf, unsigned *icon, const char **right) {
  *right = NULL;
  *icon = ICON_BINFILE;
  const unsigned key = xmb_view_key();
  if (key == 1) {
    if (i >= (int)xm.vcnt) {
      *icon = ICON_FOLDER;
      return msgs[lang_id][xm.walking ? MSG_XMB_SCANNING : MSG_XMB_RESCAN];
    }
    const t_libdir *d = &XA->dirs[XA->view[i]];
    *icon = ICON_FOLDER;
    xdir_name(d, buf);
    npf_snprintf(xm.cnt, sizeof(xm.cnt), "%u", (unsigned)d->ngba);
    *right = xm.cnt;
    return buf;
  }
  if (key) {
    const t_xfile *f = xf_at(XA->view[i]);
    strcpy(buf, f->name);
    *icon = guessicon(buf);
  } else switch (xm.cat) {
  case XC_SET:
    if (!xm.level) {
      *icon = i == XMB_SETINFO ? ICON_INFO : i ? ICON_SETTINGS : ICON_UILANG_SETTINGS;
      return msgs[lang_id][i < SetGrpCNT ? set_group_msgs[i] : sys_tab_msgs[SysTabInfo]];
    }
    *icon = ICON_SETTINGS;
    if (xm.sub == XMB_SETINFO) {
      *icon = ICON_INFO;
      if (i == XMB_INFO_N)
        return msgs[lang_id][enable_flashing ? MSG_FLASH_REVOKE : MSG_FLASH_ALLOW];
      char l[3][64];
      info_lines(i / 3, l[0], l[1], l[2]);
      strcpy(buf, l[i % 3]);
      return buf;
    } else {
      const char *label, *value;
      const unsigned id = set_row_id(xm.sub, i);
      if (settings_row(id, &label, &value, buf, 64) == 2)
        *icon = ICON_DISK;
      if (value == msgs[lang_id][MSG_KNOB_ENABLED] || value == msgs[lang_id][MSG_KNOB_DISABLED])
        value = msgs[lang_id][value == msgs[lang_id][MSG_KNOB_ENABLED] ? MSG_SW_ON : MSG_SW_OFF];
      *right = value;
      return label;
    }
  case XC_TOOLS: {
    const unsigned t = xmb_tool(i);
    *icon = t == ToolsMAX ? ICON_FOLDER : ICON_TOOLS;
    return msgs[lang_id][t == ToolsMAX ? (xm.walking ? MSG_XMB_SCANNING : MSG_XMB_RESCAN) : tools_msg(t)];
  }
  case XC_FAVS:
    if (!i) {
      *icon = ICON_RECENT;
      return msgs[lang_id][MSG_FAV_RANDOM];
    }
    *icon = XA->favs[i - 1].icon;
    strcpy(buf, &XA->favs[i - 1].path[XA->favs[i - 1].name_off]);
    break;
  case XC_RECENT: {
    const t_rentry *e = &sdr_state->rentries[i];
    strcpy(buf, file_basename(e->fpath));
    *icon = guessicon(e->fpath);
    #ifdef SUPPORT_NORGAMES
    if (e->flags & FLAG_RECENT_NOR)
      *icon = ICON_GBACART;
    #endif
    break;
  }
  case XC_FILES: {
    const t_centry *e = sdr_state->filefilter[i];
    *icon = e->isdir ? ICON_FOLDER : guessicon(e->fname);
    return e->fname;
  }
  case XC_OTHER: {
    static const uint8_t kicons[XK_TXT] = { ICON_GBACART, ICON_GBCART, ICON_GBCCART, ICON_NESCART, ICON_SMSCART,
      ICON_GGCART, ICON_SGCART, ICON_SVCART, ICON_NGPCART, ICON_PCECART, ICON_SVCART };
    const int k = bit_nth(lib_kinds() & ((1U << XK_TXT) - 2), i);
    *icon = kicons[k];
    return xk_names[k];
  }
  }
  // Files: the name without the extension
  char *dot = strrchr(buf, '.');
  if (dot && dot != buf)
    *dot = 0;
  return buf;
}

static char xmb_row_initial(int i) {
  if (xmb_view_key() > 1)
    return xf_at(XA->view[i])->initial;
  char buf[MAX_FN_LEN];
  unsigned icon;
  const char *right;
  return xmb_initial(xmb_row(i, buf, &icon, &right));
}

// ---- Drawing ----------------------------------------------------------------------------------
static inline void px8(volatile uint8_t *frame, int x, int y, uint8_t c) {
  volatile uint16_t *p = (volatile uint16_t*)&frame[(y * SCREEN_WIDTH + x) & ~1];
  *p = (x & 1) ? (*p & 0x00FF) | (c << 8) : (*p & 0xFF00) | c;
}

static unsigned mixc(unsigned a, unsigned b, unsigned t) {      // t/16 of the way from a to b
  unsigned r = 0;
  for (unsigned sh = 0; sh < 15; sh += 5) {
    const int ca = (a >> sh) & 31, cb = (b >> sh) & 31;
    r |= (unsigned)(ca + (cb - ca) * (int)t / 16) << sh;
  }
  return r;
}

static void xmb_palette(void) {
  const unsigned hue = themes[menu_theme].hi_color, black = 0, white = 0x7FFF;
  unsigned pal[XP_HI + 1 - XP_GRAD];
  for (unsigned i = 0; i < 16; i++)
    pal[i] = mixc(mixc(hue, black, 7), black, 6 + i / 2);
  pal[XP_WAVE - XP_GRAD] = mixc(pal[8], hue, 5);
  pal[XP_WAVE + 1 - XP_GRAD] = mixc(pal[8], white, 6);
  pal[XP_WAVE + 2 - XP_GRAD] = mixc(pal[8], white, 4);
  for (unsigned i = 0; i < 3; i++) {
    pal[XP_ICON + i - XP_GRAD] = mixc(pal[4], white, 6 + 5 * i);
    pal[XP_IDIM + i - XP_GRAD] = mixc(pal[4], white, 3 + 3 * i);
  }
  pal[XP_TEXT - XP_GRAD] = white;
  pal[XP_TDIM - XP_GRAD] = mixc(white, hue, 5);
  pal[XP_HI - XP_GRAD] = mixc(mixc(pal[2], hue, 5), white, 2);
  for (unsigned i = 0; i < sizeof(pal) / sizeof(pal[0]); i++)
    MEM_PALETTE[XP_GRAD + i] = fade_buf[XP_GRAD + i] = pal[i];
}

static const int8_t xsin[64] = {
  0, 12, 25, 37, 49, 60, 71, 81, 90, 98, 106, 112, 117, 122, 125, 126, 127, 126, 125, 122, 117, 112,
  106, 98, 90, 81, 71, 60, 49, 37, 25, 12, 0, -12, -25, -37, -49, -60, -71, -81, -90, -98, -106,
  -112, -117, -122, -125, -126, -127, -126, -125, -122, -117, -112, -106, -98, -90, -81, -71, -60,
  -49, -37, -25, -12 };

static void xmb_background(volatile uint8_t *frame) {
  for (unsigned y = 0; y < SCREEN_HEIGHT; y++)
    dma_memset16(&frame[y * SCREEN_WIDTH], dup8(XP_GRAD + y / 10), SCREEN_WIDTH / 2);
  // The wave: a band between two curves that drift slowly (while the menu is in use)
  const bool live = ui_anim && frame_count - xm.moved < 60 * 30;
  const unsigned ph = live ? frame_count : xm.moved;
  if (live)
    render_busy = true;
  for (int x = 0; x < SCREEN_WIDTH; x++) {
    const int a = 112 + xsin[((x >> 2) + (ph >> 3)) & 63] * 10 / 128;
    const int b = 122 + xsin[((x * 3 >> 3) + 20 + (ph >> 2)) & 63] * 9 / 128;
    const int y0 = MIN(a, b), y1 = MAX(a, b);
    for (int y = y0 + 1; y < y1; y++)
      px8(frame, x, y, XP_WAVE);
    px8(frame, x, a, XP_WAVE + 1);
    px8(frame, x, b, XP_WAVE + 2);
  }
}

static void xmb_icon(volatile uint8_t *frame, int x0, unsigned n, bool sel) {
  if (x0 <= -32 || x0 >= SCREEN_WIDTH)
    return;
  const uint8_t *src = &XA->xicons[n * 32 * 32];
  const unsigned base = (sel ? XP_ICON : XP_IDIM) - 1;
  for (int y = 0; y < 32; y++)
    for (int x = MAX(0, -x0); x < 32 && x0 + x < SCREEN_WIDTH; x++) {
      const unsigned v = src[y * 32 + x];
      if (v)
        px8(frame, x0 + x, XMB_IY + y, base + v);
    }
}

static void xmb_text(const char *t, volatile uint8_t *frame, int x, int y, unsigned maxw, uint8_t col) {
  txt_col = col;
  draw_text_ovf(t, frame, x, y, maxw);
  txt_col = FT_COLOR;
}

// The key of the selected row for the cover lookup (tab 15: the XMB)
static unsigned xmb_art_key(void) {
  return art_make_key(15, (xm.cat << 12) | (xm.level << 11) | (*xmb_selp() & 0x7FF));
}

// Only GBA games have covers (the other files are not looked up at all)
static bool xmb_sel_path(char *path) {
  const int n = xmb_count(), s = *xmb_selp();
  bool isdir;
  return s >= 0 && s < n && xmb_path(s, path, &isdir) && !isdir && xk_kind(path) == XK_GBA + 1;
}

static bool xmb_setl1(void) {
  return xm.cat == XC_SET && xm.level && xm.sub < SetGrpCNT;
}

// The settings window code works on the group and row it has selected
static void xmb_set_sync(void) {
  smenu.set.group = xm.sub;
  smenu.set.idx[xm.sub] = xm.sel1;
  set_sync_selector();
}

SIZE_OPT static void render_xmb(volatile uint8_t *frame) {
  clip_y0 = 0;
  clip_y1 = SCREEN_HEIGHT;
  xmb_palette();
  xmb_background(frame);

  // Categories: the selected one at the left, the others follow (they slide)
  const int cx = glide(&xm.cat_g, 0, xm.cat * XMB_DX);
  for (unsigned c = 0; c < XC_CNT; c++)
    xmb_icon(frame, XMB_IX + c * XMB_DX - cx - (c < xm.cat ? 8 : 0), c, c == xm.cat);

  char title[MAX_FN_LEN + 32];
  strcpy(title, msgs[lang_id][MSG_XMB_C0 + xm.cat]);
  if (xm.cat == XC_FILES && smenu.browser.cpath[1]) {
    txt_col = XP_TEXT;
    draw_text_leftovf(smenu.browser.cpath, frame, XMB_IX - 4, XMB_IY + 34, SCREEN_WIDTH - XMB_IX);
    txt_col = FT_COLOR;
  } else {
    if (xm.level) {
      unsigned icon;
      const char *right;
      char nb[MAX_FN_LEN];
      // (the row of the system / group, read at level 0; a GBA folder by its index, the view
      // holds its games now)
      xm.level = 0;
      const char *n = xm.cat == XC_GBA ? xdir_name(&XA->dirs[xm.sub], nb) :
                      xmb_row(xm.sel0[xm.cat], nb, &icon, &right);
      xm.level = 1;
      npf_snprintf(title, sizeof(title), "%s / %s", msgs[lang_id][MSG_XMB_C0 + xm.cat], n);
    }
    xmb_text(title, frame, XMB_IX - 4, XMB_IY + 34, SCREEN_WIDTH - XMB_IX, XP_TEXT);
  }

  // The list
  const int cnt = xmb_count();
  const int sel = *xmb_selp();
  if (cnt <= 0) {
    xmb_text(msgs[lang_id][xm.walking && xmb_view_key() ? MSG_XMB_SCANNING : MSG_XMB_EMPTY], frame,
             XMB_TX, XMB_LY, SCREEN_WIDTH - XMB_TX - 4, XP_TDIM);
    return;
  }
  char path[MAX_FN_LEN];
  const bool art_on = ui_art && art.loaded && art.resolved && art.key == xmb_art_key() && xmb_sel_path(path);
  const unsigned tw = (art_on ? XMB_ART_X - 6 : SCREEN_WIDTH - 4) - XMB_TX;

  // Settings: the help of the selected row at the bottom
  char help[128];
  const char *hl = "";
  if (xmb_setl1()) {
    xmb_set_sync();
    hl = settings_help(help, sizeof(help));
  }
  clip_y1 = hl[0] ? XMB_HELP_Y - 2 : SCREEN_HEIGHT;

  const int scroll = glide(&xm.row_g, xm.cat << 1 | xm.level, MAX(0, sel - 1) * XMB_RH);
  clip_y0 = XMB_LY - 4;
  for (int i = MAX(0, scroll / XMB_RH - 1); i < cnt; i++) {
    const int y = XMB_LY + i * XMB_RH - scroll;
    if (y >= clip_y1)
      break;
    if (y + 16 <= clip_y0)
      continue;
    char buf[MAX_FN_LEN];
    unsigned icon;
    const char *right;
    const char *t = xmb_row(i, buf, &icon, &right);
    if (i == sel)
      round_fill(frame, XMB_TX - 22, y - 1, tw + 24, XMB_RH, XP_HI, false);
    if (y >= clip_y0 && y + 16 <= clip_y1)
      render_icon(XMB_TX - 20, y, icon);
    unsigned rw = 0;
    if (right) {
      rw = font_width(right) + 6;
      txt_col = i == sel ? XP_TEXT : XP_TDIM;
      draw_rightj_text(right, frame, XMB_TX + tw - 2, y);
    }
    xmb_text(t, frame, XMB_TX, y, tw - rw, i == sel ? XP_TEXT : XP_TDIM);
  }
  clip_y0 = 0;
  clip_y1 = SCREEN_HEIGHT;
  if (hl[0])
    xmb_text(hl, frame, XMB_IX - 4, XMB_HELP_Y, SCREEN_WIDTH - XMB_IX, XP_TDIM);

  // The cover of the selected game
  if (art_on) {
    const int ox = XMB_ART_X + (((ART_MAX_W - art.w) / 2) & ~1), oy = XMB_ART_Y + (ART_MAX_H - art.h) / 2;
    for (unsigned r = 0; r < art.h; r++)
      dma_memcpy16(&frame[(oy + r) * SCREEN_WIDTH + ox], &art_pix[r * art.w], art.w / 2);
  }

  // The letter of the last jump
  if (frame_count - xm.jump_t < 50) {
    char l[2] = { xm.jump_ch, 0 };
    round_fill(frame, SCREEN_WIDTH - 30, 4, 24, 18, XP_HI, false);
    xmb_text(l, frame, SCREEN_WIDTH - 22, 5, 16, XP_TEXT);
    render_busy = true;
  }
}

// ---- Keys -----------------------------------------------------------------------------------
// L/R: the next (or previous) row whose name starts with another letter.
static int xmb_jump(int sel, int cnt, int dir) {
  const char c = xmb_row_initial(sel);
  int i = sel;
  if (dir > 0) {
    while (i + 1 < cnt && xmb_row_initial(i) == c)
      i++;
  } else {
    // To the start of this letter, or of the one before if already there
    while (i > 0 && xmb_row_initial(i - 1) == c)
      i--;
    if (i == sel && i > 0) {
      const char p = xmb_row_initial(--i);
      while (i > 0 && xmb_row_initial(i - 1) == p)
        i--;
    }
  }
  xm.jump_ch = xmb_row_initial(i);
  xm.jump_t = frame_count;
  return i;
}

static void xmb_enter(unsigned sub) {
  xm.sub = sub;
  xm.level = 1;
  xm.sel1 = 0;
}

SIZE_OPT static void keypress_xmb(unsigned newkeys) {
  if (newkeys)
    xm.moved = frame_count;
  if (!xm.level && (newkeys & (KEY_BUTTLEFT | KEY_BUTTRIGHT))) {
    if ((newkeys & KEY_BUTTLEFT) && xm.cat)
      xm.cat--;
    if ((newkeys & KEY_BUTTRIGHT) && xm.cat + 1 < XC_CNT)
      xm.cat++;
    return;
  }
  // (in a settings group left/right change the values)
  if (xm.level && (newkeys & (KEY_BUTTB | (xmb_setl1() ? 0 : KEY_BUTTLEFT)))) {
    xm.level = 0;
    return;
  }

  const int cnt = xmb_count();
  int *sp = xmb_selp();
  if (cnt <= 0)
    return;
  *sp = MAX(0, MIN(*sp, cnt - 1));
  if (newkeys & KEY_BUTTUP)
    *sp = MAX(0, *sp - 1);
  if (newkeys & KEY_BUTTDOWN)
    *sp = MIN(cnt - 1, *sp + 1);
  if (newkeys & (KEY_BUTTL | KEY_BUTTR))
    *sp = xmb_jump(*sp, cnt, (newkeys & KEY_BUTTR) ? 1 : -1);
  const int s = *sp;

  // The tabs of the classic page do the work for their lists
  const unsigned act = newkeys & (KEY_BUTTA | KEY_BUTTSEL);
  switch (xm.cat) {
  case XC_RECENT:
    if (act)
      keypress_menu_recent(act);
    return;
  case XC_FAVS:
    if (act)
      keypress_menu_favs(act);
    return;
  case XC_FILES:
    if (act | (newkeys & KEY_BUTTB))
      keypress_menu_browse(act | (newkeys & KEY_BUTTB));
    return;
  case XC_SET:
    if (!xm.level) {
      if (newkeys & (KEY_BUTTA | KEY_BUTTRIGHT))
        xmb_enter(s);
    } else if (xm.sub == XMB_SETINFO) {
      if ((newkeys & KEY_BUTTA) && s == XMB_INFO_N)
        enable_flashing = !enable_flashing;
    } else if (newkeys & (KEY_BUTTA | KEY_BUTTLEFT | KEY_BUTTRIGHT)) {
      xmb_set_sync();
      keypress_menu_settings(newkeys & (KEY_BUTTA | KEY_BUTTLEFT | KEY_BUTTRIGHT));
    }
    return;
  case XC_TOOLS:
    if (!(newkeys & KEY_BUTTA))
      return;
    if (xmb_tool(s) == ToolsMAX) {
      if (!xm.walking)
        xmb_scan_start();
    } else {
      smenu.tools.selector = xmb_tool(s);
      keypress_menu_tools(KEY_BUTTA);
    }
    return;
  }

  if (!xm.level && (xm.cat == XC_GBA || xm.cat == XC_OTHER)) {
    if (!(newkeys & (KEY_BUTTA | KEY_BUTTRIGHT)))
      return;
    if (xm.cat == XC_OTHER)
      xmb_enter(bit_nth(lib_kinds() & ((1U << XK_TXT) - 2), s));
    else if (s < (int)xm.vcnt)
      xmb_enter(XA->view[s]);
    else if ((newkeys & KEY_BUTTA) && !xm.walking)
      xmb_scan_start();
    return;
  }

  // A file of a list: open it, SELECT stars it
  char path[MAX_FN_LEN];
  bool isdir;
  if (!xmb_path(s, path, &isdir))
    return;
  if (newkeys & KEY_BUTTA)
    open_path(path);
  else if (newkeys & KEY_BUTTSEL)
    fav_toggle(path);
}

// Between frames: the scan goes on while the menu is idle (not while a direction is held).
static bool xmb_background_work(void) {
  if (!xmb_on() || !xm.walking || spop.pop_num || spop.qpop.message || spop.alert_msg)
    return false;
  if (curr_pressed_keys() & keyrep)
    return false;
  return xmb_scan_step() && (xmb_view_key() || xm.cat == XC_OTHER || xm.cat == XC_TOOLS);
}

// The icons and the first letters (assets), into the extra area. Again after it was lost (the
// scan is lost too then).
SIZE_OPT static void xmb_assets(void) {
  set_supercard_mode(MAPPED_SDRAM, true, false);
  const void *p = get_vfile_ptr("XMBI");
  if (p)
    apunpack16((const uint8_t*)p, (uint8_t*)XA->xicons);
  else
    dma_memset16(XA->xicons, 0, sizeof(XA->xicons) / 2);
  p = get_vfile_ptr("PYIN");
  xm.pyin_ok = p != NULL;
  if (p)
    apunpack16((const uint8_t*)p, (uint8_t*)XA->pyin);
  set_supercard_mode(MAPPED_SDRAM, true, true);
  if (xm.dir_open)
    f_closedir(&xm.dir);
  xm.dir_open = xm.walking = xm.scanned = false;
  xm.ndirs = xm.nvisit = xm.poolsz = 0;
  xm.vkey = ~0U;
}

static void xmb_init(void) {
  xmb_assets();
  xm.cat = XC_RECENT;
  xm.cat_g.key = xm.row_g.key = -1;
}
