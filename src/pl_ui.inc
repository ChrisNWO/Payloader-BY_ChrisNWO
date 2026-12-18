/* Payloader BY_ChrisNWO — drawing and screens. Part of payloader.c. */

/* ===================================================================== */
/* Video + drawing primitives                                            */
/* ===================================================================== */
static inline uint32_t *fb(void) { return (uint32_t *)g_buf[g_cur]; }

static void fill_rect(int x, int y, int w, int h, uint32_t c) {
  uint32_t *p = fb();
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > SCR_W) w = SCR_W - x;
  if (y + h > SCR_H) h = SCR_H - y;
  if (w <= 0 || h <= 0) return;
  for (int j = 0; j < h; j++) {
    uint32_t *row = p + (y + j) * SCR_W + x;
    for (int i = 0; i < w; i++) row[i] = c;
  }
}

static uint32_t lerp_c(uint32_t a, uint32_t b, int t, int n) {
  uint32_t r = 0xff000000;
  for (int s = 0; s < 24; s += 8) {
    int ca = (a >> s) & 0xff, cb = (b >> s) & 0xff;
    r |= (uint32_t)(ca + (cb - ca) * t / n) << s;
  }
  return r;
}

static void hgrad(int x, int y, int w, int h, uint32_t a, uint32_t b) {
  for (int i = 0; i < w; i++) fill_rect(x + i, y, 1, h, lerp_c(a, b, i, w));
}

static void vgrad(int x, int y, int w, int h, uint32_t a, uint32_t b) {
  for (int j = 0; j < h; j++) fill_rect(x, y + j, w, 1, lerp_c(a, b, j, h));
}

static void frame_rect(int x, int y, int w, int h, int t, uint32_t c) {
  fill_rect(x, y, w, t, c);
  fill_rect(x, y + h - t, w, t, c);
  fill_rect(x, y, t, h, c);
  fill_rect(x + w - t, y, t, h, c);
}

static void gold_rule(int x, int y, int w) {
  hgrad(x, y, w / 2, 2, C_BG, C_GOLD);
  hgrad(x + w / 2, y, w - w / 2, 2, C_GOLD, C_BG);
}

static void blit(int x, int y, int w, int h, const uint32_t *px) {
  uint32_t *p = fb();
  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= SCR_H) continue;
    for (int i = 0; i < w; i++) {
      int qx = x + i;
      if (qx >= 0 && qx < SCR_W) p[py * SCR_W + qx] = px[j * w + i] | 0xff000000;
    }
  }
}

/* progress / usage bar, frac in 0..1000 */
static void bar(int x, int y, int w, int h, int frac, uint32_t c) {
  fill_rect(x, y, w, h, C_PANEL2);
  fill_rect(x, y, w * clampi(frac, 0, 1000) / 1000, h, c);
  frame_rect(x, y, w, h, 1, C_GOLD_DK);
}

static int glyph_index(uint32_t cp) {
  if (cp >= 32 && cp < 127) return (int)cp - 32;
  for (int i = 95; i < FONT_COUNT; i++)
    if (font_cp[i] == cp) return i;
  return '?' - 32;
}

static const char *utf8_next(const char *s, uint32_t *cp) {
  unsigned char c = (unsigned char)*s;
  if (c < 0x80) { *cp = c; return s + 1; }
  if ((c & 0xe0) == 0xc0 && s[1]) {
    *cp = ((c & 0x1fu) << 6) | (s[1] & 0x3f);
    return s + 2;
  }
  if ((c & 0xf0) == 0xe0 && s[1] && s[2]) {
    *cp = ((c & 0x0fu) << 12) | ((s[1] & 0x3fu) << 6) | (s[2] & 0x3f);
    return s + 3;
  }
  *cp = '?';
  return s + 1;
}

static int utf8_len(const char *s) {
  int n = 0;
  uint32_t cp;
  while (*s) {
    s = utf8_next(s, &cp);
    n++;
  }
  return n;
}

/* scale: 1 = 16x32 cell. max_chars<=0: unlimited; long text ends with '…' */
static int text(int x, int y, int scale, uint32_t color, const char *s,
                int max_chars) {
  uint32_t *p = fb();
  int n = 0, total = max_chars > 0 ? utf8_len(s) : 0;
  while (*s) {
    uint32_t cp;
    if (max_chars > 0 && n >= max_chars) break;
    s = utf8_next(s, &cp);
    if (cp == '\n') cp = ' ';
    if (max_chars > 0 && total > max_chars && n == max_chars - 1) cp = 0x2026;
    const uint16_t *g = font_bits[glyph_index(cp)];
    for (int gy = 0; gy < FONT_H; gy++) {
      uint16_t bits = g[gy];
      if (!bits) continue;
      for (int gx = 0; gx < FONT_W; gx++) {
        if (!(bits & (0x8000 >> gx))) continue;
        for (int sy = 0; sy < scale; sy++) {
          int py = y + gy * scale + sy;
          if (py < 0 || py >= SCR_H) continue;
          for (int sx = 0; sx < scale; sx++) {
            int px = x + gx * scale + sx;
            if (px >= 0 && px < SCR_W) p[py * SCR_W + px] = color;
          }
        }
      }
    }
    x += FONT_W * scale;
    n++;
  }
  return x;
}

static int text_w(const char *s, int scale) { return utf8_len(s) * FONT_W * scale; }

static void text_right(int xr, int y, uint32_t c, const char *s) {
  text(xr - text_w(s, 1), y, 1, c, s, 0);
}

static void text_center(int cx, int y, int scale, uint32_t c, const char *s) {
  text(cx - text_w(s, scale) / 2, y, scale, c, s, 0);
}

/* word-wrapped text; returns number of lines drawn */
static int text_wrap(int x, int y, int maxch, int maxlines, int lh, uint32_t c,
                     const char *s) {
  char line[512];
  int lines = 0;
  while (*s && lines < maxlines) {
    const char *p = s, *cut = 0;
    int n = 0;
    uint32_t cp;
    while (*p && n < maxch) {
      const char *q = utf8_next(p, &cp);
      if (cp == '\n') { cut = p; break; }
      if (cp == ' ') cut = p;
      p = q;
      n++;
    }
    if (!*p && !(cut && *cut == '\n')) cut = p;
    else if (!cut) cut = p;
    size_t len = (size_t)(cut - s);
    if (len >= sizeof(line)) len = sizeof(line) - 1;
    memcpy(line, s, len);
    line[len] = 0;
    if (lines == maxlines - 1 && *cut) {
      /* last allowed line: ellipsis */
      text(x, y + lines * lh, 1, c, s, maxch);
      return lines + 1;
    }
    text(x, y + lines * lh, 1, c, line, 0);
    lines++;
    s = cut;
    while (*s == ' ' || *s == '\n') s++;
  }
  return lines;
}

static int badge(int x, int y, const char *k, const char *label) {
  int w = text_w(k, 1) + 16;
  fill_rect(x, y, w, 36, C_PANEL2);
  frame_rect(x, y, w, 36, 2, C_GOLD_DK);
  text(x + 8, y + 2, 1, C_GOLD_HI, k, 0);
  x = text(x + w + 10, y + 2, 1, C_DIM, label, 0);
  return x + 30;
}

#ifndef PREVIEW
/* Returns 0, or the error code. The frame buffers are allocated once; the
 * video out port is opened per on-screen session (a running game keeps it
 * busy: 0x80290009). */
static int video_init(void) {
  static int have_mem;
  uint8_t attr[64] = {0};
  int err;

  if (!have_mem) {
    int64_t phys = 0;
    void *addr = 0;
    if ((err = sceKernelAllocateDirectMemory(0, 0xffffffffffffLL, DMEM_SIZE, 0x20000, 3,
                                             &phys))) {
      log_add(C_ERR, "AllocateDirectMemory: 0x%x", err);
      return err ? err : -1;
    }
    if ((err = sceKernelMapDirectMemory(&addr, DMEM_SIZE, 0x33, 0, phys, 0x20000))) {
      log_add(C_ERR, "MapDirectMemory: 0x%x", err);
      return err ? err : -1;
    }
    g_buf[0] = addr;
    g_buf[1] = (uint8_t *)addr + FB_ALIGNED;
    have_mem = 1;
  }
  if ((g_vo = sceVideoOutOpen(0xff, 0, 0, 0)) < 0) {
    err = g_vo;
    g_vo = -1;
    log_add(C_WARN, "Экран занят (VideoOutOpen 0x%x)", err);
    return err;
  }
  sceVideoOutSetBufferAttribute(attr, 0x80000000, 1, 0, SCR_W, SCR_H, SCR_W);
  if ((err = sceVideoOutRegisterBuffers(g_vo, 0, g_buf, 2, attr))) {
    log_add(C_ERR, "RegisterBuffers: 0x%x", err);
    sceVideoOutClose(g_vo);
    g_vo = -1;
    return err;
  }
  sceVideoOutSetFlipRate(g_vo, 0);
  return 0;
}

static void video_close(void) {
  if (g_vo >= 0) sceVideoOutClose(g_vo);
  g_vo = -1;
}

static void flip(void) {
  sceVideoOutSubmitFlip(g_vo, g_cur, 1, 0);
  sceVideoOutWaitVblank(g_vo);
  g_cur ^= 1;
  g_frame++;
}
#else
static int video_init(void) {
  if (!g_buf[0]) {
    g_buf[0] = calloc(SCR_W * SCR_H, 4);
    g_buf[1] = calloc(SCR_W * SCR_H, 4);
  }
  return 0;
}
static void video_close(void) {}
static void flip(void) {
  g_cur ^= 1;
  g_frame++;
}
static void save_ppm(const char *path) {
  uint32_t *p = (uint32_t *)g_buf[g_cur ^ 1];
  FILE *f = fopen(path, "wb");
  fprintf(f, "P6 %d %d 255\n", SCR_W, SCR_H);
  for (int i = 0; i < SCR_W * SCR_H; i++) {
    uint8_t rgb[3] = {(uint8_t)(p[i] >> 16), (uint8_t)(p[i] >> 8), (uint8_t)p[i]};
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}
#endif

/* ===================================================================== */
/* Cover cache                                                           */
/* ===================================================================== */
#define COVER_W 536
#define COVER_H 300
#define NCOVERS 6
static struct {
  char path[PATH_LEN];
  uint32_t *px;
  int w, h, fail;
  uint64_t used;
} g_cov[NCOVERS];

static int cover_get(const char *path, uint32_t **px, int *w, int *h) {
  int slot = 0;
  for (int i = 0; i < NCOVERS; i++) {
    if (g_cov[i].path[0] && !strcmp(g_cov[i].path, path)) {
      g_cov[i].used = now_ms();
      if (g_cov[i].fail) return -1;
      *px = g_cov[i].px;
      *w = g_cov[i].w;
      *h = g_cov[i].h;
      return 0;
    }
    if (g_cov[i].used < g_cov[slot].used) slot = i;
  }
  free(g_cov[slot].px);
  memset(&g_cov[slot], 0, sizeof(g_cov[slot]));
  snprintf(g_cov[slot].path, PATH_LEN, "%s", path);
  g_cov[slot].used = now_ms();
  if (img_thumb(path, COVER_W, COVER_H, &g_cov[slot].px, &g_cov[slot].w, &g_cov[slot].h)) {
    g_cov[slot].fail = 1;
    log_add(C_WARN, "Обложка не читается: %s", base_name(path));
    return -1;
  }
  *px = g_cov[slot].px;
  *w = g_cov[slot].w;
  *h = g_cov[slot].h;
  return 0;
}

static void covers_flush(void) {
  for (int i = 0; i < NCOVERS; i++) {
    free(g_cov[i].px);
    memset(&g_cov[i], 0, sizeof(g_cov[i]));
  }
}

/* ===================================================================== */
/* UI state                                                              */
/* ===================================================================== */
enum { TAB_LIB, TAB_CAT, TAB_USB, TAB_AUTO, TAB_PROC, TAB_SYS, TAB_LOG, TAB_SET, NTABS };
static const char *g_tab_names[NTABS] = {"Библиотека", "Каталог", "USB",    "Автозагрузка",
                                         "Процессы",   "Система", "Журнал", "Настройки"};

/* catalog tab: filter 0 all, 1 installed, 2 updates, 3.. categories */
static int g_catf;
static int g_catview[MAX_CAT], g_ncatview;
static const char *g_catcats[32];
static int g_ncatcats;

static void cat_build_view(void) {
  g_ncatcats = 0;
  for (int k = 0; k < g_ncat; k++) {
    const char *c = cat_ru(g_cat[k].category);
    int seen = 0;
    for (int i = 0; i < g_ncatcats; i++)
      if (!strcmp(g_catcats[i], c)) seen = 1;
    if (!seen && g_ncatcats < 32) g_catcats[g_ncatcats++] = c;
  }
  if (g_catf >= 3 + g_ncatcats) g_catf = 0;
  g_ncatview = 0;
  for (int k = 0; k < g_ncat; k++) {
    cat_t *c = &g_cat[k];
    if (g_catf == 1 && c->state != CS_INSTALLED && c->state != CS_UPDATE) continue;
    if (g_catf == 2 && c->state != CS_UPDATE) continue;
    if (g_catf >= 3 && strcmp(cat_ru(c->category), g_catcats[g_catf - 3])) continue;
    g_catview[g_ncatview++] = k;
  }
}

static const char *cat_filter_name(void) {
  static char b[64];
  if (g_catf == 0) return "Все";
  if (g_catf == 1) return "Установленные";
  if (g_catf == 2) {
    snprintf(b, sizeof(b), "Обновления (%d)", g_cat_updates);
    return b;
  }
  return g_catcats[g_catf - 3];
}

static int cat_queued(const cat_t *c) {
  for (int q = 0; q < g_job.nq; q++)
    if (!strcmp(g_job.q[q].id, c->id) && !strcmp(g_job.q[q].src, g_src[c->src].url)) return 1;
  return 0;
}
static int g_tab;
static int g_info_y = 158;
static int g_sel[NTABS];
static int g_log_scroll;

#define LIST_X 70
#define LIST_Y 284
#define ROW_H 50
#define PAGE_ROWS 13
#define LIB_RIGHT 1250 /* library list ends here; details panel to the right */
#define DET_X 1290
#define DET_W 570

/* modal menu / confirm */
#define MAX_MENU 12
static struct {
  int open;
  char title[128];
  char sub[160];
  char items[MAX_MENU][112];
  int ids[MAX_MENU];
  int n, sel;
  int ctx;
  int kind;
} g_menu;

static void menu_open(int kind, int ctx, const char *title) {
  memset(&g_menu, 0, sizeof(g_menu));
  g_menu.open = 1;
  g_menu.kind = kind;
  g_menu.ctx = ctx;
  snprintf(g_menu.title, sizeof(g_menu.title), "%s", title);
}

static void menu_add(int id, const char *label) {
  if (g_menu.n >= MAX_MENU) return;
  g_menu.ids[g_menu.n] = id;
  char *dst = g_menu.items[g_menu.n++];
  size_t l = strlen(label);
  if (l >= sizeof(g_menu.items[0])) l = sizeof(g_menu.items[0]) - 1;
  memcpy(dst, label, l);
  dst[l] = 0;
  utf8_cut(dst, sizeof(g_menu.items[0]) - 1);
  /* a cut in the middle of a character */
  l = strlen(dst);
  if (l && ((unsigned char)dst[l - 1] & 0xC0) == 0xC0) dst[l - 1] = 0;
}

/* property editor (chain item / library item) */
#define MAX_ED 10
static struct {
  int open, kind, ctx, sel, n;
  int ids[MAX_ED];
  char title[128];
} g_ed;

static void draw_editor(void);      /* pl_app.inc */
static const char *ed_help(int id); /* pl_app.inc */

/* settings rows */
enum {
  S_THEME, S_AUTO, S_COUNT, S_SEQ, S_TIMEOUT, S_FAILSTOP, S_SKIP, S_PELF, S_PBIN,
  S_EXIT, S_USBROOT, S_CONFKILL, S_WEBLAN, S_CLEANSTART, S_BACKUP, S_RESTORE, S_REINSTALL, S_ALL
};
#ifdef WITH_INSTALLER
#define NSET S_ALL
#else
#define NSET (S_ALL - 1)
#endif
static int g_set_sel;

static const char *g_set_names[S_ALL] = {
    "Тема оформления",           "Автозагрузка при старте",
    "Отсчёт перед автозагрузкой", "Задержка для новых шагов",
    "Таймаут ожидания условия",  "Если условие не выполнено",
    "Пропускать уже запущенные", "Загрузчик для .elf (куда отправлять)",
    "Загрузчик для .bin (куда отправлять)",  "Сворачивать после запуска",
    "Искать в корне USB",        "Подтверждать завершение процессов",
    "Веб-интерфейс: доступ из сети",
    "Очищать безопасный мусор при запуске",
    "Резервная копия на USB",    "Восстановить с USB",
    "Установить иконку в «Медиа» заново"};
static const char *g_set_help[S_ALL] = {
    "Чёрное золото — основная; также чёрное серебро и тёмная бронза.",
    "Запускать активный профиль автозагрузки при открытии Payloader.",
    "Сколько секунд ждать перед автозагрузкой (← → — профиль, ○ — отмена).",
    "Фиксированная пауза перед новым шагом цепочки.",
    "Сколько ждать процесса/порта, прежде чем считать шаг неудачным.",
    "Продолжить цепочку или остановить её, если условие не наступило.",
    "Не запускать повторно, если процесс уже есть или порт уже открыт.",
    "Порт elfldr, куда передаётся файл (9021, как у PLK). Свои порты нагрузка открывает сама.",
    "То же для .bin. ✕ — «авто 9020→9021», L2/R2 — ±100.",
    "Сворачивать экран (Payloader остаётся в фоне) после успешного запуска.",
    "Помимо папки payloads, показывать .elf/.bin из корня флешки.",
    "Спрашивать подтверждение перед kill процесса.",
    "ВКЛ — управлять с ПК/телефона по адресу консоли (порт 8085). ВЫКЛ — только на PS5.",
    "Всё, что помечено «безопасно» во вкладке «Очистка» (без «проверьте»).",
    "✕ — сохранить настройки, профили и статистику (по желанию и нагрузки).",
    "✕ — вернуть всё из папки " BACKUP_DIR " на флешке в одно нажатие.",
    "Заново записать иконку PAYL00002, если пропала или была удалена (✕ — выполнить)."};

static void set_value(int i, char *v, size_t n) {
  switch (i) {
  case S_THEME: snprintf(v, n, "%s", T->name); break;
  case S_AUTO: snprintf(v, n, "%s", cfg.autoload_enabled ? "ВКЛ" : "ВЫКЛ"); break;
  case S_COUNT: snprintf(v, n, "%d с", cfg.autoload_delay); break;
  case S_SEQ: snprintf(v, n, "%d.%02d с", cfg.seq_delay_ms / 1000, cfg.seq_delay_ms % 1000 / 10); break;
  case S_TIMEOUT: snprintf(v, n, "%d с", cfg.wait_timeout); break;
  case S_FAILSTOP: snprintf(v, n, "%s", cfg.on_fail_stop ? "Остановить цепочку" : "Продолжить"); break;
  case S_SKIP: snprintf(v, n, "%s", cfg.skip_running ? "ВКЛ" : "ВЫКЛ"); break;
  case S_CLEANSTART: snprintf(v, n, "%s", cfg.clean_start ? "ВКЛ" : "ВЫКЛ"); break;
  case S_PELF: port_str(v, n, cfg.port_elf); break;
  case S_PBIN: port_str(v, n, cfg.port_bin); break;
  case S_EXIT: snprintf(v, n, "%s", cfg.exit_after_launch ? "ВКЛ" : "ВЫКЛ"); break;
  case S_USBROOT: snprintf(v, n, "%s", cfg.scan_usb_root ? "ВКЛ" : "ВЫКЛ"); break;
  case S_CONFKILL: snprintf(v, n, "%s", cfg.confirm_kill ? "ВКЛ" : "ВЫКЛ"); break;
  case S_WEBLAN: {
    char u[64];
    web_url(u, sizeof(u));
    snprintf(v, n, "%s · %s", g_web_lan ? "ВКЛ" : "ВЫКЛ", u + 7);
    break;
  }
  default: snprintf(v, n, "выполнить"); break;
  }
}

/* ===================================================================== */
/* Chrome                                                                */
/* ===================================================================== */
static void draw_background(void) {
  vgrad(0, 0, SCR_W, SCR_H, C_BG2, C_BG);
  for (int i = 0; i < 6; i++)
    fill_rect(SCR_W - 260 + i * 40, 0, 2, 120 - i * 18, lerp_c(C_BG2, C_GOLD_DK, 6 - i, 10));
}

static void draw_header(void) {
  char buf[96];
  fill_rect(0, 0, SCR_W, 130, C_BG);
  frame_rect(64, 28, 72, 72, 3, C_GOLD);
  frame_rect(74, 38, 52, 52, 2, C_GOLD_DK);
  text(84, 47, 1, C_GOLD_HI, "P", 0);
  text(100, 47, 1, C_GOLD, "L", 0);
  text(160, 22, 2, C_GOLD_DK, "PAYLOADER", 0);
  text(158, 20, 2, C_GOLD, "PAYLOADER", 0);
  int ax = 190 + text_w("PAYLOADER", 2);
  {
    char vb[96];
    snprintf(vb, sizeof(vb), "офлайн-менеджер нагрузок  v%s · сборка %d", PAYLOADER_VERSION, PAYLOADER_BUILD);
    text(ax, 30, 1, C_DIM, vb, 0);
  }
  text(ax, 68, 1, C_GOLD_HI, PAYLOADER_AUTHOR, 0);

  {
    char ps[32];
    port_str(ps, sizeof(ps), cfg.port_elf);
    snprintf(buf, sizeof(buf), "ОФЛАЙН · %s", ps);
  }
  int w = text_w(buf, 1) + 40;
  fill_rect(SCR_W - 70 - w, 18, w, 44, C_PANEL);
  frame_rect(SCR_W - 70 - w, 18, w, 44, 2, C_GOLD_DK);
  fill_rect(SCR_W - 70 - w + 14, 34, 12, 12, C_OK);
  text(SCR_W - 70 - w + 34, 24, 1, C_GOLD_HI, buf, 0);
  /* web UI: server state, address and port */
  {
    char u[64];
    web_url(u, sizeof(u));
    snprintf(buf, sizeof(buf), "ВЕБ · %s", g_web_ok ? u + 7 : "не запущен");
    w = text_w(buf, 1) + 40;
    fill_rect(SCR_W - 70 - w, 70, w, 44, C_PANEL);
    frame_rect(SCR_W - 70 - w, 70, w, 44, 2, C_GOLD_DK);
    fill_rect(SCR_W - 70 - w + 14, 86, 12, 12, g_web_ok ? C_OK : C_ERR);
    text(SCR_W - 70 - w + 34, 76, 1, C_GOLD_HI, buf, 0);
  }

  int x = LIST_X - 10, y = 146;
  for (int t = 0; t < NTABS; t++) {
    int tw = text_w(g_tab_names[t], 1) + 36;
    if (t == g_tab) {
      vgrad(x, y, tw, 56, C_PANEL2, C_SEL);
      fill_rect(x, y + 52, tw, 4, C_GOLD);
      text(x + 18, y + 12, 1, C_GOLD_HI, g_tab_names[t], 0);
    } else {
      text(x + 18, y + 12, 1, C_DIM, g_tab_names[t], 0);
    }
    x += tw + 4;
  }
  g_info_y = y + 12;
  gold_rule(0, 210, SCR_W);
}

static void draw_footer(void) {
  int y = SCR_H - 110;
  fill_rect(0, y, SCR_W, 110, C_BG);
  gold_rule(0, y, SCR_W);
  if (g_status[0] && g_status_ttl > 0)
    text(LIST_X, y + 14, 1, g_status_color, g_status, 110);
  int x = LIST_X;
  y += 62;
  switch (g_tab) {
  case TAB_LIB:
    x = badge(x, y, "✕", "Запуск");
    x = badge(x, y, "□", "Избранное");
    x = badge(x, y, "△", "Действия");
    x = badge(x, y, "← →", filter_name(g_filter));
    x = badge(x, y, "L3", "Сортировка");
    x = badge(x, y, "R3", "Обновить");
    break;
  case TAB_CAT:
    x = badge(x, y, "✕", "Скачать");
    x = badge(x, y, "△", "Действия");
    x = badge(x, y, "□", "Обновить всё");
    x = badge(x, y, "← →", cat_filter_name());
    x = badge(x, y, "R3", "Обновить");
    break;
  case TAB_USB:
    x = badge(x, y, "✕", "Запуск");
    x = badge(x, y, "□", "Скопировать");
    x = badge(x, y, "△", "Действия");
    x = badge(x, y, "R3", "Обновить");
    break;
  case TAB_AUTO:
    x = badge(x, y, "✕", "Запустить");
    x = badge(x, y, "L2 R2", "Профиль");
    x = badge(x, y, "□", "Условие");
    x = badge(x, y, "△", "Действия");
    x = badge(x, y, "← →", "±0.25 с");
    x = badge(x, y, "R3", "Профили");
    break;
  case TAB_PROC:
    x = badge(x, y, "△", "Завершить");
    x = badge(x, y, "R3", "Обновить");
    break;
  case TAB_SYS:
    x = badge(x, y, "✕", "Проверить загрузчик");
    x = badge(x, y, "□", "Очистка");
    x = badge(x, y, "△", "Место на диске");
    x = badge(x, y, "R3", "Обновить");
    break;
  case TAB_LOG:
    x = badge(x, y, "↑ ↓", "Прокрутка");
    break;
  case TAB_SET:
    x = badge(x, y, "← →", "Изменить");
    x = badge(x, y, "✕", "Выполнить");
    break;
  }
  (void)x;
  x = badge(SCR_W - 540, y, "L1 R1", "Вкладки");
  badge(x, y, "OPTIONS", "Свернуть");
}

/* ---------- list helpers ---------- */
static void draw_scrollbar_at(int xr, int first, int n, int rows, int rh) {
  if (n <= rows) return;
  int h = rows * rh;
  int th = h * rows / n;
  if (th < 30) th = 30;
  int ty = LIST_Y + (h - th) * first / (n - rows);
  fill_rect(xr, LIST_Y, 4, h, C_PANEL2);
  fill_rect(xr - 2, ty, 8, th, C_GOLD_DK);
}

static void draw_scrollbar(int first, int n) { draw_scrollbar_at(SCR_W - 52, first, n, PAGE_ROWS, ROW_H); }

static int list_first(int sel, int n) {
  int first = sel - PAGE_ROWS / 2;
  if (first > n - PAGE_ROWS) first = n - PAGE_ROWS;
  if (first < 0) first = 0;
  return first;
}

static void draw_row_bg_w(int y, int selected, int xr) {
  if (selected) {
    hgrad(LIST_X - 10, y, xr - LIST_X + 10, ROW_H - 4, C_SEL, C_BG);
    fill_rect(LIST_X - 10, y, 5, ROW_H - 4, C_GOLD);
  }
}

static void draw_row_bg(int y, int selected) { draw_row_bg_w(y, selected, SCR_W - LIST_X + 10); }

static void draw_empty_at(int cx, int bw, const char *l1, const char *l2, const char *l3) {
  int y = 420;
  frame_rect(cx - bw / 2, y - 40, bw, 260, 2, C_GOLD_DK);
  text_center(cx, y, 1, C_GOLD, l1);
  if (l2) text_center(cx, y + 70, 1, C_DIM, l2);
  if (l3) text_center(cx, y + 115, 1, C_DIM, l3);
}

static void draw_empty(const char *l1, const char *l2, const char *l3) {
  draw_empty_at(SCR_W / 2, 1100, l1, l2, l3);
}

static int in_any_chain(const char *path) {
  for (int p = 0; p < g_nprof; p++)
    for (int i = 0; i < g_prof[p].n; i++)
      if (!strcmp(g_prof[p].it[i].path, path)) return 1;
  return 0;
}

static int in_active_chain(const char *path) {
  for (int i = 0; i < P()->n; i++)
    if (!strcmp(P()->it[i].path, path)) return 1;
  return 0;
}

/* ===================================================================== */
/* Library                                                               */
/* ===================================================================== */
static void draw_details(item_t *it) {
  char buf[160], w[48];
  int x = DET_X, y = 236, iw = DET_W - 40, csrc, psrc;
  fill_rect(x, y, DET_W, 712, C_PANEL);
  frame_rect(x, y, DET_W, 712, 2, C_GOLD_DK);
  x += 17;
  y += 17;

  /* cover */
  uint32_t *px;
  int cw, ch;
  if (it->cover[0] && !cover_get(it->cover, &px, &cw, &ch)) {
    fill_rect(x, y, COVER_W, COVER_H, C_BG);
    blit(x + (COVER_W - cw) / 2, y + (COVER_H - ch) / 2, cw, ch, px);
  } else {
    vgrad(x, y, COVER_W, COVER_H, C_PANEL2, C_BG);
    frame_rect(x + COVER_W / 2 - 70, y + 80, 140, 140, 3, C_GOLD_DK);
    char ini[8] = {0};
    uint32_t cp;
    const char *n = utf8_next(it->name, &cp);
    memcpy(ini, it->name, (size_t)(n - it->name));
    for (char *q = ini; *q; q++)
      if (*q >= 'a' && *q <= 'z') *q -= 32;
    text_center(x + COVER_W / 2, y + 102, 3, C_GOLD, ini);
    text_center(x + COVER_W / 2, y + 240, 1, C_FAINT, "нет обложки");
  }
  frame_rect(x, y, COVER_W, COVER_H, 1, C_GOLD_DK);
  y += COVER_H + 14;

  text(x, y, 1, C_GOLD_HI, it->title[0] ? it->title : it->name, iw / 16);
  y += 38;
  buf[0] = 0;
  if (it->version[0]) snprintf(buf, sizeof(buf), "v%s", it->version);
  if (it->author[0])
    snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "%s%s", buf[0] ? " · " : "", it->author);
  const char *cat = item_cat(it, &csrc);
  int cx = text(x, y, 1, C_GOLD, cat, 18);
  if (csrc == 0) text(cx + 8, y, 1, C_FAINT, "(авто)", 0);
  if (buf[0]) text_right(x + iw, y, C_DIM, buf);
  y += 40;
  if (it->desc[0]) {
    int l = text_wrap(x, y, iw / 16, 4, 32, C_TEXT, it->desc);
    y += l * 32 + 8;
  } else {
    text(x, y, 1, C_FAINT, "Описание: положите рядом файл", 0);
    {
      char stem[128];
      snprintf(stem, sizeof(stem), "%s", it->name);
      char *dot = strrchr(stem, '.');
      if (dot) *dot = 0;
      snprintf(buf, sizeof(buf), "%.60s.json", stem);
    }
    text(x, y + 32, 1, C_FAINT, buf, iw / 16);
    y += 72;
  }
  y = 236 + 712 - 17 - 4 * 34;
  gold_rule(x, y - 10, iw);
  fmt_when(w, sizeof(w), stat_last(it->path));
  snprintf(buf, sizeof(buf), "Запусков: %d · %s", stat_count(it->path), w);
  text(x, y, 1, C_DIM, buf, iw / 16);
  y += 34;
  int port = payload_port(it->path, &psrc);
  char ps[32];
  port_str(ps, sizeof(ps), port);
  snprintf(buf, sizeof(buf), "В загрузчик :%s (%s)", ps, port_src_name(psrc));
  text(x, y, 1, psrc ? C_GOLD : C_DIM, buf, iw / 16);
  y += 34;
  if (it->wait_proc[0] || it->wait_port) {
    if (it->wait_proc[0] && it->wait_port)
      snprintf(buf, sizeof(buf), "Признак работы: %s / порт %d", it->wait_proc, it->wait_port);
    else if (it->wait_proc[0])
      snprintf(buf, sizeof(buf), "Признак работы: процесс %s", it->wait_proc);
    else
      snprintf(buf, sizeof(buf), "Признак работы: порт %d", it->wait_port);
    text(x, y, 1, C_DIM, buf, iw / 16);
  } else {
    fmt_size(w, sizeof(w), it->size);
    snprintf(buf, sizeof(buf), "%s · %s", w, it->src);
    text(x, y, 1, C_DIM, buf, iw / 16);
  }
  y += 34;
  if (it->dup >= 0) {
    snprintf(buf, sizeof(buf), "≡ Дубликат: %s", g_lib[it->dup].name);
    text(x, y, 1, C_WARN, buf, iw / 16);
  } else if (it->has_crc) {
    snprintf(buf, sizeof(buf), "CRC32 %08x · дублей нет", it->crc);
    text(x, y, 1, C_FAINT, buf, iw / 16);
  }
}

static void draw_tab_lib(void) {
  char buf[128], sz[32];
  refresh_running(); /* throttled: updates the green "running" marks */
  snprintf(buf, sizeof(buf), "%s · %s · %d из %d", filter_name(g_filter),
           g_filter == F_RECENT ? "по времени" : g_filter == F_DUPS ? "группы" : g_sort_names[g_sort],
           g_nview, g_nlib);
  if (text_w(buf, 1) > 480) /* long category name: keep clear of the tabs */
    snprintf(buf, sizeof(buf), "%.24s · %d из %d", filter_name(g_filter), g_nview, g_nlib);
  if (text_w(buf, 1) > 480) snprintf(buf, sizeof(buf), "%d из %d", g_nview, g_nlib);
  text_right(SCR_W - 80, g_info_y, C_DIM, buf);
  if (!g_nview) {
    if (g_filter == F_FAV)
      draw_empty("В избранном пусто", "Нажмите □ на нагрузке во вкладке «Все».", 0);
    else if (g_filter == F_RECENT)
      draw_empty("Вы ещё ничего не запускали", 0, 0);
    else if (g_filter == F_DUPS)
      draw_empty("Дубликатов нет", "Одинаковые по CRC32 и размеру файлы не найдены.", 0);
    else
      draw_empty("Библиотека пуста",
                 "Импортируйте нагрузки с USB (вкладка «USB / Импорт»)",
                 "или положите .elf/.bin в /data/payloader/payloads");
    return;
  }
  int sel = g_sel[TAB_LIB], first = list_first(sel, g_nview);
  text(LIST_X + 70, LIST_Y - 44, 1, C_FAINT, "Название", 0);
  text(850, LIST_Y - 44, 1, C_FAINT, "Категория", 0);
  text_right(1090, LIST_Y - 44, C_FAINT, "Зап.");
  text_right(LIB_RIGHT - 10, LIST_Y - 44, C_FAINT, "Размер");
  uint32_t prev_crc = 0;
  for (int r = 0; r < PAGE_ROWS && first + r < g_nview; r++) {
    int k = first + r;
    item_t *it = &g_lib[g_view[k]];
    int y = LIST_Y + r * ROW_H, s = k == sel;
    draw_row_bg_w(y, s, LIB_RIGHT + 10);
    if (g_filter == F_DUPS && r > 0 && it->crc != prev_crc)
      fill_rect(LIST_X + 10, y - 3, LIB_RIGHT - LIST_X - 20, 1, C_GOLD_DK);
    prev_crc = it->crc;
    if (it->running) text(LIST_X + 2, y + 6, 1, C_OK, "✓", 0);
    else if (is_fav(it->path)) text(LIST_X + 2, y + 6, 1, C_GOLD, "★", 0);
    if (is_fav(it->path) && it->running) text(LIST_X + 20, y + 6, 1, C_GOLD, "★", 0);
    if (in_active_chain(it->path)) text(LIST_X + 38, y + 6, 1, C_GOLD_DK, "A", 0);
    if (it->dup >= 0) text(LIST_X + 54, y + 6, 1, C_WARN, "≡", 0);
    const char *title = it->title[0] ? it->title : it->name;
    text(LIST_X + 70, y + 6, 1, it->running ? C_OK : (s ? C_GOLD_HI : C_TEXT), title, 44);
    text(850, y + 6, 1, it->internal ? C_GOLD_DK : C_DIM, item_cat(it, 0), 13);
    int c = stat_count(it->path);
    if (c) {
      snprintf(buf, sizeof(buf), "%d", c);
      text_right(1090, y + 6, C_DIM, buf);
    }
    fmt_size(sz, sizeof(sz), it->size);
    text_right(LIB_RIGHT - 10, y + 6, C_DIM, sz);
  }
  draw_scrollbar_at(LIB_RIGHT + 16, first, g_nview, PAGE_ROWS, ROW_H);
  draw_details(&g_lib[g_view[sel]]);
}

static void draw_chain_bar(const char *msg, int frac);
static void draw_tab_cat(void) {
  char buf[200], b2[64];
  cat_build_view();
  long age = -1;
  for (int i = 0; i < g_nsrc; i++)
    if (g_src[i].enabled && g_src[i].fetched && (age < 0 || (long)time(0) - g_src[i].fetched > age))
      age = (long)time(0) - g_src[i].fetched;
  if (age < 0) snprintf(b2, sizeof(b2), "не загружен");
  else if (age < 120) snprintf(b2, sizeof(b2), "только что");
  else if (age < 7200) snprintf(b2, sizeof(b2), "%ld мин назад", age / 60);
  else snprintf(b2, sizeof(b2), "%ld ч назад", age / 3600);
  snprintf(buf, sizeof(buf), "%d из %d · %s", g_ncatview, g_ncat, b2);
  text_right(SCR_W - 80, g_info_y, C_DIM, buf);
  if (g_job.running) {
    long long d = __atomic_load_n(&g_job.prog.done, __ATOMIC_RELAXED),
              t = __atomic_load_n(&g_job.prog.total, __ATOMIC_RELAXED);
    char a[32] = "", c[32] = "";
    if (d) fmt_bytes(a, sizeof(a), (uint64_t)d);
    if (t > 0) fmt_bytes(c, sizeof(c), (uint64_t)t);
    snprintf(buf, sizeof(buf), "%s   %s%s%s%s", g_job.label[0] ? g_job.label : "Каталог...", a, t > 0 ? " из " : "",
             c, g_job.nq ? "   (ещё в очереди)" : "");
    draw_chain_bar(buf, t > 0 ? (int)(d * 1000 / t) : -1);
  }
  if (!g_ncatview) {
    if (!g_nsrc)
      draw_empty("Нет источников каталога", "Добавьте источник в веб-интерфейсе:", "вкладка «Каталог», блок «Источники»");
    else if (!g_ncat)
      draw_empty(g_job.running ? "Загружаю каталог..." : "Каталог ещё не загружен",
                 g_job.running ? 0 : "Нажмите R3 (нужен интернет на консоли).",
                 g_src[0].err[0] ? g_src[0].err : 0);
    else
      draw_empty("В этом фильтре пусто", "← → — другой фильтр", 0);
    return;
  }
  int sel = g_sel[TAB_CAT], first = list_first(sel, g_ncatview);
  text(LIST_X + 70, LIST_Y - 44, 1, C_FAINT, "Название", 0);
  text(700, LIST_Y - 44, 1, C_FAINT, "Версия", 0);
  text(900, LIST_Y - 44, 1, C_FAINT, "Категория", 0);
  for (int r = 0; r < PAGE_ROWS && first + r < g_ncatview; r++) {
    int k = first + r;
    cat_t *c = &g_cat[g_catview[k]];
    int y = LIST_Y + r * ROW_H, s = k == sel;
    draw_row_bg_w(y, s, LIB_RIGHT + 10);
    const char *mark = "▼";
    uint32_t mc = C_DIM;
    if (cat_queued(c)) mark = "•", mc = C_GOLD;
    else if (c->state == CS_INSTALLED) mark = "✓", mc = C_OK;
    else if (c->state == CS_UPDATE) mark = "▲", mc = C_WARN;
    else if (c->state == CS_LOCAL) mark = "≡", mc = C_GOLD_DK;
    text(LIST_X + 14, y + 6, 1, mc, mark, 0);
    text(LIST_X + 70, y + 6, 1, s ? C_GOLD_HI : C_TEXT, c->name, 34);
    text(700, y + 6, 1, C_DIM, c->version, 11);
    text(900, y + 6, 1, C_GOLD_DK, cat_ru(c->category), 19);
  }
  draw_scrollbar_at(LIB_RIGHT + 16, first, g_ncatview, PAGE_ROWS, ROW_H);

  /* details */
  cat_t *c = &g_cat[g_catview[sel]];
  int x = LIB_RIGHT + 50, y = 236, iw = SCR_W - x - 60;
  fill_rect(x - 20, y - 10, iw + 40, 712, C_PANEL);
  frame_rect(x - 20, y - 10, iw + 40, 712, 2, C_GOLD_DK);
  text(x, y, 1, C_GOLD_HI, c->name, iw / 16);
  y += 40;
  text(x, y, 1, C_GOLD, cat_ru(c->category), iw / 16);
  y += 36;
  buf[0] = 0;
  snprintf(buf, sizeof(buf), "%s%s%s%s%s", c->version, c->author[0] ? " · " : "", c->author, c->date[0] ? " · " : "",
           c->date);
  text(x, y, 1, C_DIM, buf, iw / 16);
  y += 44;
  if (c->desc[0]) {
    int l = text_wrap(x, y, iw / 16, 7, 32, C_TEXT, c->desc);
    y += l * 32 + 8;
  }
  y = 236 + 712 - 17 - 4 * 34;
  gold_rule(x, y - 10, iw);
  uint32_t sc = c->state == CS_INSTALLED ? C_OK : c->state == CS_UPDATE ? C_WARN : C_GOLD;
  if (cat_queued(c)) snprintf(buf, sizeof(buf), "В очереди загрузки");
  else if (c->state == CS_UPDATE && c->lib >= 0)
    snprintf(buf, sizeof(buf), "Обновление: %s → %s", g_lib[c->lib].version, c->version);
  else
    snprintf(buf, sizeof(buf), "%s", cat_state_name(c->state));
  text(x, y, 1, sc, buf, iw / 16);
  y += 34;
  snprintf(buf, sizeof(buf), "Файл: %s", c->filename);
  text(x, y, 1, C_DIM, buf, iw / 16);
  y += 34;
  if (c->checksum[0]) snprintf(buf, sizeof(buf), "SHA-256: %.16s…", c->checksum);
  else snprintf(buf, sizeof(buf), "SHA-256 в каталоге нет");
  text(x, y, 1, c->checksum[0] ? C_FAINT : C_WARN, buf, iw / 16);
  y += 34;
  snprintf(buf, sizeof(buf), "Источник: %s", g_src[c->src].name);
  text(x, y, 1, C_FAINT, buf, iw / 16);
}

static void draw_tab_usb(void) {
  char buf[64], sz[32];
  snprintf(buf, sizeof(buf), "Найдено: %d", g_nusb);
  text_right(SCR_W - 80, g_info_y, C_DIM, buf);
  if (!g_nusb) {
    draw_empty("USB-нагрузки не найдены",
               "Подключите флешку с папкой payloads (или файлами в корне)",
               "и нажмите R3 для повторного поиска.");
    return;
  }
  int sel = g_sel[TAB_USB], first = list_first(sel, g_nusb);
  text(LIST_X + 50, LIST_Y - 44, 1, C_FAINT, "Название", 0);
  text(860, LIST_Y - 44, 1, C_FAINT, "Источник", 0);
  text(1240, LIST_Y - 44, 1, C_FAINT, "В библиотеке", 0);
  text_right(SCR_W - 80, LIST_Y - 44, C_FAINT, "Размер");
  for (int r = 0; r < PAGE_ROWS && first + r < g_nusb; r++) {
    int k = first + r, y = LIST_Y + r * ROW_H;
    item_t *it = &g_usb[k];
    draw_row_bg(y, k == sel);
    if (it->has_meta || it->cover[0]) text(LIST_X + 10, y + 6, 1, C_GOLD_DK, "•", 0);
    text(LIST_X + 50, y + 6, 1, k == sel ? C_GOLD_HI : C_TEXT, it->name, 48);
    text(860, y + 6, 1, C_DIM, it->src, 22);
    if (it->in_lib >= 0) {
      snprintf(buf, sizeof(buf), "≡ %s", g_lib[it->in_lib].name);
      text(1240, y + 6, 1, C_WARN, buf, 22);
    }
    fmt_size(sz, sizeof(sz), it->size);
    text_right(SCR_W - 80, y + 6, C_DIM, sz);
  }
  draw_scrollbar(first, g_nusb);
}

/* ===================================================================== */
/* Autoload                                                              */
/* ===================================================================== */
static void chain_cond_str(const chain_t *c, char *b, size_t n) {
  if (c->wait_kind == W_PROC)
    snprintf(b, n, "процесс %s · %dс", c->proc[0] ? c->proc : "(имя файла)", c->timeout_s);
  else if (c->wait_kind == W_PORT)
    snprintf(b, n, "порт %d · %dс", c->wait_port, c->timeout_s);
  else
    snprintf(b, n, "только пауза");
}

static void draw_tab_auto(void) {
  char buf[160];
  snprintf(buf, sizeof(buf), "При старте: %s · %d с", cfg.autoload_enabled ? "ВКЛ" : "ВЫКЛ",
           cfg.autoload_delay);
  text_right(SCR_W - 80, g_info_y, cfg.autoload_enabled ? C_GOLD : C_DIM, buf);

  /* profile switcher */
  int x = LIST_X - 10, y = 226;
  for (int p = 0; p < g_nprof; p++) {
    snprintf(buf, sizeof(buf), "%s (%d)", g_prof[p].name, g_prof[p].n);
    int w = text_w(buf, 1) + 28;
    if (x + w > SCR_W - 60) break;
    if (p == cfg.active) {
      fill_rect(x, y, w, 40, C_SEL);
      frame_rect(x, y, w, 40, 2, C_GOLD);
      text(x + 14, y + 4, 1, C_GOLD_HI, buf, 0);
    } else {
      frame_rect(x, y, w, 40, 1, C_FAINT);
      text(x + 14, y + 4, 1, C_DIM, buf, 0);
    }
    x += w + 10;
  }

  profile_t *pr = P();
  if (!pr->n) {
    snprintf(buf, sizeof(buf), "Профиль «%s» пуст", pr->name);
    draw_empty(buf, "В Библиотеке: △ → «Добавить в профиль».",
               "L2/R2 — другой профиль, R3 — управление профилями.");
    return;
  }
  int sel = g_sel[TAB_AUTO], first = list_first(sel, pr->n);
  if (first > pr->n - (PAGE_ROWS - 1)) first = pr->n - (PAGE_ROWS - 1);
  if (first < 0) first = 0;
  int ly = LIST_Y + 40;
  text(LIST_X + 50, ly - 40, 1, C_FAINT, "№   Нагрузка", 0);
  text(900, ly - 40, 1, C_FAINT, "Потом ждать", 0);
  text(1350, ly - 40, 1, C_FAINT, "Порт", 0);
  text_right(SCR_W - 80, ly - 40, C_FAINT, "Пауза перед");
  for (int r = 0; r < PAGE_ROWS - 1 && first + r < pr->n; r++) {
    int k = first + r, yy = ly + r * ROW_H;
    chain_t *c = &pr->it[k];
    int ok = file_exists(c->path);
    draw_row_bg(yy, k == sel);
    snprintf(buf, sizeof(buf), "%2d", k + 1);
    text(LIST_X + 50, yy + 6, 1, C_GOLD_DK, buf, 0);
    text(LIST_X + 110, yy + 6, 1, ok ? (k == sel ? C_GOLD_HI : C_TEXT) : C_ERR,
         base_name(c->path), 40);
    if (!ok) {
      text(900, yy + 6, 1, C_ERR, "файл не найден", 0);
    } else {
      chain_cond_str(c, buf, sizeof(buf));
      text(900, yy + 6, 1, c->wait_kind ? C_GOLD : C_FAINT, buf, 27);
    }
    int psrc, port = payload_port(c->path, &psrc);
    port_str(buf, sizeof(buf), port);
    text(1350, yy + 6, 1, psrc ? C_GOLD : C_DIM, buf, 0);
    snprintf(buf, sizeof(buf), "%s%d.%02d с%s", k == sel ? "‹ " : "", c->delay_ms / 1000,
             (c->delay_ms % 1000) / 10, k == sel ? " ›" : "");
    text_right(SCR_W - 80, yy + 6, k == sel ? C_GOLD : C_DIM, buf);
  }
  draw_scrollbar_at(SCR_W - 52, first, pr->n, PAGE_ROWS - 1, ROW_H);
}

/* ===================================================================== */
/* Processes / System / Log / Settings                                   */
/* ===================================================================== */
static void draw_tab_proc(void) {
  char buf[64];
  snprintf(buf, sizeof(buf), "Процессов: %d", g_nproc);
  text_right(SCR_W - 80, g_info_y, C_DIM, buf);
  if (!g_nproc) {
    draw_empty("Не удалось получить список процессов", 0, 0);
    return;
  }
  int sel = g_sel[TAB_PROC], first = list_first(sel, g_nproc);
  text(LIST_X + 50, LIST_Y - 44, 1, C_FAINT, "PID", 0);
  text(LIST_X + 220, LIST_Y - 44, 1, C_FAINT, "Имя", 0);
  for (int r = 0; r < PAGE_ROWS && first + r < g_nproc; r++) {
    int k = first + r, y = LIST_Y + r * ROW_H;
    int crit = proc_is_critical(g_proc[k].name);
    draw_row_bg(y, k == sel);
    snprintf(buf, sizeof(buf), "%d", g_proc[k].pid);
    text(LIST_X + 50, y + 6, 1, C_GOLD_DK, buf, 0);
    text(LIST_X + 220, y + 6, 1, k == sel ? C_GOLD_HI : C_TEXT, g_proc[k].name, 40);
    if (crit) text_right(SCR_W - 80, y + 6, C_FAINT, "системный");
  }
  draw_scrollbar(first, g_nproc);
}

static void card(int x, int y, int w, int h, const char *title) {
  fill_rect(x, y, w, h, C_PANEL);
  frame_rect(x, y, w, h, 2, C_GOLD_DK);
  text(x + 24, y + 16, 1, C_GOLD_HI, title, 0);
  gold_rule(x + 24, y + 56, w - 48);
}

static void kv(int x, int y, int w, const char *k, const char *v, uint32_t vc) {
  text(x, y, 1, C_DIM, k, 0);
  text_right(x + w, y, vc, v);
}

static uint32_t temp_color(int t) { return t < 0 ? C_FAINT : t < 70 ? C_OK : t < 85 ? C_WARN : C_ERR; }

static void draw_tab_sys(void) {
  char v[96];
  text_right(SCR_W - 80, g_info_y, C_DIM, "обновляется каждые 2 с");
  int cw = 870, x1 = LIST_X - 10, x2 = x1 + cw + 40, y1 = 236, y2 = 590;

  card(x1, y1, cw, 330, "Консоль");
  kv(x1 + 24, y1 + 80, cw - 48, "Модель", g_sys.model, C_TEXT);
  kv(x1 + 24, y1 + 124, cw - 48, "Прошивка", g_sys.fw, C_GOLD);
  if (g_sys.hen_ver[0])
    snprintf(v, sizeof(v), "%s (%s)", g_sys.hen_ver, g_sys.hen_src);
  else
    snprintf(v, sizeof(v), "%s", g_sys.hen_src[0] ? g_sys.hen_src : "не найден");
  kv(x1 + 24, y1 + 168, cw - 48, "OnionHEN", v, g_sys.hen_ver[0] ? C_GOLD : C_FAINT);
  /* loaders: 9020 = OnionHEN, 9021 = elfldr; checked with ✕ */
  static const char *st[] = {"✕ — проверить", "работает", "нет"};
  int a = g_sys.onion_loader, b = g_sys.loader_state;
  snprintf(v, sizeof(v), ":%d %s · :%d %s", PORT_ONION, st[a > 0 ? 1 : a < 0 ? 2 : 0],
           PORT_ELFLDR, st[b > 0 ? 1 : b < 0 ? 2 : 0]);
  kv(x1 + 24, y1 + 212, cw - 48, "Загрузчики", v, a > 0 ? C_OK : b > 0 ? C_GOLD : b < 0 ? C_ERR : C_DIM);
  kv(x1 + 24, y1 + 256, cw - 48, "Процесс OnionHEN",
     g_sys.hen_running ? "найден" : a > 0 ? "загрузчик :9020 открыт" : "не найден",
     g_sys.hen_running || a > 0 ? C_OK : C_WARN);

  card(x2, y1, cw, 330, "Температура");
  int tx = x2 + 24, tw = cw - 48;
  for (int k = 0; k < 2; k++) {
    int t = k ? g_sys.soc_t : g_sys.cpu_t, yy = y1 + 84 + k * 112;
    text(tx, yy, 1, C_DIM, k ? "SoC" : "CPU", 0);
    if (t >= 0) snprintf(v, sizeof(v), "%d °C", t);
    else snprintf(v, sizeof(v), "нет данных");
    text_right(tx + tw, yy, temp_color(t), v);
    bar(tx, yy + 44, tw, 18, t < 0 ? 0 : t * 10, temp_color(t));
  }

  card(x1, y2, cw, 360, "Свободное место");
  for (int i = 0; i < g_sys.ndisk && i < 4; i++) {
    disk_t *d = &g_sys.disk[i];
    char f[32], t[32];
    int yy = y2 + 80 + i * 68;
    fmt_bytes(f, sizeof(f), d->free);
    fmt_bytes(t, sizeof(t), d->total);
    snprintf(v, sizeof(v), "%s из %s", f, t);
    text(x1 + 24, yy, 1, C_DIM, d->label, 0);
    int frac = (int)(1000 - d->free * 1000 / d->total);
    text_right(x1 + cw - 24, yy, frac > 900 ? C_WARN : C_TEXT, v);
    bar(x1 + 24, yy + 38, cw - 48, 12, frac, frac > 900 ? C_WARN : C_GOLD);
  }
  if (!g_sys.ndisk) text(x1 + 24, y2 + 80, 1, C_FAINT, "statfs недоступен", 0);

  card(x2, y2, cw, 360, "Payloader");
  uint64_t up = (now_ms() - g_t_start) / 1000;
  kv(x2 + 24, y2 + 80, cw - 48, "Версия · автор", PAYLOADER_VERSION " · " PAYLOADER_AUTHOR, C_GOLD);
  {
    char u[64];
    web_url(u, sizeof(u));
    if (!g_web_ok) snprintf(u, sizeof(u), "не запущен (порт %d занят?)", WEB_PORT);
    kv(x2 + 24, y2 + 124, cw - 48, "Веб-интерфейс", u, g_web_ok ? C_OK : C_ERR);
  }
  snprintf(v, sizeof(v), "%d (дублей: %d)", g_nlib, g_ndups);
  kv(x2 + 24, y2 + 168, cw - 48, "Нагрузок в библиотеке", v, C_TEXT);
  snprintf(v, sizeof(v), "%d, активный «%s»", g_nprof, P()->name);
  kv(x2 + 24, y2 + 212, cw - 48, "Профилей", v, C_TEXT);
  snprintf(v, sizeof(v), "%d", stats_total());
  kv(x2 + 24, y2 + 256, cw - 48, "Запусков всего", v, C_TEXT);
  snprintf(v, sizeof(v), "%llu мин %02llu с", (unsigned long long)(up / 60),
           (unsigned long long)(up % 60));
  kv(x2 + 24, y2 + 300, cw - 48, "Открыт", v, C_DIM);
}

static void draw_tab_log(void) {
  text_right(SCR_W - 80, g_info_y, C_DIM, "payloader.log");
  if (!g_nlog) {
    draw_empty("Журнал пуст", 0, 0);
    return;
  }
  int rows = PAGE_ROWS + 2;
  int last = g_nlog - 1 - g_log_scroll;
  int first = last - rows + 1;
  if (first < 0) first = 0;
  for (int i = first, r = 0; i <= last; i++, r++)
    text(LIST_X, LIST_Y - 50 + r * 44, 1, g_logc[i], g_log[i], 110);
}

#define SET_ROWS 8
#define SET_RH 86
static void draw_tab_set(void) {
  char v[64], vv[96];
  int first = g_set_sel - SET_ROWS / 2;
  if (first > NSET - SET_ROWS) first = NSET - SET_ROWS;
  if (first < 0) first = 0;
  snprintf(vv, sizeof(vv), "%d / %d", g_set_sel + 1, NSET);
  text_right(SCR_W - 80, g_info_y, C_DIM, vv);
  for (int r = 0; r < SET_ROWS && first + r < NSET; r++) {
    int i = first + r, y = LIST_Y - 40 + r * SET_RH, s = i == g_set_sel;
    if (s) {
      hgrad(LIST_X - 10, y - 6, SCR_W - 2 * LIST_X + 20, SET_RH - 2, C_SEL, C_BG);
      fill_rect(LIST_X - 10, y - 6, 5, SET_RH - 2, C_GOLD);
    }
    text(LIST_X + 20, y, 1, s ? C_GOLD_HI : C_TEXT, g_set_names[i], 0);
    text(LIST_X + 20, y + 38, 1, C_FAINT, g_set_help[i], 0);
    set_value(i, v, sizeof(v));
    if (i >= S_BACKUP) snprintf(vv, sizeof(vv), "✕  %s", v);
    else snprintf(vv, sizeof(vv), "‹  %s  ›", v);
    text_right(SCR_W - 90, y + 4, s ? C_GOLD : C_DIM, vv);
  }
  /* scroll arrows */
  if (first > 0) text_center(SCR_W / 2, LIST_Y - 70, 1, C_GOLD_DK, "▲");
  if (first + SET_ROWS < NSET) text_center(SCR_W / 2, LIST_Y - 46 + SET_ROWS * SET_RH, 1, C_GOLD_DK, "▼");
}

/* ===================================================================== */
/* Modals                                                                */
/* ===================================================================== */
static void dim_screen(void) {
  uint32_t *p = fb();
  for (int i = 0; i < SCR_W * SCR_H; i++) p[i] = (p[i] >> 2) & 0xff3f3f3f;
}

static void draw_menu(void) {
  if (!g_menu.open) return;
  dim_screen();
  int w = 900, sub = g_menu.sub[0] ? 44 : 0, h = 130 + sub + g_menu.n * 62;
  /* wide enough for the longest line, up to almost the full screen */
  {
    int need = text_w(g_menu.title, 1);
    if (sub && text_w(g_menu.sub, 1) > need) need = text_w(g_menu.sub, 1);
    for (int i = 0; i < g_menu.n; i++)
      if (text_w(g_menu.items[i], 1) + 40 > need) need = text_w(g_menu.items[i], 1) + 40;
    if (need + 120 > w) w = need + 120;
    if (w > SCR_W - 80) w = SCR_W - 80;
  }
  int x = (SCR_W - w) / 2, y = (SCR_H - h) / 2;
  fill_rect(x, y, w, h, C_PANEL);
  frame_rect(x, y, w, h, 3, C_GOLD);
  frame_rect(x + 8, y + 8, w - 16, h - 16, 1, C_GOLD_DK);
  text_center(SCR_W / 2, y + 30, 1, C_GOLD_HI, g_menu.title);
  if (sub) text_center(SCR_W / 2, y + 72, 1, C_WARN, g_menu.sub);
  gold_rule(x + 40, y + 80 + sub, w - 80);
  for (int i = 0; i < g_menu.n; i++) {
    int iy = y + 98 + sub + i * 62;
    if (i == g_menu.sel) {
      fill_rect(x + 40, iy, w - 80, 54, C_SEL);
      frame_rect(x + 40, iy, w - 80, 54, 2, C_GOLD);
    }
    text_center(SCR_W / 2, iy + 10, 1, i == g_menu.sel ? C_GOLD_HI : C_TEXT, g_menu.items[i]);
  }
}

static void draw_countdown(int left_ms) {
  char buf[160];
  int cx = SCR_W / 2, y = 340, w = 1200;
  dim_screen();
  fill_rect(cx - w / 2, y, w, 380, C_PANEL);
  frame_rect(cx - w / 2, y, w, 380, 3, C_GOLD);
  frame_rect(cx - w / 2 + 8, y + 8, w - 16, 364, 1, C_GOLD_DK);
  text_center(cx, y + 30, 1, C_GOLD_HI, "АВТОЗАГРУЗКА");
  snprintf(buf, sizeof(buf), "‹  %s  ›", P()->name);
  text_center(cx, y + 80, 2, C_GOLD, buf);
  snprintf(buf, sizeof(buf), "%d", (left_ms + 999) / 1000);
  text_center(cx, y + 160, 3, C_GOLD_HI, buf);
  snprintf(buf, sizeof(buf), "Шагов в профиле: %d (%d/%d)", P()->n, cfg.active + 1, g_nprof);
  text_center(cx, y + 270, 1, C_DIM, buf);
  text_center(cx, y + 314, 1, C_DIM, "← → профиль   ✕ сейчас   ○ отмена");
}

/* bottom bar used while a chain runs; frac<0: no progress bar */
static void draw_chain_bar(const char *msg, int frac) {
  fill_rect(0, SCR_H - 176, SCR_W, 64, C_SEL);
  fill_rect(0, SCR_H - 176, SCR_W, 2, C_GOLD_DK);
  text(LIST_X, SCR_H - 170, 1, C_GOLD_HI, msg, 112);
  if (frac >= 0) fill_rect(0, SCR_H - 116, SCR_W * clampi(frac, 0, 1000) / 1000, 4, C_GOLD);
}

/* lists may change under the on-screen UI (web UI, restore, rescan) */
static void clamp_selection(void) {
  cat_build_view();
  int n[NTABS] = {g_nview, g_ncatview, g_nusb, P()->n, g_nproc, 0, 0, 0};
  for (int t = 0; t < NTABS; t++)
    if (g_sel[t] >= n[t]) g_sel[t] = n[t] ? n[t] - 1 : 0;
  if (g_set_sel >= NSET) g_set_sel = NSET - 1;
  if (cfg.active >= g_nprof) cfg.active = g_nprof ? g_nprof - 1 : 0;
}

static void render(void) {
  clamp_selection();
  draw_background();
  draw_header();
  switch (g_tab) {
  case TAB_LIB: draw_tab_lib(); break;
  case TAB_CAT: draw_tab_cat(); break;
  case TAB_USB: draw_tab_usb(); break;
  case TAB_AUTO: draw_tab_auto(); break;
  case TAB_PROC: draw_tab_proc(); break;
  case TAB_SYS: draw_tab_sys(); break;
  case TAB_LOG: draw_tab_log(); break;
  case TAB_SET: draw_tab_set(); break;
  }
  draw_footer();
  draw_editor();
  draw_menu();
  if (g_status_ttl > 0) g_status_ttl--;
}
