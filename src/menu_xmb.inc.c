// Fork: the XMB layout of the main page (picked in the settings, the classic tabs stay the default).
// A row of categories (left/right) and the list of the selected one (up/down), drawn in bitmap mode
// over a background with a wave. L/R jump to the next or previous first letter of the names (the
// first pinyin letter for Chinese characters). The START window and the pop-ups work as usual.
//
// The game categories come from a scan of the SD card (the library): the folders that hold games,
// books or pictures, kept in /.superfw/library.txt until it is scanned again (GBA list, Tools).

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

#define LIB_FILE    SUPERFW_DIR "/library.txt"
#define XMB_DX      44           // Distance between the category icons
#define XMB_IX      20           // Selected category icon (left edge)
#define XMB_IY      18
#define XMB_LY      72           // First row of the list
#define XMB_RH      18           // Row height
#define XMB_TX      62           // List texts
#define XMB_ART_X   160          // Cover of the selected game
#define XMB_ART_Y   78

// Palette entries (the cover uses 96.., the viewers save 20..239 and put them back)
#define XP_GRAD     160          // 16 background shades, top to bottom
#define XP_WAVE     176          // Wave: band, two edges
#define XP_ICON     180          // Selected category icon: 3 shades (pixel values 1..3)
#define XP_IDIM     183          // Other categories
#define XP_TEXT     186          // Text
#define XP_TDIM     187          // Text of the rows that are not selected
#define XP_HI       188          // Selection

static struct {
  uint8_t cat, level;
  uint8_t lib_state;               // 0: not read yet, 1: read
  uint8_t sub;                     // Level 1: folder (GBA) or kind (other games) that is open
  int sel0[XC_CNT];                // Selected rows of the categories that keep no list of their own
  int sel1;                        // Selected row inside a folder / system
  unsigned built;                  // List that XA->xmb holds (xmb_list_key), 0: none
  unsigned xcnt;                   // Its rows
  unsigned lib_cnt;
  unsigned moved;                  // frame_count of the last key
  unsigned jump_t;                 // A letter jump (shown for a while)
  char jump_ch;
  bool pyin_ok;                    // The first letter table is there (Chinese fonts only)
  char cnt[8];
  t_glide cat_g, row_g;
} xm __attribute__((section(".ewram")));

static void set_sync_selector();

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

// ---- Library ------------------------------------------------------------------------------------
static void lib_add(const char *path, uint32_t mask, unsigned ngba) {
  if (xm.lib_cnt >= LIB_MAX)
    return;
  t_libdir d;
  memset(&d, 0, sizeof(d));
  d.mask = mask;
  d.ngba = ngba;
  strncpy(d.path, path, sizeof(d.path) - 1);
  dma_memcpy16(&XA->lib[xm.lib_cnt++], &d, sizeof(d) / 2);
}

SIZE_OPT static void lib_scan_dir(char *path, unsigned depth) {
  DIR d;
  FILINFO fi;
  if (FR_OK != f_opendir(&d, path))
    return;
  uint32_t mask = 0;
  unsigned ngba = 0;
  while (FR_OK == f_readdir(&d, &fi) && fi.fname[0]) {
    if ((fi.fattrib & (AM_HID | AM_SYS | AM_DIR)) || fi.fname[0] == '.')
      continue;
    const unsigned k = xk_kind(fi.fname);
    if (k) {
      mask |= 1U << (k - 1);
      ngba += k - 1 == XK_GBA;
    }
  }
  if (mask)
    lib_add(path, mask, ngba);
  const unsigned pl = strlen(path);
  if (depth < 4 && FR_OK == f_readdir(&d, NULL)) {          // (rewinds)
    while (FR_OK == f_readdir(&d, &fi) && fi.fname[0]) {
      if (!(fi.fattrib & AM_DIR) || (fi.fattrib & (AM_HID | AM_SYS)) || fi.fname[0] == '.')
        continue;
      if (pl + strlen(fi.fname) + 2 >= sizeof(((t_libdir*)0)->path))
        continue;
      strcpy(&path[pl], fi.fname);
      strcat(path, "/");
      lib_scan_dir(path, depth + 1);
      path[pl] = 0;
    }
  }
  f_closedir(&d);
}

SIZE_OPT static void lib_scan(void) {
  show_loading();
  char path[MAX_FN_LEN] = "/";
  xm.lib_cnt = 0;
  lib_scan_dir(path, 0);
  // In name order (insertion sort, the entries are moved through the stack)
  for (unsigned i = 1; i < xm.lib_cnt; i++)
    for (unsigned j = i; j > 0 && strcasecmp(XA->lib[j - 1].path, XA->lib[j].path) > 0; j--) {
      t_libdir t;
      dma_memcpy16(&t, &XA->lib[j], sizeof(t) / 2);
      dma_memcpy16(&XA->lib[j], &XA->lib[j - 1], sizeof(t) / 2);
      dma_memcpy16(&XA->lib[j - 1], &t, sizeof(t) / 2);
    }
  xm.lib_state = 1;
  xm.built = 0;
  xm.level = 0;
  // Saved as lines: mask (hex), GBA count, path
  FIL fd;
  f_mkdir(SUPERFW_DIR);
  if (FR_OK != f_open(&fd, LIB_FILE, FA_WRITE | FA_CREATE_ALWAYS))
    return;
  for (unsigned i = 0; i < xm.lib_cnt; i++) {
    char tmp[MAX_FN_LEN + 24];
    const unsigned l = npf_snprintf(tmp, sizeof(tmp), "%lx %u %s\n", (unsigned long)XA->lib[i].mask,
                                    (unsigned)XA->lib[i].ngba, XA->lib[i].path);
    UINT wr;
    if (FR_OK != f_write(&fd, tmp, l, &wr))
      break;
  }
  f_close(&fd);
}

static void lib_line(const char *l, void *arg) {
  uint32_t v[2] = { 0, 0 };
  for (unsigned f = 0; f < 2; f++) {
    for (; *l && *l != ' '; l++)
      v[f] = v[f] * (f ? 10 : 16) + (*l <= '9' ? *l - '0' : (*l | 32) - 'a' + 10);
    if (*l)
      l++;
  }
  if (*l == '/')
    lib_add(l, v[0], v[1]);
}

// Reads the library (scans the card the first time).
SIZE_OPT static void lib_need(void) {
  if (xm.lib_state)
    return;
  FILINFO fi;
  if (FR_OK != f_stat(LIB_FILE, &fi)) {
    lib_scan();
    return;
  }
  xm.lib_cnt = 0;
  read_lines(LIB_FILE, lib_line, NULL);
  xm.lib_state = 1;
}

// The n-th library folder with a kind of file (-1 if there are not that many).
static int lib_nth(unsigned kind, unsigned n) {
  for (unsigned i = 0; i < xm.lib_cnt; i++)
    if ((XA->lib[i].mask >> kind) & 1)
      if (!n--)
        return i;
  return -1;
}

static unsigned lib_count(unsigned kind) {
  unsigned n = 0;
  for (unsigned i = 0; i < xm.lib_cnt; i++)
    n += (XA->lib[i].mask >> kind) & 1;
  return n;
}

// Kinds of the other games that the card has (as a mask)
static uint32_t lib_others(void) {
  uint32_t m = 0;
  for (unsigned i = 0; i < xm.lib_cnt; i++)
    m |= XA->lib[i].mask;
  return m & ((1U << XK_TXT) - 1) & ~1U;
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

// ---- The file lists (games of a folder or a system, books, pictures) -------------------------------
// The list a view shows (0: none): kind + 1 and the folder (GBA) or 0xFF (all the folders).
static unsigned xmb_list_key(void) {
  if (xm.cat == XC_GBA && xm.level)
    return (XK_GBA + 1) << 8 | xm.sub;
  if (xm.cat == XC_OTHER && xm.level)
    return (xm.sub + 1) << 8 | 0xFF;
  if (xm.cat == XC_READ)
    return (XK_TXT + 1) << 8 | 0xFF;
  if (xm.cat == XC_IMG)
    return (XK_IMG + 1) << 8 | 0xFF;
  return 0;
}

static char xmb_initial(const char *s);
// (by first letter, so that the Chinese names are among the Latin ones of the same letter)
static int xe_cmp(const void *a, const void *b) {
  const char *x = &(*(t_xentry * const *)a)->path[(*(t_xentry * const *)a)->name_off];
  const char *y = &(*(t_xentry * const *)b)->path[(*(t_xentry * const *)b)->name_off];
  const int d = xmb_initial(x) - xmb_initial(y);
  return d ? d : strcasecmp(x, y);
}

SIZE_OPT static void xmb_build(unsigned key) {
  show_loading();
  const unsigned kind = (key >> 8) - 1, dir = key & 0xFF;
  unsigned n = 0;
  for (unsigned i = 0; i < xm.lib_cnt && n < XMB_MAX; i++) {
    if (dir != 0xFF ? i != dir : !((XA->lib[i].mask >> kind) & 1))
      continue;
    char path[MAX_FN_LEN];
    strcpy(path, XA->lib[i].path);
    const unsigned pl = strlen(path);
    DIR d;
    FILINFO fi;
    if (FR_OK != f_opendir(&d, path))
      continue;
    while (n < XMB_MAX && FR_OK == f_readdir(&d, &fi) && fi.fname[0]) {
      if ((fi.fattrib & (AM_DIR | AM_HID | AM_SYS)) || fi.fname[0] == '.' || xk_kind(fi.fname) != kind + 1)
        continue;
      if (pl + strlen(fi.fname) >= MAX_FN_LEN)
        continue;
      strcpy(&path[pl], fi.fname);
      xe_put(&XA->xmb[n], guessicon(fi.fname), path, -1, NULL, fi.fsize);
      XA->xmbord[n] = (uint32_t)&XA->xmb[n];
      n++;
    }
    f_closedir(&d);
  }
  heapsort4(XA->xmbord, n, 1, xe_cmp);
  xm.xcnt = n;
  xm.built = key;
}

static const t_xentry *xmb_xe(int i) {
  return (const t_xentry*)XA->xmbord[i];
}

// ---- The views (a category, or a folder / system inside one) ---------------------------------
static const uint16_t xmb_tools[] = { MSG_TOOLS_STATS, MSG_TOOLS_SAVBAK, MSG_XMB_RESCAN, MSG_XMB_MORE };

static int *xmb_selp(void) {
  switch (xm.cat) {
  case XC_RECENT: return &smenu.recent.selector;
  case XC_FAVS:   return &favm.selector;
  case XC_FILES:  return &smenu.browser.selector;
  }
  return xm.level ? &xm.sel1 : &xm.sel0[xm.cat];
}

// Rows of the view. -1: it needs the library or its list first (made between frames).
static int xmb_count(void) {
  if (xmb_list_key())
    return xm.lib_state && xm.built == xmb_list_key() ? (int)xm.xcnt : -1;
  switch (xm.cat) {
  case XC_SET:    return SetGrpCNT + 1;
  case XC_RECENT: return smenu.recent.maxentries;
  case XC_FAVS:   return fav_rows();
  case XC_FILES:  return smenu.browser.dispentries;
  case XC_TOOLS:  return sizeof(xmb_tools) / sizeof(xmb_tools[0]);
  case XC_GBA:    return xm.lib_state ? (int)lib_count(XK_GBA) + 1 : -1;    // (+ scan again)
  case XC_OTHER:  return xm.lib_state ? (int)bit_count(lib_others()) : -1;
  }
  return 0;
}

// Path of a row that is a file (false otherwise). *isdir for the folders of the file browser.
static bool xmb_path(int i, char *out, bool *isdir) {
  *isdir = false;
  if (xmb_list_key()) {
    strcpy(out, xmb_xe(i)->path);
    return true;
  }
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

// Text and icon of a row.
static const char *xmb_row(int i, char *buf, unsigned *icon, const char **right) {
  *right = NULL;
  *icon = ICON_BINFILE;
  if (xmb_list_key()) {
    const t_xentry *e = xmb_xe(i);
    *icon = e->icon;
    strcpy(buf, &e->path[e->name_off]);
  } else switch (xm.cat) {
  case XC_SET:
    *icon = i == SetGrpCNT ? ICON_INFO : i ? ICON_SETTINGS : ICON_UILANG_SETTINGS;
    return msgs[lang_id][i < SetGrpCNT ? set_group_msgs[i] : sys_tab_msgs[SysTabInfo]];
  case XC_TOOLS:
    *icon = i == 2 ? ICON_FOLDER : ICON_TOOLS;
    return msgs[lang_id][xmb_tools[i]];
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
  case XC_GBA: {
    const int d = lib_nth(XK_GBA, i);
    if (d < 0) {
      *icon = ICON_TOOLS;
      return msgs[lang_id][MSG_XMB_RESCAN];
    }
    *icon = ICON_FOLDER;
    // The folder name (its path minus the last slash)
    const char *p = XA->lib[d].path;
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
    npf_snprintf(xm.cnt, sizeof(xm.cnt), "%u", (unsigned)XA->lib[d].ngba);
    *right = xm.cnt;
    return buf;
  }
  case XC_OTHER: {
    static const uint8_t kicons[XK_TXT] = { ICON_GBACART, ICON_GBCART, ICON_GBCCART, ICON_NESCART, ICON_SMSCART,
      ICON_GGCART, ICON_SGCART, ICON_SVCART, ICON_NGPCART, ICON_PCECART, ICON_SVCART };
    const int k = bit_nth(lib_others(), i);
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

static char xmb_row_initial(int i) {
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

static bool xmb_sel_path(char *path) {
  const int n = xmb_count(), s = *xmb_selp();
  bool isdir;
  return s >= 0 && s < n && xmb_path(s, path, &isdir) && !isdir;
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
  if (xm.cat == XC_FILES && smenu.browser.cpath[1])
    strcpy(title, smenu.browser.cpath);
  else if (xm.level) {
    unsigned icon;
    const char *right;
    char nb[MAX_FN_LEN];
    const int s = xm.sel0[xm.cat];
    xm.level = 0;                       // (the row of the folder / system, read at level 0)
    npf_snprintf(title, sizeof(title), "%s / %s", msgs[lang_id][MSG_XMB_C0 + xm.cat],
                 xmb_row(s, nb, &icon, &right));
    xm.level = 1;
  }
  if (xm.cat == XC_FILES && smenu.browser.cpath[1]) {
    txt_col = XP_TEXT;
    draw_text_leftovf(title, frame, XMB_IX - 4, XMB_IY + 34, SCREEN_WIDTH - XMB_IX);
    txt_col = FT_COLOR;
  } else
    xmb_text(title, frame, XMB_IX - 4, XMB_IY + 34, SCREEN_WIDTH - XMB_IX, XP_TEXT);

  // The list
  const int cnt = xmb_count();
  const int sel = *xmb_selp();
  if (cnt <= 0) {
    xmb_text(msgs[lang_id][cnt < 0 ? MSG_XMB_WAIT : MSG_XMB_EMPTY], frame, XMB_TX, XMB_LY, SCREEN_WIDTH - XMB_TX - 4, XP_TDIM);
    return;
  }
  char path[MAX_FN_LEN];
  const bool art_on = ui_art && art.loaded && art.resolved && art.key == xmb_art_key() && xmb_sel_path(path);
  const unsigned tw = (art_on ? XMB_ART_X - 6 : SCREEN_WIDTH - 4) - XMB_TX;
  const int scroll = glide(&xm.row_g, xm.cat << 1 | xm.level, MAX(0, sel - 1) * XMB_RH);
  clip_y0 = XMB_LY - 4;
  for (int i = MAX(0, scroll / XMB_RH - 1); i < cnt; i++) {
    const int y = XMB_LY + i * XMB_RH - scroll;
    if (y >= SCREEN_HEIGHT)
      break;
    if (y + 16 <= clip_y0)
      continue;
    char buf[MAX_FN_LEN];
    unsigned icon;
    const char *right;
    const char *t = xmb_row(i, buf, &icon, &right);
    if (i == sel)
      round_fill(frame, XMB_TX - 22, y - 1, tw + 24, XMB_RH, XP_HI, false);
    if (y >= clip_y0 && y + 16 <= SCREEN_HEIGHT)
      render_icon(XMB_TX - 20, y, icon);
    unsigned rw = 0;
    if (right) {
      rw = font_width(right) + 6;
      txt_col = XP_TDIM;
      draw_rightj_text(right, frame, XMB_TX + tw - 2, y);
    }
    xmb_text(t, frame, XMB_TX, y, tw - rw, i == sel ? XP_TEXT : XP_TDIM);
  }
  clip_y0 = 0;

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
static void xmb_open_sys(unsigned tab) {
  smenu.sys_tab = tab;
  if (tab < SetGrpCNT) {
    smenu.set.group = tab;
    set_sync_selector();
  }
  spop.pop_num = POPUP_SYSTEM;
  spop.anim = 0;
  smenu.anim_state = 0;
}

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
  if (xm.level && (newkeys & (KEY_BUTTLEFT | KEY_BUTTB))) {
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
    if (newkeys & KEY_BUTTA)
      xmb_open_sys(s < SetGrpCNT ? (unsigned)s : SysTabInfo);
    return;
  case XC_TOOLS:
    if (!(newkeys & KEY_BUTTA))
      return;
    if (s == 0)
      tools_open_stats();
    else if (s == 1)
      tools_open_bakgames();
    else if (s == 2)
      lib_scan();
    else
      xmb_open_sys(SysTabTools);
    return;
  }

  if (!xm.level && (xm.cat == XC_GBA || xm.cat == XC_OTHER)) {
    if (!(newkeys & (KEY_BUTTA | KEY_BUTTRIGHT)))
      return;
    if (xm.cat == XC_GBA && lib_nth(XK_GBA, s) < 0) {
      if (newkeys & KEY_BUTTA)
        lib_scan();
      return;
    }
    xm.sub = xm.cat == XC_GBA ? lib_nth(XK_GBA, s) : bit_nth(lib_others(), s);
    xm.level = 1;
    xm.sel1 = 0;
    if (xm.built != xmb_list_key())
      xmb_build(xmb_list_key());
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

// Between frames: reads the library and makes the list of the view once the cursor rests.
static bool xmb_background_work(void) {
  if (!xmb_on() || spop.pop_num || spop.qpop.message || spop.alert_msg)
    return false;
  if ((curr_pressed_keys() & keyrep) || frame_count - xm.moved < ART_DELAY_FRAMES)
    return false;
  const bool needlib = xm.cat == XC_GBA || xm.cat == XC_OTHER || xm.cat == XC_READ || xm.cat == XC_IMG;
  if (needlib && !xm.lib_state) {
    lib_need();
    return true;
  }
  const unsigned k = xmb_list_key();
  if (k && xm.built != k) {
    xmb_build(k);
    return true;
  }
  return false;
}

// The icons and the first letters (assets), into the extra area. Again after it was lost.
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
  xm.built = 0;
}

static void xmb_init(void) {
  xmb_assets();
  xm.cat = XC_RECENT;
  xm.cat_g.key = xm.row_g.key = -1;
  xm.lib_state = 0;
  xm.built = 0;
}
