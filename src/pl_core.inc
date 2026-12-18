/* Payloader BY_ChrisNWO — core: utilities, config, metadata, scanning,
 * loader I/O, file operations, backup, system info. Part of payloader.c. */

/* ===================================================================== */
/* Utilities                                                             */
/* ===================================================================== */
static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
  if (ms > 0) usleep(ms * 1000);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static const char *base_name(const char *p) {
  const char *s = strrchr(p, '/');
  return s ? s + 1 : p;
}

static int has_ext(const char *name, const char *ext) {
  size_t n = strlen(name), e = strlen(ext);
  return n > e && !strcasecmp(name + n - e, ext);
}

static int is_payload_name(const char *n) {
  if (n[0] == '.') return 0;
  if (!has_ext(n, ".elf") && !has_ext(n, ".bin")) return 0;
  /* Payloader itself (any build name) and app stubs are not payloads */
  if (!strncasecmp(n, "payloader", 9) || !strcasecmp(n, "eboot.bin")) return 0;
  return 1;
}

static int file_exists(const char *p) {
  struct stat st;
  return !stat(p, &st) && S_ISREG(st.st_mode);
}

static int dir_exists(const char *p) {
  struct stat st;
  return !stat(p, &st) && S_ISDIR(st.st_mode);
}

static void mkdirs(const char *path) {
  char tmp[PATH_LEN];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = 0;
      mkdir(tmp, 0777);
      *p = '/';
    }
  }
  mkdir(tmp, 0777);
}

/* path without extension */
static void path_stem(char *out, size_t n, const char *path) {
  snprintf(out, n, "%s", path);
  char *dot = strrchr(out, '.'), *sl = strrchr(out, '/');
  if (dot && (!sl || dot > sl)) *dot = 0;
}

static void fmt_size(char *out, size_t n, long sz) {
  if (sz >= 1024 * 1024)
    snprintf(out, n, "%ld.%ld МБ", sz / (1024 * 1024),
             (sz % (1024 * 1024)) * 10 / (1024 * 1024));
  else
    snprintf(out, n, "%ld КБ", (sz + 1023) / 1024);
}

static void fmt_bytes(char *out, size_t n, uint64_t b) {
  if (b >= 1024ull * 1024 * 1024)
    snprintf(out, n, "%llu.%llu ГБ", (unsigned long long)(b >> 30),
             (unsigned long long)((b & ((1ull << 30) - 1)) * 10 >> 30));
  else if (b >= 1024ull * 1024)
    snprintf(out, n, "%llu МБ", (unsigned long long)(b >> 20));
  else
    snprintf(out, n, "%llu КБ", (unsigned long long)((b + 1023) >> 10));
}

static void fmt_when(char *out, size_t n, long t) {
  if (!t) {
    snprintf(out, n, "никогда");
    return;
  }
  time_t tt = (time_t)t;
  struct tm tmv;
  localtime_r(&tt, &tmv);
  strftime(out, n, "%d.%m.%Y %H:%M", &tmv);
}

/* ASCII lower-case basename without .elf/.bin */
static void norm_name(char *out, size_t n, const char *s) {
  snprintf(out, n, "%s", base_name(s));
  if (has_ext(out, ".elf") || has_ext(out, ".bin")) out[strlen(out) - 4] = 0;
  for (char *p = out; *p; p++)
    if (*p >= 'A' && *p <= 'Z') *p += 32;
}

/* process name vs. wanted name; ki_comm is cut to 19 chars, so prefixes
 * of 4+ characters are accepted */
static int name_match(const char *proc, const char *want) {
  char a[64], b[64];
  norm_name(a, sizeof(a), proc);
  norm_name(b, sizeof(b), want);
  if (!a[0] || !b[0]) return 0;
  if (!strcmp(a, b)) return 1;
  size_t la = strlen(a), lb = strlen(b), m = la < lb ? la : lb;
  return m >= 4 && !strncmp(a, b, m);
}

/* detached thread with an explicit stack: the default one of a payload
   thread can be small, TLS certificate checks need more */
static int spawn_thread(void *(*fn)(void *), void *arg, size_t stack) {
  pthread_attr_t at;
  pthread_t t;
  int r;
  if (pthread_attr_init(&at)) return -1;
  pthread_attr_setstacksize(&at, stack);
  r = pthread_create(&t, &at, fn, arg);
  pthread_attr_destroy(&at);
  if (!r) pthread_detach(t);
  return r;
}

/* shortens a UTF-8 string to at most max bytes without splitting a character */
static void utf8_cut(char *s, size_t max) {
  size_t l = strlen(s);
  if (l <= max) return;
  while (max && ((unsigned char)s[max] & 0xC0) == 0x80) max--;
  s[max] = 0;
}

/* ---------- klog ---------- */
/* printf from a payload does not reach /dev/klog; Sony's debug channel does
   (the same call kstuff, fps-monitor and pldmgr use). Looked up at run time so
   a missing symbol can never stop the payload from loading. */
typedef int (*debugout_fn)(int, const char *);
static debugout_fn g_debugout;
static pthread_once_t g_debugout_once = PTHREAD_ONCE_INIT;
static void debugout_init(void) {
#ifndef PREVIEW
  g_debugout = (debugout_fn)dlsym(RTLD_DEFAULT, "sceKernelDebugOutText");
#endif
}
void pl_klog(const char *fmt, ...) {
  char buf[300];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n > (int)sizeof(buf) - 2) n = (int)sizeof(buf) - 2;
  if (n == 0 || buf[n - 1] != '\n') {
    buf[n++] = '\n';
    buf[n] = 0;
  }
  pthread_once(&g_debugout_once, debugout_init);
  if (g_debugout) g_debugout(0, buf);
  else fwrite(buf, 1, (size_t)n, stdout);
}

/* ---------- log ---------- */
static void log_add(uint32_t color, const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (g_nlog == LOG_LINES) {
    memmove(g_log[0], g_log[1], sizeof(g_log[0]) * (LOG_LINES - 1));
    memmove(&g_logc[0], &g_logc[1], sizeof(g_logc[0]) * (LOG_LINES - 1));
    g_nlog--;
  }
  snprintf(g_log[g_nlog], sizeof(g_log[0]), "%s", buf);
  g_logc[g_nlog++] = color;

  pl_klog("[PAYL] %s\n", buf);
  FILE *f = fopen(LOG_PATH, "a");
  if (f) {
    time_t t = time(0);
    struct tm tmv;
    char ts[32] = "";
    localtime_r(&t, &tmv);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(f, "%s  %s\n", ts, buf);
    fclose(f);
  }
}

static void set_status(uint32_t color, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_status, sizeof(g_status), fmt, ap);
  va_end(ap);
  g_status_color = color;
  g_status_ttl = 60 * 6;
}

/* switch theme and recolour what was already logged */
static void theme_apply(int idx) {
  const theme_t *o = T, *n;
  idx = clampi(idx, 0, NTHEMES - 1);
  n = &g_themes[idx];
  for (int i = 0; i < g_nlog; i++) {
    uint32_t c = g_logc[i];
    if (c == o->acc) g_logc[i] = n->acc;
    else if (c == o->acc_hi) g_logc[i] = n->acc_hi;
    else if (c == o->acc_dk) g_logc[i] = n->acc_dk;
    else if (c == o->dim) g_logc[i] = n->dim;
    else if (c == o->text) g_logc[i] = n->text;
  }
  if (g_status_color == o->acc) g_status_color = n->acc;
  else if (g_status_color == o->dim) g_status_color = n->dim;
  T = n;
  cfg.theme = idx;
}


/* run-time symbol lookup (see payloader.c). Returns NULL if the module or
 * the function does not exist on this firmware. */
void *dyn_sym(const char *lib, const char *sym) {
#ifndef PREVIEW
  void *h, *p;
  /* already loaded with the payload (libkernel_web, libc, ...)? */
  if ((p = dlsym(RTLD_DEFAULT, sym))) return p;
  if (!lib || !(h = dlopen(lib, RTLD_LAZY))) {
    pl_klog("[PAYL] dlopen %s: not available\n", lib ? lib : "-");
    return 0;
  }
  if (!(p = dlsym(h, sym))) pl_klog("[PAYL] %s: no %s on this firmware\n", lib, sym);
  return p;
#else
  (void)lib;
  (void)sym;
  return 0;
#endif
}

/* libkernel functions that only exist in some variants of the library */
static void *kernel_sym(const char *sym) {
  void *p = dyn_sym("libkernel_sys.sprx", sym);
  if (!p) p = dyn_sym("libkernel.sprx", sym);
  return p;
}

/* System toast, same call and layout as pldmgr: 0xC30 bytes, text at 45. */
void notify(const char *fmt, ...) {
  struct {
    char pad[45];
    char msg[3075];
  } req;
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
#ifndef PREVIEW
  memset(&req, 0, sizeof(req));
  snprintf(req.msg, sizeof(req.msg), "%s\n" PAYLOADER_TITLE, msg);
  sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
#else
  (void)req;
#endif
  pl_klog("[PAYL] notify: %s\n", msg);
}

/* ---------- path lists ---------- */
static int list_find(char (*l)[PATH_LEN], int n, const char *p) {
  for (int i = 0; i < n; i++)
    if (!strcmp(l[i], p)) return i;
  return -1;
}

static void list_remove(char (*l)[PATH_LEN], int *n, int i) {
  if (i < 0 || i >= *n) return;
  memmove(l[i], l[i + 1], (size_t)(*n - i - 1) * PATH_LEN);
  (*n)--;
}

static int is_fav(const char *p) { return list_find(g_fav, g_nfav, p) >= 0; }

static void recent_push(const char *p) {
  int i = list_find(g_recent, g_nrecent, p);
  if (i >= 0) list_remove(g_recent, &g_nrecent, i);
  if (g_nrecent == 10) g_nrecent--;
  memmove(g_recent[1], g_recent[0], (size_t)g_nrecent * PATH_LEN);
  snprintf(g_recent[0], PATH_LEN, "%s", p);
  g_nrecent++;
}

/* ===================================================================== */
/* Tiny JSON reader for flat name.json files                             */
/* ===================================================================== */
static const char *js_ws(const char *p) {
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
  return p;
}

static int js_hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* p points at '"'; copies the decoded string (UTF-8) into out */
static const char *js_str(const char *p, char *out, size_t n) {
  size_t j = 0;
  if (*p != '"') return 0;
  for (p++; *p && *p != '"'; p++) {
    unsigned cp = (unsigned char)*p;
    if (*p == '\\') {
      p++;
      switch (*p) {
      case 'n': cp = '\n'; break;
      case 't': cp = ' '; break;
      case 'r': cp = ' '; break;
      case 'b': case 'f': cp = ' '; break;
      case 'u': {
        int h[4];
        for (int k = 0; k < 4; k++)
          if ((h[k] = js_hex(p[1 + k])) < 0) return 0;
        cp = (unsigned)(h[0] << 12 | h[1] << 8 | h[2] << 4 | h[3]);
        p += 4;
        break;
      }
      case 0: return 0;
      default: cp = (unsigned char)*p; break;
      }
      if (cp >= 0x80) { /* encode as UTF-8 */
        char u[3];
        int ul;
        if (cp < 0x800) {
          u[0] = (char)(0xc0 | cp >> 6);
          u[1] = (char)(0x80 | (cp & 0x3f));
          ul = 2;
        } else {
          u[0] = (char)(0xe0 | cp >> 12);
          u[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
          u[2] = (char)(0x80 | (cp & 0x3f));
          ul = 3;
        }
        for (int k = 0; k < ul; k++)
          if (j + 1 < n) out[j++] = u[k];
        continue;
      }
    }
    if (j + 1 < n) out[j++] = (char)cp;
  }
  if (*p != '"') return 0;
  if (n) out[j < n ? j : n - 1] = 0;
  return p + 1;
}

static const char *js_skip(const char *p) {
  p = js_ws(p);
  if (*p == '"') {
    char tmp[2];
    return js_str(p, tmp, sizeof(tmp));
  }
  if (*p == '{' || *p == '[') {
    int depth = 0;
    for (; *p; p++) {
      if (*p == '"') {
        char tmp[2];
        if (!(p = js_str(p, tmp, sizeof(tmp)))) return 0;
        p--;
      } else if (*p == '{' || *p == '[') depth++;
      else if (*p == '}' || *p == ']') {
        if (--depth == 0) return p + 1;
      }
    }
    return 0;
  }
  while (*p && *p != ',' && *p != '}' && *p != ']') p++;
  return p;
}

static int key_is(const char *k, const char *a, const char *b) {
  return !strcasecmp(k, a) || (b && !strcasecmp(k, b));
}

/* Fills metadata fields of it from a JSON object. Unknown keys ignored. */
static int meta_parse(item_t *it, const char *dir, const char *p) {
  char key[32], val[640];
  p = js_ws(p);
  if (*p++ != '{') return -1;
  for (;;) {
    p = js_ws(p);
    if (*p == '}') return 0;
    if (!(p = js_str(p, key, sizeof(key)))) return -1;
    p = js_ws(p);
    if (*p++ != ':') return -1;
    p = js_ws(p);
    if (*p == '"') {
      if (!(p = js_str(p, val, sizeof(val)))) return -1;
      if (key_is(key, "title", "name")) snprintf(it->title, sizeof(it->title), "%s", val);
      else if (key_is(key, "description", "desc")) snprintf(it->desc, sizeof(it->desc), "%s", val);
      else if (key_is(key, "category", "cat")) snprintf(it->category, sizeof(it->category), "%s", val);
      else if (key_is(key, "version", "ver")) snprintf(it->version, sizeof(it->version), "%s", val);
      else if (key_is(key, "author", 0)) snprintf(it->author, sizeof(it->author), "%s", val);
      else if (key_is(key, "wait_proc", "process")) snprintf(it->wait_proc, sizeof(it->wait_proc), "%s", val);
      else if (key_is(key, "catalog_id", 0)) snprintf(it->cat_id, sizeof(it->cat_id), "%s", val);
      else if (key_is(key, "catalog_source", 0)) snprintf(it->cat_src, sizeof(it->cat_src), "%s", val);
      else if (key_is(key, "sha256", 0)) snprintf(it->cat_sha, sizeof(it->cat_sha), "%s", val);
      else if (key_is(key, "last_update", 0)) snprintf(it->cat_date, sizeof(it->cat_date), "%s", val);
      else if (key_is(key, "cover", "icon")) {
        if (val[0] == '/') snprintf(it->cover, sizeof(it->cover), ROOT "%s", val);
        else snprintf(it->cover, sizeof(it->cover), "%s/%s", dir, val);
      } else if (key_is(key, "port", 0)) it->port = atoi(val);
      else if (key_is(key, "wait_port", 0)) it->wait_port = atoi(val);
      else if (key_is(key, "wait_timeout", "timeout")) it->wait_timeout = atoi(val);
    } else if ((*p >= '0' && *p <= '9') || *p == '-') {
      int v = atoi(p);
      if (key_is(key, "port", 0)) it->port = v;
      else if (key_is(key, "wait_port", 0)) it->wait_port = v;
      else if (key_is(key, "wait_timeout", "timeout")) it->wait_timeout = v;
      if (!(p = js_skip(p))) return -1;
    } else {
      if (!(p = js_skip(p))) return -1;
    }
    p = js_ws(p);
    if (*p == ',') p++;
    else if (*p == '}') return 0;
    else return -1;
  }
}

static int read_small_file(const char *path, char *buf, size_t n) {
  int fd = open(path, O_RDONLY);
  ssize_t r, tot = 0;
  if (fd < 0) return -1;
  while (tot + 1 < (ssize_t)n && (r = read(fd, buf + tot, n - 1 - (size_t)tot)) > 0)
    tot += r;
  close(fd);
  buf[tot] = 0;
  return (int)tot;
}

/* name.json (or name.elf.json) and cover next to the payload */
static void meta_load(item_t *it) {
  char stem[PATH_LEN], j[PATH_LEN + 8], dir[PATH_LEN];
  static char buf[8192];
  it->has_meta = 0;
  it->title[0] = it->version[0] = it->author[0] = it->category[0] = 0;
  it->desc[0] = it->cover[0] = it->wait_proc[0] = 0;
  it->cat_id[0] = it->cat_src[0] = it->cat_sha[0] = it->cat_date[0] = 0;
  it->port = it->wait_port = it->wait_timeout = 0;

  path_stem(stem, sizeof(stem), it->path);
  snprintf(dir, sizeof(dir), "%s", it->path);
  *strrchr(dir, '/') = 0;

  snprintf(j, sizeof(j), "%s.json", stem);
  if (!file_exists(j)) snprintf(j, sizeof(j), "%s.json", it->path);
  if (file_exists(j) && read_small_file(j, buf, sizeof(buf)) > 0) {
    if (meta_parse(it, dir, buf) == 0) it->has_meta = 1;
    else log_add(C_WARN, "Ошибка в %s — проверьте синтаксис JSON", base_name(j));
  }
  if (it->cover[0] && !file_exists(it->cover)) it->cover[0] = 0;
  if (!it->cover[0]) {
    static const char *ext[] = {".png", ".jpg", ".jpeg"};
    for (int k = 0; k < 3 && !it->cover[0]; k++) {
      snprintf(j, sizeof(j), "%s%s", stem, ext[k]);
      if (file_exists(j)) snprintf(it->cover, sizeof(it->cover), "%s", j);
    }
  }
  /* built-in knowledge for OnionHEN when there is no name.json: it must be
   * sent to elfldr (9021) and is up when its own loader opens 9020 */
  {
    char n[128];
    norm_name(n, sizeof(n), it->name);
    if (strstr(n, "onionhen")) {
      if (!it->port) it->port = PORT_ELFLDR;
      if (!it->wait_port && !it->wait_proc[0]) it->wait_port = PORT_ONION;
      if (!it->wait_timeout) it->wait_timeout = 45; /* it waits up to 30 s for kstuff */
      if (!it->category[0]) snprintf(it->category, sizeof(it->category), "Джейлбрейк");
      if (!it->desc[0])
        snprintf(it->desc, sizeof(it->desc), "Homebrew enabler. Отправляется в elfldr :9021 "
                 "после kstuff; готов, когда открыт его загрузчик :9020.");
    }
  }
  it->port = clampi(it->port, 0, 65535);
  it->wait_port = clampi(it->wait_port, 0, 65535);
}

/* ===================================================================== */
/* Categories                                                            */
/* ===================================================================== */
static pref_t *pref_get(const char *path, int create) {
  for (int i = 0; i < g_npref; i++)
    if (!strcmp(g_pref[i].path, path)) return &g_pref[i];
  if (!create || g_npref >= MAX_PREFS) return 0;
  pref_t *p = &g_pref[g_npref++];
  memset(p, 0, sizeof(*p));
  snprintf(p->path, sizeof(p->path), "%s", path);
  return p;
}

static const char *guess_cat(const char *name) {
  static const struct {
    const char *k, *c;
  } tab[] = {
      {"onionhen", "Джейлбрейк"}, {"etahen", "Джейлбрейк"},
      {"kstuff", "Джейлбрейк"},
      {"byepervisor", "Джейлбрейк"}, {"elfldr", "Джейлбрейк"},
      {"jailbreak", "Джейлбрейк"}, {"ftp", "Сервисы"},
      {"websrv", "Сервисы"}, {"shsrv", "Сервисы"},
      {"klog", "Сервисы"}, {"srv", "Сервисы"},
      {"dump", "Дамп"}, {"cheat", "Читы"},
      {"trainer", "Читы"}, {"mod-menu", "Читы"},
      {"modmenu", "Читы"}, {"debug", "Отладка"},
      {"fan", "Утилиты"}, {"fake", "Утилиты"},
      {"offact", "Утилиты"}, {"itemz", "Утилиты"},
      {"version", "Утилиты"}, {"backup", "Утилиты"},
  };
  char n[128];
  norm_name(n, sizeof(n), name);
  for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
    if (strstr(n, tab[i].k)) return tab[i].c;
  return "Прочее";
}

/* effective category: user choice > json > guess by name */
static const char *item_cat(const item_t *it, int *src) {
  pref_t *p = pref_get(it->path, 0);
  if (p && p->cat[0]) {
    if (src) *src = 2;
    return p->cat;
  }
  if (it->category[0]) {
    if (src) *src = 1;
    return it->category;
  }
  if (src) *src = 0;
  return guess_cat(it->name);
}

static void build_cats(void) {
  g_ncats = 0;
  /* standard order first, then custom json categories */
  for (int s = 0; s < NSTDCATS; s++)
    for (int i = 0; i < g_nlib; i++)
      if (!strcmp(item_cat(&g_lib[i], 0), g_std_cats[s])) {
        snprintf(g_cats[g_ncats++], 32, "%s", g_std_cats[s]);
        break;
      }
  for (int i = 0; i < g_nlib && g_ncats < MAX_CATS; i++) {
    const char *c = item_cat(&g_lib[i], 0);
    int known = 0;
    for (int k = 0; k < g_ncats; k++)
      if (!strcmp(g_cats[k], c)) known = 1;
    if (!known) snprintf(g_cats[g_ncats++], 32, "%s", c);
  }
}

/* ===================================================================== */
/* Statistics                                                            */
/* ===================================================================== */
static stat_t *stat_get(const char *path, int create) {
  for (int i = 0; i < g_nstat; i++)
    if (!strcmp(g_stat[i].path, path)) return &g_stat[i];
  if (!create) return 0;
  if (g_nstat >= MAX_STATS) { /* drop the oldest entry */
    int o = 0;
    for (int i = 1; i < g_nstat; i++)
      if (g_stat[i].last < g_stat[o].last) o = i;
    g_stat[o] = g_stat[--g_nstat];
  }
  stat_t *s = &g_stat[g_nstat++];
  memset(s, 0, sizeof(*s));
  snprintf(s->path, sizeof(s->path), "%s", path);
  return s;
}

static int stat_count(const char *path) {
  stat_t *s = stat_get(path, 0);
  return s ? s->count : 0;
}

static long stat_last(const char *path) {
  stat_t *s = stat_get(path, 0);
  return s ? s->last : 0;
}

static int stats_total(void) {
  int t = 0;
  for (int i = 0; i < g_nstat; i++) t += g_stat[i].count;
  return t;
}

static void stats_save(void) {
  FILE *f = fopen(STATS_PATH ".tmp", "w");
  if (!f) return;
  fprintf(f, "# " PAYLOADER_TITLE " stats: count|last_unix_time|path\n");
  for (int i = 0; i < g_nstat; i++)
    fprintf(f, "%d|%ld|%s\n", g_stat[i].count, g_stat[i].last, g_stat[i].path);
  fflush(f);
  fsync(fileno(f));
  fclose(f);
  rename(STATS_PATH ".tmp", STATS_PATH);
}

static void stats_load(void) {
  char line[PATH_LEN + 64];
  FILE *f = fopen(STATS_PATH, "r");
  g_nstat = 0;
  if (!f) return;
  while (fgets(line, sizeof(line), f) && g_nstat < MAX_STATS) {
    char *nl = strchr(line, '\n'), *a, *b;
    if (nl) *nl = 0;
    if (line[0] == '#' || !(a = strchr(line, '|')) || !(b = strchr(a + 1, '|')))
      continue;
    stat_t *s = &g_stat[g_nstat++];
    s->count = atoi(line);
    s->last = strtol(a + 1, 0, 10);
    snprintf(s->path, sizeof(s->path), "%s", b + 1);
  }
  fclose(f);
}

static void stats_bump(const char *path) {
  stat_t *s = stat_get(path, 1);
  s->count++;
  s->last = (long)time(0);
  stats_save();
}

/* ===================================================================== */
/* Config (profiles, per-payload settings)                               */
/* ===================================================================== */
static void profile_add(const char *name) {
  if (g_nprof >= MAX_PROFILES) return;
  memset(&g_prof[g_nprof], 0, sizeof(profile_t));
  snprintf(g_prof[g_nprof].name, sizeof(g_prof[0].name), "%s", name);
  g_nprof++;
}

static int cfg_save(void) {
  mkdirs(BASE_DIR); /* make sure /data/payloader exists before writing */
  FILE *f = fopen(CFG_PATH ".tmp", "w");
  if (!f) return -1;
  fprintf(f, "# " PAYLOADER_TITLE " %s config\n", PAYLOADER_VERSION);
  fprintf(f, "cfgver=4\n");
  fprintf(f, "theme=%d\n", cfg.theme);
  fprintf(f, "autoload_enabled=%d\n", cfg.autoload_enabled);
  fprintf(f, "autoload_delay=%d\n", cfg.autoload_delay);
  fprintf(f, "seq_delay_ms=%d\n", cfg.seq_delay_ms);
  fprintf(f, "wait_timeout=%d\n", cfg.wait_timeout);
  fprintf(f, "on_fail_stop=%d\n", cfg.on_fail_stop);
  fprintf(f, "skip_running=%d\n", cfg.skip_running);
  fprintf(f, "cat_check_start=%d\n", cfg.cat_check_start);
  fprintf(f, "clean_start=%d\n", cfg.clean_start);
  for (int i = 0; i < g_nsrc; i++) fprintf(f, "catsrc=%d|%s\n", g_src[i].enabled, g_src[i].url);
  fprintf(f, "port_elf=%d\n", cfg.port_elf);
  fprintf(f, "port_bin=%d\n", cfg.port_bin);
  fprintf(f, "exit_after_launch=%d\n", cfg.exit_after_launch);
  fprintf(f, "scan_usb_root=%d\n", cfg.scan_usb_root);
  fprintf(f, "confirm_kill=%d\n", cfg.confirm_kill);
  fprintf(f, "active_profile=%d\n", cfg.active);
  fprintf(f, "web_lan=%d\n", g_web_lan);
  for (int i = 0; i < g_nfav; i++) fprintf(f, "fav=%s\n", g_fav[i]);
  for (int i = 0; i < g_nrecent; i++) fprintf(f, "recent=%s\n", g_recent[i]);
  for (int i = 0; i < g_npref; i++)
    if (g_pref[i].port || g_pref[i].cat[0])
      fprintf(f, "pref=%d|%s|%s\n", g_pref[i].port, g_pref[i].cat, g_pref[i].path);
  fprintf(f, "# profile=name, then item=delay_ms|wait(0 none,1 proc,2 port)|"
             "port|timeout_s|skip|process|path\n");
  for (int p = 0; p < g_nprof; p++) {
    fprintf(f, "profile=%s\n", g_prof[p].name);
    for (int i = 0; i < g_prof[p].n; i++) {
      chain_t *c = &g_prof[p].it[i];
      fprintf(f, "item=%d|%d|%d|%d|%d|%s|%s\n", c->delay_ms, c->wait_kind,
              c->wait_port, c->timeout_s, c->skip, c->proc, c->path);
    }
  }
  fflush(f);
  fsync(fileno(f));
  fclose(f);
  if (rename(CFG_PATH ".tmp", CFG_PATH)) return -1;
  return 0;
}

/* splits "a|b|c" in place; returns number of fields */
static int split_bar(char *s, char **f, int max) {
  int n = 0;
  f[n++] = s;
  while (n < max && (s = strchr(s, '|'))) {
    *s++ = 0;
    f[n++] = s;
  }
  return n;
}

static void chain_init(chain_t *c, const char *path) {
  memset(c, 0, sizeof(*c));
  snprintf(c->path, sizeof(c->path), "%s", path);
  c->timeout_s = cfg.wait_timeout;
  c->skip = 1;
}

static void cfg_load(void) {
  char line[PATH_LEN + 128];
  FILE *f = fopen(CFG_PATH, "r");
  int legacy = 0, cfgver = 0, had_file = f != 0;
  if (f) {
    while (fgets(line, sizeof(line), f)) {
      char *v, *nl = strchr(line, '\n');
      if (nl) *nl = 0;
      if (line[0] == '#' || !(v = strchr(line, '='))) continue;
      *v++ = 0;
      if (!strcmp(line, "cfgver")) cfgver = atoi(v);
      else if (!strcmp(line, "theme")) cfg.theme = clampi(atoi(v), 0, NTHEMES - 1);
      else if (!strcmp(line, "autoload_enabled")) cfg.autoload_enabled = atoi(v) != 0;
      else if (!strcmp(line, "autoload_delay")) cfg.autoload_delay = clampi(atoi(v), 0, 30);
      else if (!strcmp(line, "seq_delay_ms")) cfg.seq_delay_ms = clampi(atoi(v), 0, 30000);
      else if (!strcmp(line, "wait_timeout")) cfg.wait_timeout = clampi(atoi(v), 1, 120);
      else if (!strcmp(line, "on_fail_stop")) cfg.on_fail_stop = atoi(v) != 0;
      else if (!strcmp(line, "skip_running")) cfg.skip_running = atoi(v) != 0;
      else if (!strcmp(line, "cat_check_start")) cfg.cat_check_start = atoi(v) != 0;
      else if (!strcmp(line, "clean_start")) cfg.clean_start = atoi(v) != 0;
      else if (!strcmp(line, "catsrc") && g_nsrc < MAX_SRC) {
        char *fl[2];
        if (split_bar(v, fl, 2) < 2 || !fl[1][0]) continue;
        src_t *s = &g_src[g_nsrc++];
        memset(s, 0, sizeof(*s));
        s->enabled = atoi(fl[0]) != 0;
        snprintf(s->url, sizeof(s->url), "%s", fl[1]);
      }
      else if (!strcmp(line, "port_elf")) cfg.port_elf = clampi(atoi(v), 0, 65535);
      else if (!strcmp(line, "port_bin")) cfg.port_bin = clampi(atoi(v), 0, 65535);
      else if (!strcmp(line, "exit_after_launch")) cfg.exit_after_launch = atoi(v) != 0;
      else if (!strcmp(line, "scan_usb_root")) cfg.scan_usb_root = atoi(v) != 0;
      else if (!strcmp(line, "confirm_kill")) cfg.confirm_kill = atoi(v) != 0;
      else if (!strcmp(line, "active_profile")) cfg.active = atoi(v);
      else if (!strcmp(line, "web_lan")) g_web_lan = atoi(v) != 0;
      else if (!strcmp(line, "fav") && g_nfav < MAX_LIST)
        snprintf(g_fav[g_nfav++], PATH_LEN, "%s", v);
      else if (!strcmp(line, "recent") && g_nrecent < 10)
        snprintf(g_recent[g_nrecent++], PATH_LEN, "%s", v);
      else if (!strcmp(line, "pref")) {
        char *fl[3];
        if (split_bar(v, fl, 3) < 3) continue;
        pref_t *p = pref_get(fl[2], 1);
        if (!p) continue;
        p->port = clampi(atoi(fl[0]), 0, 65535);
        snprintf(p->cat, sizeof(p->cat), "%s", fl[1]);
      } else if (!strcmp(line, "profile")) {
        profile_add(v[0] ? v : "Профиль");
      } else if (!strcmp(line, "item") && g_nprof) {
        char *fl[7];
        profile_t *pr = &g_prof[g_nprof - 1];
        if (split_bar(v, fl, 7) < 7 || pr->n >= MAX_CHAIN) continue;
        chain_t *c = &pr->it[pr->n++];
        chain_init(c, fl[6]);
        c->delay_ms = clampi(atoi(fl[0]), 0, 60000);
        c->wait_kind = clampi(atoi(fl[1]), W_NONE, W_PORT);
        c->wait_port = clampi(atoi(fl[2]), 0, 65535);
        c->timeout_s = clampi(atoi(fl[3]), 1, 120);
        c->skip = atoi(fl[4]) != 0;
        snprintf(c->proc, sizeof(c->proc), "%s", fl[5]);
      } else if (!strcmp(line, "auto")) {
        /* v2.0 format: auto=delay|path -> first profile */
        char *bar = strchr(v, '|');
        if (!bar) continue;
        *bar = 0;
        if (!g_nprof) profile_add(g_profile_names[0]);
        profile_t *pr = &g_prof[0];
        if (pr->n >= MAX_CHAIN) continue;
        chain_init(&pr->it[pr->n], bar + 1);
        pr->it[pr->n++].delay_ms = clampi(atoi(v), 0, 60000);
        legacy = 1;
      }
    }
    fclose(f);
  }
  /* first start (no profile in the file yet): three ready-made profiles.
   * Profiles the user deleted later must not come back. */
  if (!g_nprof)
    for (int i = 0; i < 3; i++) profile_add(g_profile_names[i]);
  else if (legacy && g_nprof == 1)
    for (int i = 1; i < 3; i++) profile_add(g_profile_names[i]);
  /* configs before 3.0 build 4: loader port "auto" -> 9021 (what pldmgr
   * uses), web UI reachable from the network */
  if (had_file && cfgver < 3) {
    if (!cfg.port_elf) cfg.port_elf = PORT_ELFLDR;
    if (!cfg.port_bin) cfg.port_bin = PORT_ELFLDR;
    g_web_lan = 1;
  }
  /* configs before build 6 (or none): PLK's catalog as the first source.
     A user who removed every source later keeps it that way. */
  if ((!had_file || cfgver < 4) && !g_nsrc) {
    memset(&g_src[0], 0, sizeof(g_src[0]));
    snprintf(g_src[0].url, sizeof(g_src[0].url), "%s", DEFAULT_SRC);
    g_src[0].enabled = 1;
    g_nsrc = 1;
  }
  cfg.active = clampi(cfg.active, 0, g_nprof - 1);
  theme_apply(cfg.theme);
  if (legacy) {
    log_add(C_GOLD, "Цепочка из версии 2.x перенесена в профиль «%s»", g_prof[0].name);
    cfg_save();
  }
}

/* forget everything loaded from config/stats (used by restore) */
static void state_reset(void) {
  g_nfav = g_nrecent = g_nprof = g_npref = g_nstat = g_nsrc = 0;
  cfg_defaults();
}

/* ===================================================================== */
/* CRC32 + duplicate finder                                              */
/* ===================================================================== */
static uint32_t crc_tab[256];

static void crc_init(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    crc_tab[i] = c;
  }
}

static int file_crc(const char *p, uint32_t *out) {
  uint32_t c = 0xffffffffu;
  int fd = open(p, O_RDONLY);
  ssize_t r;
  if (fd < 0) return -1;
  while ((r = read(fd, g_io, sizeof(g_io))) > 0)
    for (ssize_t i = 0; i < r; i++) c = crc_tab[(c ^ g_io[i]) & 0xff] ^ (c >> 8);
  close(fd);
  if (r < 0) return -1;
  *out = ~c;
  return 0;
}

/* cache: size|mtime|crc|path, so the library is not re-read every start */
typedef struct {
  long size, mtime;
  uint32_t crc;
  char path[PATH_LEN];
} crc_ent_t;
static crc_ent_t g_crcc[MAX_ITEMS];
static int g_ncrcc, g_crcc_loaded, g_crcc_dirty;

static void crc_cache_load(void) {
  char line[PATH_LEN + 64];
  FILE *f;
  g_crcc_loaded = 1;
  g_ncrcc = 0;
  if (!(f = fopen(CRC_CACHE_PATH, "r"))) return;
  while (fgets(line, sizeof(line), f) && g_ncrcc < MAX_ITEMS) {
    char *fl[4], *nl = strchr(line, '\n');
    if (nl) *nl = 0;
    if (split_bar(line, fl, 4) < 4) continue;
    crc_ent_t *e = &g_crcc[g_ncrcc++];
    e->size = strtol(fl[0], 0, 10);
    e->mtime = strtol(fl[1], 0, 10);
    e->crc = (uint32_t)strtoull(fl[2], 0, 16);
    snprintf(e->path, sizeof(e->path), "%s", fl[3]);
  }
  fclose(f);
}

static void crc_cache_save(void) {
  FILE *f;
  if (!g_crcc_dirty || !(f = fopen(CRC_CACHE_PATH ".tmp", "w"))) return;
  for (int i = 0; i < g_nlib; i++)
    if (g_lib[i].has_crc)
      fprintf(f, "%ld|%ld|%08x|%s\n", g_lib[i].size, g_lib[i].mtime,
              g_lib[i].crc, g_lib[i].path);
  fclose(f);
  rename(CRC_CACHE_PATH ".tmp", CRC_CACHE_PATH);
  g_crcc_dirty = 0;
}

static void item_crc(item_t *it, int use_cache) {
  if (it->has_crc) return;
  if (use_cache) {
    if (!g_crcc_loaded) crc_cache_load();
    for (int i = 0; i < g_ncrcc; i++)
      if (g_crcc[i].size == it->size && g_crcc[i].mtime == it->mtime &&
          !strcmp(g_crcc[i].path, it->path)) {
        it->crc = g_crcc[i].crc;
        it->has_crc = 1;
        return;
      }
  }
  if (!file_crc(it->path, &it->crc)) {
    it->has_crc = 1;
    if (use_cache) g_crcc_dirty = 1;
  }
}

static int lib_find_crc(uint32_t crc, long size, int not_idx) {
  for (int i = 0; i < g_nlib; i++)
    if (i != not_idx && g_lib[i].has_crc && g_lib[i].crc == crc && g_lib[i].size == size)
      return i;
  return -1;
}

static void find_dups(void) {
  g_ndups = 0;
  for (int i = 0; i < g_nlib; i++) {
    item_crc(&g_lib[i], 1);
    g_lib[i].dup = -1;
  }
  for (int i = 0; i < g_nlib; i++) {
    if (!g_lib[i].has_crc) continue;
    g_lib[i].dup = lib_find_crc(g_lib[i].crc, g_lib[i].size, i);
    if (g_lib[i].dup >= 0) g_ndups++;
  }
  crc_cache_save();
}

/* ===================================================================== */
/* Scanning                                                              */
/* ===================================================================== */
static int item_cmp(const void *a, const void *b) {
  const item_t *x = a, *y = b;
  if (x->internal != y->internal) return y->internal - x->internal;
  return strcasecmp(x->name, y->name);
}

static int scan_dir(const char *dir, const char *label, int internal,
                    item_t *out, int n, int max) {
  DIR *d = opendir(dir);
  struct dirent *e;
  if (!d) return n;
  while ((e = readdir(d)) && n < max) {
    struct stat st;
    item_t *it = &out[n];
    if (!is_payload_name(e->d_name)) continue;
    snprintf(it->path, sizeof(it->path), "%s/%s", dir, e->d_name);
    if (stat(it->path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) continue;
    int dup = 0;
    for (int i = 0; i < n; i++)
      if (!strcmp(out[i].path, it->path)) dup = 1;
    if (dup) continue;
    snprintf(it->name, sizeof(it->name), "%s", e->d_name);
    it->src = label;
    it->size = (long)st.st_size;
    it->mtime = (long)st.st_mtime;
    it->internal = internal;
    it->has_crc = 0;
    it->dup = it->in_lib = -1;
    meta_load(it);
    n++;
  }
  closedir(d);
  return n;
}

static void cat_states(void); /* pl_catalog.inc: indices into g_lib change here */
static void scan_library(void) {
  static const char *labels[] = {"внутр. память", "/data/payloader",
                                 "/data/payloads", "OnionHEN",
                                 "PLK (загруженные)", "PLK (из репозитория)"};
  g_nlib = 0;
  for (int i = 0; i < NLIBDIRS; i++)
    g_nlib = scan_dir(g_lib_dirs[i], labels[i], i == 0, g_lib, g_nlib, MAX_ITEMS);
  qsort(g_lib, g_nlib, sizeof(item_t), item_cmp);
  find_dups();
  build_cats();
  cat_states();
}

static char g_usb_labels[24][24];

static void scan_usb(void) {
  char dir[64];
  int k = 0;
  g_nusb = 0;
  for (int u = 0; u < 8; u++) {
    snprintf(g_usb_labels[k], sizeof(g_usb_labels[0]), "USB%d/payloads", u);
    snprintf(dir, sizeof(dir), ROOT "/mnt/usb%d/payloads", u);
    g_nusb = scan_dir(dir, g_usb_labels[k++], 0, g_usb, g_nusb, MAX_ITEMS);
    if (cfg.scan_usb_root) {
      snprintf(g_usb_labels[k], sizeof(g_usb_labels[0]), "USB%d", u);
      snprintf(dir, sizeof(dir), ROOT "/mnt/usb%d", u);
      g_nusb = scan_dir(dir, g_usb_labels[k++], 0, g_usb, g_nusb, MAX_ITEMS);
    } else {
      k++;
    }
  }
  for (int x = 0; x < 2; x++) {
    snprintf(g_usb_labels[k], sizeof(g_usb_labels[0]), "EXT%d/payloads", x);
    snprintf(dir, sizeof(dir), ROOT "/mnt/ext%d/payloads", x);
    g_nusb = scan_dir(dir, g_usb_labels[k++], 0, g_usb, g_nusb, MAX_ITEMS);
  }
  qsort(g_usb, g_nusb, sizeof(item_t), item_cmp);
  /* mark files that are already in the library (same CRC and size) */
  for (int i = 0; i < g_nusb; i++) {
    item_crc(&g_usb[i], 0);
    g_usb[i].in_lib = g_usb[i].has_crc ? lib_find_crc(g_usb[i].crc, g_usb[i].size, -1) : -1;
  }
}

static item_t *find_item(const char *path) {
  for (int i = 0; i < g_nlib; i++)
    if (!strcmp(g_lib[i].path, path)) return &g_lib[i];
  for (int i = 0; i < g_nusb; i++)
    if (!strcmp(g_usb[i].path, path)) return &g_usb[i];
  return 0;
}

/* ---------- library view: filters + sort ---------- */
enum { F_ALL, F_FAV, F_RECENT, F_DUPS, F_CAT0 };
static int g_filter;
static int g_sort; /* 0 name, 1 most launched, 2 last launched */
static const char *g_sort_names[] = {"по имени", "по частоте", "по последнему запуску"};

static int nfilters(void) { return F_CAT0 + g_ncats; }

static const char *filter_name(int f) {
  static const char *fixed[] = {"Все", "Избранное", "Недавние", "Дубли"};
  if (f < F_CAT0) return fixed[f];
  return f - F_CAT0 < g_ncats ? g_cats[f - F_CAT0] : "?";
}

static int view_cmp(const void *a, const void *b) {
  const item_t *x = &g_lib[*(const int *)a], *y = &g_lib[*(const int *)b];
  if (g_sort == 1) {
    int cx = stat_count(x->path), cy = stat_count(y->path);
    if (cx != cy) return cy - cx;
  } else if (g_sort == 2) {
    long lx = stat_last(x->path), ly = stat_last(y->path);
    if (lx != ly) return ly > lx ? 1 : -1;
  }
  if (x->internal != y->internal) return y->internal - x->internal;
  return strcasecmp(x->name, y->name);
}

static int dup_cmp(const void *a, const void *b) {
  const item_t *x = &g_lib[*(const int *)a], *y = &g_lib[*(const int *)b];
  if (x->crc != y->crc) return x->crc < y->crc ? -1 : 1;
  return strcasecmp(x->name, y->name);
}

static void build_view(void) {
  g_nview = 0;
  if (g_filter >= nfilters()) g_filter = F_ALL;
  if (g_filter == F_RECENT) {
    for (int r = 0; r < g_nrecent; r++)
      for (int i = 0; i < g_nlib; i++)
        if (!strcmp(g_lib[i].path, g_recent[r])) g_view[g_nview++] = i;
    return;
  }
  for (int i = 0; i < g_nlib; i++) {
    int ok;
    if (g_filter == F_ALL) ok = 1;
    else if (g_filter == F_FAV) ok = is_fav(g_lib[i].path);
    else if (g_filter == F_DUPS) ok = g_lib[i].dup >= 0;
    else ok = !strcmp(item_cat(&g_lib[i], 0), g_cats[g_filter - F_CAT0]);
    if (ok) g_view[g_nview++] = i;
  }
  qsort(g_view, g_nview, sizeof(int), g_filter == F_DUPS ? dup_cmp : view_cmp);
}

/* ===================================================================== */
/* Processes                                                             */
/* ===================================================================== */
#ifndef PREVIEW
static void scan_procs(void) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t sz = 0;
  uint8_t *buf;
  /* cache for a moment: api_state checks "is it running?" for every library item,
   * and re-reading the whole process list per item would be wasteful */
  static uint64_t last;
  if (g_nproc > 0 && now_ms() - last < 500) return;
  last = now_ms();
  g_nproc = 0;
  if (sysctl(mib, 4, 0, &sz, 0, 0) || !sz) return;
  sz += 64 * 1024;
  if (!(buf = malloc(sz))) return;
  if (sysctl(mib, 4, buf, &sz, 0, 0)) {
    free(buf);
    return;
  }
  for (uint8_t *p = buf; p < buf + sz && g_nproc < MAX_PROCS;) {
    struct kinfo_proc *ki = (struct kinfo_proc *)p;
    if (ki->ki_structsize <= 0) break;
    proc_t *pr = &g_proc[g_nproc++];
    pr->pid = ki->ki_pid;
    snprintf(pr->name, sizeof(pr->name), "%s", ki->ki_comm);
    p += ki->ki_structsize;
  }
  free(buf);
}
#else
static int g_fake_nproc = 8;
static void scan_procs(void) {
  static const char *n[] = {"SceShellCore", "SceShellUI", "SceSysCore", "elfldr",
                            "onion_daemon.elf",       "ftpsrv",     "Payloader",  "klogsrv",
                            "kstuff", "fps-monitor.elf", "SceNKWebProcess"};
  g_nproc = 0;
  for (int i = 0; i < g_fake_nproc && i < 11; i++) {
    g_proc[g_nproc].pid = 40 + i * 7;
    snprintf(g_proc[g_nproc++].name, 32, "%s", n[i]);
  }
}
#endif

static int proc_is_critical(const char *n) {
  static const char *crit[] = {"SceShellCore", "SceShellUI", "SceSysCore",
                               "SceSysAvControl", "SceVdecProxy", "SceVencProxy",
                               "orbis_audiod", "GnmCompositor", "SceSpZeroConf",
                               "init", "kernel", "mini-syscore"};
  for (unsigned i = 0; i < sizeof(crit) / sizeof(crit[0]); i++)
    if (!strncasecmp(n, crit[i], strlen(crit[i]))) return 1;
  return 0;
}

static int proc_running(const char *want) {
  if (!want || !want[0]) return 0;
  scan_procs();
  for (int i = 0; i < g_nproc; i++)
    if (name_match(g_proc[i].name, want)) return g_proc[i].pid ? g_proc[i].pid : 1;
  return 0;
}

/* ===================================================================== */
/* Loopback I/O                                                          */
/* ===================================================================== */
static int tcp_connect(int port) {
  struct sockaddr_in sin;
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) return -1;
  memset(&sin, 0, sizeof(sin));
#ifndef PREVIEW
  sin.sin_len = sizeof(sin);
#endif
  sin.sin_family = AF_INET;
  sin.sin_port = htons((uint16_t)port);
  sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (!connect(s, (struct sockaddr *)&sin, sizeof(sin))) return s;
  close(s);
  return -1;
}

/* is something listening on 127.0.0.1:port? */
static int port_open(int port) {
  int s;
  if (port <= 0) return 0;
  if ((s = tcp_connect(port)) < 0) return 0;
  close(s);
  return 1;
}

/* port 0 = auto: OnionHEN's loader (9020) first, then elfldr (9021).
 * *used receives the port that accepted. */
/* Like pldmgr: a loader that is restarting refuses connections for about
 * 1-1.5 s, so refusals are retried every 250 ms for up to 5 s. */
static int loader_connect(int port, int tries, int *used) {
  (void)tries;
  uint64_t deadline = now_ms() + 5000;
  for (int t = 0; now_ms() < deadline; t++) {
    int s, p = port ? port : PORT_ONION;
    if ((s = tcp_connect(p)) < 0 && !port) s = tcp_connect(p = PORT_ELFLDR);
    if (s >= 0) {
      if (t) log_add(C_DIM, "Загрузчик :%d принял соединение с попытки %d", p, t + 1);
      if (used) *used = p;
      return s;
    }
    /* callers hold g_lock: let the web UI work during the pause */
    UNLOCK();
    sleep_ms(250);
    LOCK();
  }
  return -1;
}

/* first IPv4 address of the console that is not loopback ("" if none) */
static void lan_ip(char *out, size_t n) {
  struct ifaddrs *ifa = 0, *i;
  out[0] = 0;
  if (getifaddrs(&ifa)) return;
  for (i = ifa; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
    const unsigned char *a =
        (const unsigned char *)&((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr;
    if (a[0] == 127 || (a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0)) continue;
    snprintf(out, n, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
    break;
  }
  freeifaddrs(ifa);
}

/* true only if the console currently has a real (non-loopback) network address.
 * Used to never touch the network when offline: no DNS, no HTTPS, no hang. */
static int net_up(void) {
  char ip[32];
  lan_ip(ip, sizeof(ip));
  return ip[0] != 0;
}

/* address of the web UI to show to the user */
static void web_url(char *out, size_t n) {
  char ip[32] = "";
  if (g_web_lan) lan_ip(ip, sizeof(ip));
  snprintf(out, n, "http://%s:%d", ip[0] ? ip : "127.0.0.1", WEB_PORT);
}

static void port_str(char *b, size_t n, int port) {
  if (port) snprintf(b, n, "%d", port);
  else snprintf(b, n, "авто %d→%d", PORT_ONION, PORT_ELFLDR);
}

/* loader port for a payload: user setting > name.json > by extension */
static int payload_port(const char *path, int *src) {
  pref_t *p = pref_get(path, 0);
  item_t *it;
  if (p && p->port) {
    if (src) *src = 2;
    return p->port;
  }
  if ((it = find_item(path)) && it->port) {
    if (src) *src = 1;
    return it->port;
  }
  if (src) *src = 0;
  return has_ext(path, ".bin") ? cfg.port_bin : cfg.port_elf;
}

static const char *port_src_name(int src) {
  return src == 2 ? "вручную" : src == 1 ? "из описания" : "общий";
}

static int launch_path_ex(const char *path_in, int record);
static int launch_path(const char *path_in) { return launch_path_ex(path_in, 1); }

/* record=0: one-off run (file sent from a PC), no stats/recent entry */
static int launch_path_ex(const char *path_in, int record) {
  char path[PATH_LEN]; /* g_lib may be rescanned while the lock is released */
  snprintf(path, sizeof(path), "%s", path_in);
  const char *name = base_name(path);
  long sent = 0;
  int fd, s, used = 0, port = payload_port(path, 0);
  char ps[32];
  port_str(ps, sizeof(ps), port);

  if ((fd = open(path, O_RDONLY)) < 0) {
    log_add(C_ERR, "Не удалось открыть %s", path);
    set_status(C_ERR, "Не удалось открыть %s", name);
    return -1;
  }
  if ((s = loader_connect(port, 8, &used)) < 0) {
    close(fd);
    log_add(C_ERR, "Загрузчик 127.0.0.1:%s не отвечает (%s)", ps, name);
    set_status(C_ERR, "Загрузчик не найден (%s). Запустите elfldr/OnionHEN.", ps);
    notify("Загрузчик не найден (%s)", ps);
    return -1;
  }
  for (;;) {
    ssize_t r = read(fd, g_io, sizeof(g_io));
    if (r < 0) goto fail;
    if (r == 0) break;
    for (ssize_t off = 0; off < r;) {
      ssize_t w = write(s, g_io + off, (size_t)(r - off));
      if (w <= 0) goto fail;
      off += w;
      sent += w;
    }
  }
  close(fd);
  close(s);
  if (record) {
    recent_push(path);
    cfg_save();
    stats_bump(path);
  }
  log_add(C_OK, "Запущен %s (%ld байт → :%d)", name, sent, used);
  set_status(C_OK, "Запущен %s", name);
  notify("Запущен %s", name);
  return 0;
fail:
  close(fd);
  close(s);
  log_add(C_ERR, "Ошибка передачи %s на байте %ld", name, sent);
  set_status(C_ERR, "Ошибка передачи на байте %ld", sent);
  return -1;
}

/* What tells us that a payload is already running?  json wait_proc /
 * wait_port, or a condition configured for it in any autoload profile. */
static int running_check(const char *path, char *why, size_t n) {
  item_t *it = find_item(path);
  /* many payloads show up under their own file name (fps-monitor.elf ...);
     the generic loader name says nothing, so it is ignored */
  const char *bn = base_name(path);
  if (strcasecmp(bn, "payload.elf") && strcasecmp(bn, "payload.bin")) {
    scan_procs();
    for (int i = 0; i < g_nproc; i++)
      /* match by normalized name (ignores .elf/.bin and the kernel's 19-char
       * truncation), so a launched ftpsrv.elf matches the process "ftpsrv" */
      if (!proc_is_critical(g_proc[i].name) && name_match(g_proc[i].name, bn)) {
        snprintf(why, n, "процесс %s", g_proc[i].name);
        return 1;
      }
  }
  if (it && it->wait_proc[0] && proc_running(it->wait_proc)) {
    snprintf(why, n, "процесс %s", it->wait_proc);
    return 1;
  }
  if (it && it->wait_port && port_open(it->wait_port)) {
    snprintf(why, n, "порт %d открыт", it->wait_port);
    return 1;
  }
  for (int p = 0; p < g_nprof; p++)
    for (int i = 0; i < g_prof[p].n; i++) {
      chain_t *c = &g_prof[p].it[i];
      if (strcmp(c->path, path)) continue;
      if (c->wait_kind == W_PROC && proc_running(c->proc[0] ? c->proc : path)) {
        snprintf(why, n, "процесс %s", c->proc[0] ? c->proc : base_name(path));
        return 1;
      }
      if (c->wait_kind == W_PORT && port_open(c->wait_port)) {
        snprintf(why, n, "порт %d открыт", c->wait_port);
        return 1;
      }
    }
  return 0;
}

/* Refresh the cached "running" flag of every library item. Cheap: scan_procs is
 * throttled and loopback port probes refuse instantly. Call on a timer, not per
 * frame. Returns how many are running. */
static uint64_t g_running_t;
static int refresh_running(void) {
  char why[96];
  int n = 0;
  /* throttle: callers (web poll + on-screen tick) may both ask often */
  if (g_running_t && now_ms() - g_running_t < 800) {
    for (int i = 0; i < g_nlib; i++)
      if (g_lib[i].running) n++;
    return n;
  }
  scan_procs();
  for (int i = 0; i < g_nlib; i++) {
    g_lib[i].running = running_check(g_lib[i].path, why, sizeof(why)) ? 1 : 0;
    if (g_lib[i].running) n++;
  }
  g_running_t = now_ms();
  return n;
}

/* OnionHEN must not run together with stock etaHEN (console may hang) */
static int hen_conflict(const char *path, char *why, size_t n) {
  char nm[128];
  norm_name(nm, sizeof(nm), path);
  if (strstr(nm, "etahen") &&
      (proc_running("onion_daemon") || proc_running("OnionHEN") || port_open(PORT_ONION))) {
    snprintf(why, n, "OnionHEN уже работает, а вместе с etaHEN консоль может зависнуть");
    return 1;
  }
  if (strstr(nm, "onionhen") && proc_running("etaHEN")) {
    snprintf(why, n, "Запущен etaHEN — OnionHEN нельзя запускать вместе с ним");
    return 1;
  }
  return 0;
}

/* ===================================================================== */
/* File operations                                                       */
/* ===================================================================== */
/* copy via .part + CRC check + rename. out_crc may be NULL. */
static int copy_verified(const char *src, const char *dst, uint32_t *out_crc) {
  char tmp[PATH_LEN + 8];
  uint32_t c1, c2;
  int in, out;
  ssize_t r;
  snprintf(tmp, sizeof(tmp), "%s.part", dst);
  if ((in = open(src, O_RDONLY)) < 0) return -1;
  if ((out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
    close(in);
    return -1;
  }
  while ((r = read(in, g_io, sizeof(g_io))) > 0) {
    for (ssize_t off = 0; off < r;) {
      ssize_t w = write(out, g_io + off, (size_t)(r - off));
      if (w <= 0) {
        r = -1;
        break;
      }
      off += w;
    }
    if (r < 0) break;
  }
  fsync(out);
  close(out);
  close(in);
  if (r < 0 || file_crc(src, &c1) || file_crc(tmp, &c2) || c1 != c2) {
    unlink(tmp);
    return -2;
  }
  unlink(dst);
  if (rename(tmp, dst)) {
    unlink(tmp);
    return -1;
  }
  if (out_crc) *out_crc = c2;
  return 0;
}

/* name.json / name.png / name.jpg next to src → next to dst */
static int copy_companions(const char *src, const char *dst) {
  static const char *ext[] = {".json", ".png", ".jpg", ".jpeg"};
  char ss[PATH_LEN], ds[PATH_LEN], a[PATH_LEN + 8], b[PATH_LEN + 8];
  int n = 0;
  path_stem(ss, sizeof(ss), src);
  path_stem(ds, sizeof(ds), dst);
  for (int k = 0; k < 4; k++) {
    snprintf(a, sizeof(a), "%s%s", ss, ext[k]);
    snprintf(b, sizeof(b), "%s%s", ds, ext[k]);
    if (file_exists(a) && !copy_verified(a, b, 0)) n++;
  }
  snprintf(a, sizeof(a), "%s.json", src);
  snprintf(b, sizeof(b), "%s.json", dst);
  if (file_exists(a) && !copy_verified(a, b, 0)) n++;
  return n;
}

/* copy src into LIB_DIR as dst_name; mv!=0 removes the source afterwards */
static int import_payload(const char *src, const char *dst_name, int mv) {
  char dst[PATH_LEN];
  uint32_t c;
  int r, extra;
  snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, dst_name);
  mkdirs(LIB_DIR);
  if ((r = copy_verified(src, dst, &c))) {
    log_add(C_ERR, "Импорт %s: %s", base_name(src),
            r == -2 ? "ошибка копирования или проверки CRC" : "не удалось открыть файл");
    set_status(C_ERR, "Импорт не удался: %s", r == -2 ? "проверка целостности" : "не открыть файл");
    return -1;
  }
  extra = copy_companions(src, dst);
  if (mv && unlink(src))
    log_add(C_WARN, "Скопировано, но исходник на USB не удалён: %s", src);
  log_add(C_OK, "%s %s во внутреннюю память (CRC %08x%s)", mv ? "Перемещён" : "Скопирован",
          dst_name, c, extra ? ", + описание/обложка" : "");
  set_status(C_OK, "%s: %s", mv ? "Перемещено" : "Скопировано", dst_name);
  return 0;
}

/* "name.elf" → "name_2.elf" (first free) */
static void free_name(char *out, size_t n, const char *name) {
  char stem[128];
  const char *ext = strrchr(name, '.');
  snprintf(stem, sizeof(stem), "%.*s", ext ? (int)(ext - name) : (int)strlen(name), name);
  for (int k = 2; k < 100; k++) {
    char p[PATH_LEN];
    snprintf(out, n, "%s_%d%s", stem, k, ext ? ext : "");
    snprintf(p, sizeof(p), "%s/%s", LIB_DIR, out);
    if (!file_exists(p)) return;
  }
}

/* ===================================================================== */
/* Backup / restore on USB                                               */
/* ===================================================================== */
static int usb_backup_root(char *out, size_t n) {
  for (int u = 0; u < 8; u++) {
    char d[64], t[96];
    snprintf(d, sizeof(d), ROOT "/mnt/usb%d", u);
    if (!dir_exists(d)) continue;
    snprintf(out, n, "%s/" BACKUP_DIR, d);
    mkdir(out, 0777);
    snprintf(t, sizeof(t), "%s/.wtest", out);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) continue;
    close(fd);
    unlink(t);
    return u;
  }
  return -1;
}

static int backup_do(int with_payloads) {
  char dir[96], p[PATH_LEN + 96], when[32], hist[PATH_LEN];
  int u, np = 0;
  time_t t = time(0);
  struct tm tmv;
  if ((u = usb_backup_root(dir, sizeof(dir))) < 0) {
    set_status(C_ERR, "Нет USB-накопителя, доступного для записи (exFAT/FAT32)");
    log_add(C_ERR, "Резервная копия: USB не найден или защищён от записи");
    return -1;
  }
  cfg_save();
  stats_save();
  snprintf(p, sizeof(p), "%s/config.txt", dir);
  if (copy_verified(CFG_PATH, p, 0)) {
    set_status(C_ERR, "Не удалось записать config.txt на USB%d", u);
    return -1;
  }
  snprintf(p, sizeof(p), "%s/stats.txt", dir);
  if (file_exists(STATS_PATH)) copy_verified(STATS_PATH, p, 0);
  /* dated copy, so a bad backup never overwrites the only good one */
  localtime_r(&t, &tmv);
  strftime(when, sizeof(when), "%Y%m%d-%H%M%S", &tmv);
  snprintf(hist, sizeof(hist), "%s/history", dir);
  mkdir(hist, 0777);
  snprintf(p, sizeof(p), "%s/config_%s.txt", hist, when);
  copy_verified(CFG_PATH, p, 0);
  if (with_payloads) {
    char pd[PATH_LEN];
    snprintf(pd, sizeof(pd), "%s/payloads", dir);
    mkdir(pd, 0777);
    for (int i = 0; i < g_nlib; i++) {
      if (!g_lib[i].internal) continue;
      snprintf(p, sizeof(p), "%s/%s", pd, g_lib[i].name);
      if (!copy_verified(g_lib[i].path, p, 0)) {
        np++;
        copy_companions(g_lib[i].path, p);
      }
    }
  }
  snprintf(p, sizeof(p), "%s/backup_info.txt", dir);
  FILE *f = fopen(p, "w");
  if (f) {
    strftime(when, sizeof(when), "%d.%m.%Y %H:%M", &tmv);
    fprintf(f, "date=%s\nversion=%s\nauthor=%s\nprofiles=%d\npayloads=%d\n", when,
            PAYLOADER_VERSION, PAYLOADER_AUTHOR, g_nprof, np);
    fclose(f);
  }
  log_add(C_OK, "Резервная копия на USB%d: настройки%s", u,
          with_payloads ? ", нагрузки" : "");
  set_status(C_OK, "Сохранено на USB%d/" BACKUP_DIR " (нагрузок: %d)", u, np);
  notify("Резервная копия сохранена на USB%d", u);
  return 0;
}

/* finds payloader_backup/config.txt; info gets the date line */
static int backup_find(char *dir, size_t n, char *info, size_t in) {
  for (int u = 0; u < 8; u++) {
    char c[PATH_LEN + 16], buf[512];
    snprintf(dir, n, ROOT "/mnt/usb%d/" BACKUP_DIR, u);
    snprintf(c, sizeof(c), "%s/config.txt", dir);
    if (!file_exists(c)) continue;
    snprintf(info, in, "USB%d", u);
    snprintf(c, sizeof(c), "%s/backup_info.txt", dir);
    if (read_small_file(c, buf, sizeof(buf)) > 0) {
      char *d = strstr(buf, "date="), *e;
      if (d) {
        d += 5;
        if ((e = strchr(d, '\n'))) *e = 0;
        snprintf(info, in, "USB%d, %s", u, d);
      }
    }
    return u;
  }
  return -1;
}

static void restore_do(void) {
  char dir[PATH_LEN], info[96], p[PATH_LEN + 64], pd[PATH_LEN + 16];
  int np = 0;
  if (backup_find(dir, sizeof(dir), info, sizeof(info)) < 0) {
    set_status(C_ERR, "Резервная копия на USB не найдена (" BACKUP_DIR "/config.txt)");
    return;
  }
  mkdirs(LIB_DIR);
  snprintf(pd, sizeof(pd), "%s/payloads", dir);
  DIR *d = opendir(pd);
  if (d) {
    struct dirent *e;
    while ((e = readdir(d))) {
      char dst[PATH_LEN];
      if (!is_payload_name(e->d_name)) continue;
      snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, e->d_name);
      if (file_exists(dst)) continue; /* never overwrite what is on the console */
      snprintf(p, sizeof(p), "%s/%s", pd, e->d_name);
      if (!copy_verified(p, dst, 0)) {
        np++;
        copy_companions(p, dst);
      }
    }
    closedir(d);
  }
  snprintf(p, sizeof(p), "%s/config.txt", dir);
  if (copy_verified(p, CFG_PATH, 0)) {
    set_status(C_ERR, "Не удалось восстановить config.txt");
    return;
  }
  snprintf(p, sizeof(p), "%s/stats.txt", dir);
  if (file_exists(p)) copy_verified(p, STATS_PATH, 0);
  state_reset();
  cfg_load();
  stats_load();
  scan_library();
  build_view();
  scan_usb();
  log_add(C_OK, "Восстановлено из %s: профилей %d, нагрузок добавлено %d", info, g_nprof, np);
  set_status(C_OK, "Настройки восстановлены (%s), нагрузок добавлено: %d", info, np);
  notify("Настройки Payloader восстановлены");
}

/* ===================================================================== */
/* System panel data                                                     */
/* ===================================================================== */
typedef struct {
  char label[40];
  uint64_t free, total;
} disk_t;

static struct {
  char model[48];
  char fw[48];
  int cpu_t, soc_t; /* -1 unknown */
  char hen_ver[48];
  char hen_src[48];
  int hen_running;   /* OnionHEN process */
  int onion_loader;  /* 9020 open */
  disk_t disk[12];
  int ndisk;
  int loader_state; /* 0 not checked, 1 ok, -1 no */
  uint64_t t_refresh;
} g_sys;

static void disk_add(const char *label, const char *path) {
  if (g_sys.ndisk >= 12 || !dir_exists(path)) return;
  disk_t *d = &g_sys.disk[g_sys.ndisk];
#ifndef PREVIEW
  struct statfs st;
  if (statfs(path, &st)) return;
  d->free = (uint64_t)st.f_bavail * st.f_bsize;
  d->total = (uint64_t)st.f_blocks * st.f_bsize;
#else
  struct statvfs st;
  if (statvfs(path, &st)) return;
  d->free = (uint64_t)st.f_bavail * st.f_frsize;
  d->total = (uint64_t)st.f_blocks * st.f_frsize;
#endif
  if (!d->total) return;
  snprintf(d->label, sizeof(d->label), "%s", label);
  g_sys.ndisk++;
}

/* "OnionHEN v0.0.10", "OnionHEN-1.0.0-beta9" → version */
static int parse_hen_ver(const char *s, char *out, size_t n) {
  const char *p = s;
  while ((p = strcasestr(p, "onionhen"))) {
    p += 8;
    while (*p == ' ' || *p == '-' || *p == '_' || *p == ':' || *p == 'v' || *p == 'V') p++;
    if (*p >= '0' && *p <= '9') {
      size_t j = 0;
      while (j + 1 < n && ((*p >= '0' && *p <= '9') || *p == '.' || *p == '-' ||
                           ((*p | 32) >= 'a' && (*p | 32) <= 'z' && j && p[-1] != '.')))
        out[j++] = *p++;
      out[j] = 0;
      while (j && (out[j - 1] == '.' || out[j - 1] == '-')) out[--j] = 0;
      return 1;
    }
  }
  return 0;
}

static void sys_refresh(void) {
  int t = 0;
  g_sys.ndisk = 0;
  g_sys.cpu_t = g_sys.soc_t = -1;
#ifndef PREVIEW
  static int resolved;
  static int (*get_model)(char *);
  static int (*get_sw)(sw_version_t *);
  static int (*get_cpu_t)(int *);
  static int (*get_soc_t)(int, int *);
  if (!resolved) {
    resolved = 1;
    get_model = (int (*)(char *))kernel_sym("sceKernelGetHwModelName");
    get_sw = (int (*)(sw_version_t *))kernel_sym("sceKernelGetProsperoSystemSwVersion");
    get_cpu_t = (int (*)(int *))kernel_sym("sceKernelGetCpuTemperature");
    get_soc_t = (int (*)(int, int *))kernel_sym("sceKernelGetSocSensorTemperature");
  }
  char m[256] = "";
  if (get_model && !get_model(m) && m[0]) snprintf(g_sys.model, sizeof(g_sys.model), "%.47s", m);
  else snprintf(g_sys.model, sizeof(g_sys.model), "PlayStation 5");
  sw_version_t sv;
  memset(&sv, 0, sizeof(sv));
  sv.size = sizeof(sv);
  uint32_t fw = kernel_get_fw_version();
  if (get_sw && !get_sw(&sv) && sv.str[0])
    snprintf(g_sys.fw, sizeof(g_sys.fw), "%.27s", sv.str);
  else
    snprintf(g_sys.fw, sizeof(g_sys.fw), "%x.%02x", (fw >> 24) & 0xff, (fw >> 16) & 0xff);
  if (get_cpu_t && !get_cpu_t(&t)) g_sys.cpu_t = t;
  if (get_soc_t && !get_soc_t(0, &t)) g_sys.soc_t = t;
#else
  snprintf(g_sys.model, sizeof(g_sys.model), "CFI-1216A");
  snprintf(g_sys.fw, sizeof(g_sys.fw), "04.03");
  g_sys.cpu_t = 58;
  g_sys.soc_t = 71;
  (void)t;
#endif
  disk_add("Внутренняя (/data)", ROOT "/data");
  for (int u = 0; u < 8; u++) {
    char p[32], l[24];
    snprintf(p, sizeof(p), ROOT "/mnt/usb%d", u);
    snprintf(l, sizeof(l), "USB%d", u);
    disk_add(l, p);
  }
  for (int x = 0; x < 2; x++) {
    char p[32], l[40];
    snprintf(p, sizeof(p), ROOT "/mnt/ext%d", x);
    snprintf(l, sizeof(l), "Расширенное EXT%d", x);
    disk_add(l, p);
  }

  /* OnionHEN: running? version from its log/config, else from the file name */
  scan_procs();
  g_sys.hen_running = 0;
  for (int i = 0; i < g_nproc; i++)
    if (strcasestr(g_proc[i].name, "onionhen") || !strncasecmp(g_proc[i].name, "onion_", 6))
      g_sys.hen_running = 1; /* klog: onion_daemon.elf, onion_util.elf, onion_elfldr.elf */
  g_sys.hen_ver[0] = g_sys.hen_src[0] = 0;
  static const char *files[] = {ONION_DIR "/version.txt", ONION_DIR "/OnionHEN.log",
                                ONION_DIR "/OnionHEN_util_daemon.log",
                                ONION_DIR "/config.ini"};
  static char buf[16384];
  for (unsigned k = 0; k < sizeof(files) / sizeof(files[0]) && !g_sys.hen_ver[0]; k++)
    if (read_small_file(files[k], buf, sizeof(buf)) > 0 &&
        parse_hen_ver(buf, g_sys.hen_ver, sizeof(g_sys.hen_ver)))
      snprintf(g_sys.hen_src, sizeof(g_sys.hen_src), "из %s", base_name(files[k]));
  for (int i = 0; i < g_nlib && !g_sys.hen_ver[0]; i++)
    if (parse_hen_ver(g_lib[i].name, g_sys.hen_ver, sizeof(g_sys.hen_ver)))
      snprintf(g_sys.hen_src, sizeof(g_sys.hen_src), "по имени файла");
  if (!g_sys.hen_ver[0] && dir_exists(ONION_DIR))
    snprintf(g_sys.hen_src, sizeof(g_sys.hen_src), "папка /data/OnionHEN есть");
  g_sys.t_refresh = now_ms();
}
