/* Payloader BY_ChrisNWO — payload catalog (repositories), the way PLK does it.
 *
 *  - sources: JSON catalogs in PLK's format (object with "name", "payloads",
 *    optional "icons_url", or a bare array); the default one is PLK's mirror;
 *  - catalogs are cached in /data/payloader/catalog, so the list is there
 *    offline too; refresh on request or when older than 6 hours;
 *  - downloads run in a background thread with progress and cancel, are
 *    checked with SHA-256 when the catalog gives one, land in the library
 *    with name.json (description, version, author, category, catalog id);
 *  - updates follow PLK's version rules; favourites, autoload steps,
 *    statistics and port/category settings move to the new file.
 * Part of payloader.c. */

#define CAT_DIR BASE_DIR "/catalog"
#define CAT_MAX_JSON (16ll << 20)
#define CAT_MAX_ICONS (4ll << 20)
#define CAT_MAX_FILE (512ll << 20)
#define CAT_STALE_S (6 * 3600)

enum { CS_GET, CS_INSTALLED, CS_UPDATE, CS_LOCAL };

typedef struct {
  int src;
  char id[64], name[64], filename[128], url[512];
  char version[32], date[16], category[48], checksum[65], author[64];
  char desc[600], source[256], details[256], icon_key[128];
  /* computed */
  int state;    /* CS_* */
  int lib;      /* library index when installed / present, else -1 */
} cat_t;

#define MAX_CAT 400
static cat_t g_cat[MAX_CAT];
static int g_ncat;
static int g_cat_updates; /* items with CS_UPDATE */

typedef struct {
  char src[NET_URL_MAX];
  char id[64];
  int run;
} cat_q_t;

static struct {
  int running;      /* worker thread alive */
  int kind;         /* 1 refresh, 2 download */
  char label[160];  /* what is being done */
  net_progress_t prog;
  volatile int cancel;
  char msg[240];    /* last result */
  int msg_ok;
  cat_q_t q[64];
  int nq;
  int refresh_wanted, refresh_quiet, refresh_force;
} g_job;

/* ---------- small helpers ---------- */
static uint32_t crc32_str(const char *s) {
  uint32_t c = 0xffffffffu;
  for (; *s; s++) c = crc_tab[(c ^ (unsigned char)*s) & 0xff] ^ (c >> 8);
  return ~c;
}

static void src_cache_path(const src_t *s, char *out, size_t n, const char *kind) {
  snprintf(out, n, CAT_DIR "/%s_%08x.json", kind, crc32_str(s->url));
}

/* "Networking & Servers" -> Russian names used by the library */
static const char *cat_ru(const char *c) {
  static const char *map[][2] = {
      {"Networking & Servers", "Сеть и серверы"},  {"Games", "Игры"},
      {"System & Jailbreak", "Джейлбрейк"},         {"Monitoring & Debugging", "Отладка"},
      {"Files & Saves", "Файлы и сохранения"},      {"Utilities & Tools", "Утилиты"},
      {"Loaders", "Загрузчики"},                    {"Uncategorized", "Разное"}};
  for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++)
    if (!strcasecmp(c, map[i][0])) return map[i][1];
  return c;
}

static int safe_filename(const char *f) {
  size_t l = strlen(f);
  if (!l || l > 120 || f[0] == '.') return 0;
  for (const char *p = f; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '_' || c == '-' || c == '+' || c == '(' || c == ')' || c == ' '))
      return 0;
  }
  return is_payload_name(f);
}

static int is_hex64(const char *s) {
  if (strlen(s) != 64) return 0;
  for (; *s; s++)
    if (js_hex(*s) < 0) return 0;
  return 1;
}

static void slug(const char *in, char *out, size_t n) {
  size_t j = 0;
  for (; *in && j + 1 < n; in++) {
    char c = *in;
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')
      out[j++] = c;
    else if (j && out[j - 1] != '-')
      out[j++] = '-';
  }
  out[j] = 0;
}

/* ---------- PLK version rules ---------- */
/* next token: numeric run or alphabetic run; separators skipped.
   returns 0 at the end, 1 numeric, 2 alphabetic */
static int ver_tok(const char **pp, const char **tok, size_t *len) {
  const char *p = *pp;
  while (*p && !((*p >= '0' && *p <= '9') || ((*p | 32) >= 'a' && (*p | 32) <= 'z'))) p++;
  if (!*p) {
    *pp = p;
    return 0;
  }
  const char *s = p;
  int num = *p >= '0' && *p <= '9';
  if (num)
    while (*p >= '0' && *p <= '9') p++;
  else
    while (((*p | 32) >= 'a' && (*p | 32) <= 'z')) p++;
  *tok = s;
  *len = (size_t)(p - s);
  *pp = p;
  return num ? 1 : 2;
}

/* <0 a older, 0 same, >0 a newer */
static int ver_cmp(const char *a, const char *b) {
  while (*a == ' ' || *a == '\t') a++;
  while (*b == ' ' || *b == '\t') b++;
  if (*a == 'v' || *a == 'V') a++;
  if (*b == 'v' || *b == 'V') b++;
  for (;;) {
    const char *ta = 0, *tb = 0;
    size_t la = 0, lb = 0;
    int ka = ver_tok(&a, &ta, &la), kb = ver_tok(&b, &tb, &lb);
    if (!ka && !kb) return 0;
    if (!ka) return kb == 2 ? 1 : -1; /* b has more: alpha = pre-release */
    if (!kb) return ka == 2 ? -1 : 1;
    if (ka != kb) return ka == 1 ? 1 : -1; /* numeric beats alphabetic */
    if (ka == 1) {
      while (la > 1 && *ta == '0') ta++, la--;
      while (lb > 1 && *tb == '0') tb++, lb--;
      if (la != lb) return la > lb ? 1 : -1;
      int c = memcmp(ta, tb, la);
      if (c) return c > 0 ? 1 : -1;
    } else {
      size_t m = la < lb ? la : lb;
      int c = strncasecmp(ta, tb, m);
      if (c) return c > 0 ? 1 : -1;
      if (la != lb) return la > lb ? 1 : -1;
    }
  }
}

/* ---------- catalog JSON ---------- */
/* reads a JSON string value into out (truncated to n), or skips the value */
static const char *js_val_str(const char *p, char *out, size_t n, int *is_str) {
  p = js_ws(p);
  *is_str = *p == '"';
  if (*is_str) return js_str(p, out, n);
  if (n) out[0] = 0;
  return js_skip(p);
}

static int cat_item_parse(const char **pp, int src, cat_t *c) {
  char val[2048];
  char key[40];
  const char *p = js_ws(*pp);
  memset(c, 0, sizeof(*c));
  c->src = src;
  c->lib = -1;
  if (*p != '{') return -1;
  p++;
  for (;;) {
    p = js_ws(p);
    if (*p == '}') {
      p++;
      break;
    }
    if (!(p = js_str(p, key, sizeof(key)))) return -1;
    p = js_ws(p);
    if (*p++ != ':') return -1;
    int s;
    if (!(p = js_val_str(p, val, sizeof(val), &s))) return -1;
    if (s) {
#define CPY(field) snprintf(c->field, sizeof(c->field), "%s", val)
      if (!strcmp(key, "id")) CPY(id);
      else if (!strcmp(key, "name")) CPY(name);
      else if (!strcmp(key, "filename")) CPY(filename);
      else if (!strcmp(key, "url")) {
        if (strlen(val) < sizeof(c->url)) CPY(url);
      } else if (!strcmp(key, "version")) CPY(version);
      else if (!strcmp(key, "last_update")) CPY(date);
      else if (!strcmp(key, "category")) CPY(category);
      else if (!strcmp(key, "checksum")) {
        if (strlen(val) < sizeof(c->checksum)) CPY(checksum);
        else snprintf(c->checksum, sizeof(c->checksum), "bad");
      } else if (!strcmp(key, "author")) CPY(author);
      else if (!strcmp(key, "description")) CPY(desc);
      else if (!strcmp(key, "source")) CPY(source);
      else if (!strcmp(key, "details_url")) CPY(details);
      else if (!strcmp(key, "icon_key")) CPY(icon_key);
#undef CPY
    }
    p = js_ws(p);
    if (*p == ',') p++;
    else if (*p != '}') return -1;
  }
  *pp = p;
  return 0;
}

/* validity rules of PLK; returns 1 when the entry is usable */
static int cat_item_ok(cat_t *c) {
  net_url_t u;
  if (!c->name[0] || !safe_filename(c->filename) || net_parse_url(c->url, &u)) return 0;
  if (c->checksum[0] && !is_hex64(c->checksum)) return 0; /* malformed hash rejects the entry */
  for (char *h = c->checksum; *h; h++)
    if (*h >= 'A' && *h <= 'F') *h = (char)(*h + 32);
  if (!c->id[0]) slug(c->name, c->id, sizeof(c->id));
  else {
    char s[64];
    slug(c->id, s, sizeof(s));
    snprintf(c->id, sizeof(c->id), "%s", s);
  }
  if (!c->id[0]) return 0;
  if (!c->category[0]) snprintf(c->category, sizeof(c->category), "Uncategorized");
  return 1;
}

/* parses a catalog into out[]; returns the number of items or -1 */
static int cat_parse(const char *json, int src, cat_t *out, int max, char *name, size_t nn, char *icons,
                     size_t in) {
  const char *p = js_ws(json);
  int n = 0, seen_payloads = 0;
  if (name && nn) name[0] = 0;
  if (icons && in) icons[0] = 0;
  if (*p == '{') {
    char key[40], val[600];
    p++;
    for (;;) {
      p = js_ws(p);
      if (*p == '}') break;
      if (!(p = js_str(p, key, sizeof(key)))) return -1;
      p = js_ws(p);
      if (*p++ != ':') return -1;
      p = js_ws(p);
      if (!strcmp(key, "payloads") && *p == '[') {
        seen_payloads = 1;
        p++;
        for (;;) {
          p = js_ws(p);
          if (*p == ']') {
            p++;
            break;
          }
          if (*p == '{') {
            cat_t tmp;
            if (cat_item_parse(&p, src, &tmp)) return -1;
            if (n < max && cat_item_ok(&tmp)) {
              int dup = 0;
              for (int k = 0; k < n; k++)
                if (!strcmp(out[k].id, tmp.id)) dup = 1;
              if (!dup) out[n++] = tmp;
            }
          } else if (!(p = js_skip(p))) {
            return -1;
          }
          p = js_ws(p);
          if (*p == ',') p++;
          else if (*p != ']') return -1;
        }
      } else {
        int s;
        if (!(p = js_val_str(p, val, sizeof(val), &s))) return -1;
        if (s && !strcmp(key, "name") && name) snprintf(name, nn, "%s", val);
        if (s && !strcmp(key, "icons_url") && icons) snprintf(icons, in, "%s", val);
      }
      p = js_ws(p);
      if (*p == ',') p++;
      else if (*p != '}') return -1;
    }
    return seen_payloads ? n : -1;
  }
  if (*p == '[') { /* bare array */
    p++;
    for (;;) {
      p = js_ws(p);
      if (*p == ']') return n;
      cat_t tmp;
      if (cat_item_parse(&p, src, &tmp)) return -1;
      if (n < max && cat_item_ok(&tmp)) out[n++] = tmp;
      p = js_ws(p);
      if (*p == ',') p++;
      else if (*p != ']') return -1;
    }
  }
  return -1;
}

static char *read_file_alloc(const char *path, long long max, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long l = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (l < 0 || l > max) {
    fclose(f);
    return 0;
  }
  char *b = malloc((size_t)l + 1);
  if (b && fread(b, 1, (size_t)l, f) != (size_t)l) {
    free(b);
    b = 0;
  }
  fclose(f);
  if (b) {
    b[l] = 0;
    if (len) *len = (size_t)l;
  }
  return b;
}

static int write_file_atomic(const char *path, const void *d, size_t n) {
  char tmp[PATH_LEN + 8];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FILE *f = fopen(tmp, "wb");
  if (!f) return -1;
  int ok = fwrite(d, 1, n, f) == n;
  ok &= fflush(f) == 0;
  fsync(fileno(f));
  ok &= fclose(f) == 0;
  if (!ok || rename(tmp, path)) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

/* ---------- states ---------- */
/* library item that came from this catalog entry */
static int cat_find_managed(const cat_t *c) {
  const char *su = g_src[c->src].url;
  for (int i = 0; i < g_nlib; i++)
    if (g_lib[i].cat_id[0] && !strcmp(g_lib[i].cat_id, c->id) && !strcmp(g_lib[i].cat_src, su))
      return i;
  return -1;
}

static void cat_states(void) {
  g_cat_updates = 0;
  for (int k = 0; k < g_ncat; k++) {
    cat_t *c = &g_cat[k];
    int i = cat_find_managed(c);
    c->lib = i;
    c->state = CS_GET;
    if (i >= 0) {
      item_t *it = &g_lib[i];
      int v = ver_cmp(c->version, it->version);
      c->state = CS_INSTALLED;
      if (v > 0) c->state = CS_UPDATE;
      else if (v == 0) {
        if (c->checksum[0] && it->cat_sha[0] && strcasecmp(c->checksum, it->cat_sha)) c->state = CS_UPDATE;
        else if (c->date[0] && it->cat_date[0] && strcmp(c->date, it->cat_date) > 0) c->state = CS_UPDATE;
      }
      if (c->state == CS_UPDATE) g_cat_updates++;
      continue;
    }
    /* same file already in the library (copied by hand) */
    for (int j = 0; j < g_nlib; j++)
      if (g_lib[j].internal && !strcasecmp(g_lib[j].name, c->filename)) {
        c->lib = j;
        c->state = CS_LOCAL;
        break;
      }
  }
}

/* (re)builds g_cat from the cached catalogs; called with g_lock held */
static void cat_load_all(void) {
  static cat_t tmp[MAX_CAT];
  g_ncat = 0;
  for (int s = 0; s < g_nsrc; s++) {
    src_t *sr = &g_src[s];
    sr->count = 0;
    if (!sr->enabled) continue;
    char path[PATH_LEN];
    src_cache_path(sr, path, sizeof(path), "src");
    size_t len;
    char *j = read_file_alloc(path, CAT_MAX_JSON, &len);
    if (!j) continue;
    struct stat st;
    if (!stat(path, &st)) sr->fetched = (long)st.st_mtime;
    int n = cat_parse(j, s, tmp, MAX_CAT - g_ncat, sr->name, sizeof(sr->name), sr->icons_url,
                      sizeof(sr->icons_url));
    free(j);
    if (n < 0) continue;
    memcpy(&g_cat[g_ncat], tmp, sizeof(cat_t) * (size_t)n);
    g_ncat += n;
    sr->count = n;
    if (!sr->name[0]) {
      net_url_t u;
      if (!net_parse_url(sr->url, &u)) snprintf(sr->name, sizeof(sr->name), "%s", u.host);
    }
  }
  cat_states();
}

/* ---------- sources ---------- */
static int src_add(const char *url, char *msg, size_t n) {
  net_url_t u;
  if (net_parse_url(url, &u) || strlen(url) >= sizeof(g_src[0].url)) {
    snprintf(msg, n, "Нужна ссылка http:// или https:// на JSON-каталог");
    return -1;
  }
  for (int i = 0; i < g_nsrc; i++)
    if (!strcmp(g_src[i].url, url)) {
      snprintf(msg, n, "Этот источник уже добавлен");
      return -1;
    }
  if (g_nsrc >= MAX_SRC) {
    snprintf(msg, n, "Не больше %d источников", MAX_SRC);
    return -1;
  }
  src_t *s = &g_src[g_nsrc++];
  memset(s, 0, sizeof(*s));
  snprintf(s->url, sizeof(s->url), "%s", url);
  s->enabled = 1;
  snprintf(msg, n, "Источник добавлен: %s", u.host);
  return 0;
}

static void src_remove(int i) {
  if (i < 0 || i >= g_nsrc) return;
  char p[PATH_LEN];
  src_cache_path(&g_src[i], p, sizeof(p), "src");
  unlink(p);
  src_cache_path(&g_src[i], p, sizeof(p), "icons");
  unlink(p);
  memmove(&g_src[i], &g_src[i + 1], sizeof(src_t) * (size_t)(g_nsrc - i - 1));
  g_nsrc--;
}

/* ---------- library side ---------- */
static void json_esc_to(FILE *f, const char *s) {
  fputc('"', f);
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
    else if (c == '\n') fprintf(f, "\\n");
    else if (c < 0x20) fprintf(f, "\\u%04x", c);
    else fputc(c, f);
  }
  fputc('"', f);
}

static int cat_write_meta(const char *payload, const cat_t *c, const char *sha) {
  char stem[PATH_LEN], j[PATH_LEN + 8];
  path_stem(stem, sizeof(stem), payload);
  snprintf(j, sizeof(j), "%s.json", stem);
  char tmp[PATH_LEN + 16];
  snprintf(tmp, sizeof(tmp), "%s.tmp", j);
  FILE *f = fopen(tmp, "w");
  if (!f) return -1;
  fprintf(f, "{\n  \"title\": ");
  json_esc_to(f, c->name);
  fprintf(f, ",\n  \"description\": ");
  json_esc_to(f, c->desc);
  fprintf(f, ",\n  \"version\": ");
  json_esc_to(f, c->version);
  fprintf(f, ",\n  \"author\": ");
  json_esc_to(f, c->author);
  fprintf(f, ",\n  \"category\": ");
  json_esc_to(f, cat_ru(c->category));
  fprintf(f, ",\n  \"catalog_id\": ");
  json_esc_to(f, c->id);
  fprintf(f, ",\n  \"catalog_source\": ");
  json_esc_to(f, g_src[c->src].url);
  fprintf(f, ",\n  \"sha256\": ");
  json_esc_to(f, sha);
  fprintf(f, ",\n  \"last_update\": ");
  json_esc_to(f, c->date);
  fprintf(f, ",\n  \"source\": ");
  json_esc_to(f, c->source);
  fprintf(f, "\n}\n");
  int ok = fclose(f) == 0;
  if (!ok || rename(tmp, j)) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

/* references to a payload move with it on update */
static void path_migrate(const char *from, const char *to) {
  for (int i = 0; i < g_nfav; i++)
    if (!strcmp(g_fav[i], from)) snprintf(g_fav[i], PATH_LEN, "%s", to);
  for (int i = 0; i < g_nrecent; i++)
    if (!strcmp(g_recent[i], from)) snprintf(g_recent[i], PATH_LEN, "%s", to);
  for (int i = 0; i < g_npref; i++)
    if (!strcmp(g_pref[i].path, from)) snprintf(g_pref[i].path, PATH_LEN, "%s", to);
  for (int i = 0; i < g_nstat; i++)
    if (!strcmp(g_stat[i].path, from)) snprintf(g_stat[i].path, PATH_LEN, "%s", to);
  for (int p = 0; p < g_nprof; p++)
    for (int i = 0; i < g_prof[p].n; i++)
      if (!strcmp(g_prof[p].it[i].path, from)) snprintf(g_prof[p].it[i].path, PATH_LEN, "%s", to);
}

static void remove_with_meta(const char *path) {
  char stem[PATH_LEN], j[PATH_LEN + 8];
  path_stem(stem, sizeof(stem), path);
  unlink(path);
  snprintf(j, sizeof(j), "%s.json", stem);
  unlink(j);
  snprintf(j, sizeof(j), "%s.json", path);
  unlink(j);
}

/* ---------- background work ---------- */
static int cat_find(const char *src_url, const char *id) {
  for (int k = 0; k < g_ncat; k++)
    if (!strcmp(g_cat[k].id, id) && !strcmp(g_src[g_cat[k].src].url, src_url)) return k;
  return -1;
}

static void job_label(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_job.label, sizeof(g_job.label), fmt, ap);
  va_end(ap);
}

static void job_result(int ok, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_job.msg, sizeof(g_job.msg), fmt, ap);
  va_end(ap);
  g_job.msg_ok = ok;
  log_add(ok ? C_OK : C_ERR, "Каталог: %s", g_job.msg);
}

/* network part of a refresh: no lock held */
static void cat_fetch_sources(int force, int *nok, int *nfail, char *first_err, size_t fen) {
  src_t list[MAX_SRC];
  int n;
  LOCK();
  n = g_nsrc;
  memcpy(list, g_src, sizeof(src_t) * (size_t)n);
  UNLOCK();
  mkdirs(CAT_DIR);
  for (int i = 0; i < n && !g_job.cancel; i++) {
    src_t *s = &list[i];
    if (!s->enabled) continue;
    char path[PATH_LEN], err[200] = "";
    src_cache_path(s, path, sizeof(path), "src");
    struct stat st;
    if (!force && !stat(path, &st) && time(0) - st.st_mtime < CAT_STALE_S) continue;
    net_url_t u;
    net_parse_url(s->url, &u);
    LOCK();
    job_label("Обновление каталога: %s", u.host);
    for (int k = 0; k < g_nsrc; k++)
      if (!strcmp(g_src[k].url, s->url)) g_src[k].tried = (long)time(0);
    UNLOCK();
    size_t len = 0;
    char *j = net_get_mem(s->url, CAT_MAX_JSON, &len, &g_job.prog, err, sizeof(err));
    static cat_t probe[MAX_CAT];
    char name[64] = "", icons[512] = "";
    int cnt = j ? cat_parse(j, i, probe, MAX_CAT, name, sizeof(name), icons, sizeof(icons)) : -1;
    if (j && cnt < 0) snprintf(err, sizeof(err), "Это не JSON-каталог нагрузок");
    if (cnt >= 0 && write_file_atomic(path, j, len)) snprintf(err, sizeof(err), "Не удалось сохранить кэш");
    /* icon catalog: relative to the catalog URL, never HTTPS -> HTTP */
    if (cnt >= 0 && !err[0] && icons[0]) {
      char ip[PATH_LEN], iurl[NET_URL_MAX];
      src_cache_path(s, ip, sizeof(ip), "icons");
      int fresh = !stat(ip, &st) && time(0) - st.st_mtime < 7 * 86400;
      if (!strncmp(icons, "https://", 8) || !strncmp(icons, "http://", 7))
        snprintf(iurl, sizeof(iurl), "%s", icons);
      else {
        snprintf(iurl, sizeof(iurl), "%s", s->url);
        char *q = strchr(iurl, '?');
        if (q) *q = 0;
        char *sl = strrchr(iurl, '/');
        if (sl) snprintf(sl + 1, sizeof(iurl) - (size_t)(sl + 1 - iurl), "%s", icons);
      }
      int downgrade = !strncmp(s->url, "https://", 8) && strncmp(iurl, "https://", 8);
      if ((!fresh || force) && !downgrade) {
        char ierr[200];
        size_t il = 0;
        char *ij = net_get_mem(iurl, CAT_MAX_ICONS, &il, &g_job.prog, ierr, sizeof(ierr));
        if (ij && js_ws(ij)[0] == '{') write_file_atomic(ip, ij, il);
        free(ij);
      }
    }
    free(j);
    LOCK();
    for (int k = 0; k < g_nsrc; k++)
      if (!strcmp(g_src[k].url, s->url)) {
        snprintf(g_src[k].err, sizeof(g_src[k].err), "%s", err);
        if (!err[0]) g_src[k].fetched = (long)time(0);
      }
    UNLOCK();
    if (err[0]) {
      if (!*nfail) snprintf(first_err, fen, "%s", err);
      (*nfail)++;
    } else {
      (*nok)++;
    }
  }
}

static int cat_download_one(cat_q_t *q) {
  cat_t c;
  char old[PATH_LEN] = "", tmp[PATH_LEN], err[240] = "", sha[65] = "", dest[PATH_LEN];
  long long size = 0;
  LOCK();
  int k = cat_find(q->src, q->id);
  if (k < 0) {
    job_result(0, "%s больше нет в каталоге", q->id);
    UNLOCK();
    return -1;
  }
  c = g_cat[k];
  if (c.lib >= 0 && c.state != CS_LOCAL) snprintf(old, sizeof(old), "%s", g_lib[c.lib].path);
  job_label("Загрузка %s %s", c.name, c.version);
  UNLOCK();

  mkdirs(LIB_DIR);
  snprintf(tmp, sizeof(tmp), LIB_DIR "/.dl_%s.part", c.id);
  if (net_download_file(c.url, tmp, CAT_MAX_FILE, c.checksum, sha, &size, &g_job.prog, err, sizeof(err))) {
    LOCK();
    job_result(0, "%s: %s", c.name, err);
    UNLOCK();
    return -1;
  }
  if (has_ext(c.filename, ".elf")) {
    char mg[4] = {0};
    FILE *f = fopen(tmp, "rb");
    if (f) {
      if (fread(mg, 1, 4, f) != 4) mg[0] = 0;
      fclose(f);
    }
    if (memcmp(mg, "\x7f" "ELF", 4)) {
      unlink(tmp);
      LOCK();
      job_result(0, "%s: скачанный файл — не ELF (сервер вернул страницу?)", c.name);
      UNLOCK();
      return -1;
    }
  }

  LOCK();
  snprintf(dest, sizeof(dest), LIB_DIR "/%s", c.filename);
  if (file_exists(dest) && strcmp(dest, old)) {
    char have[65];
    if (!net_sha256_file(dest, have) && !strcasecmp(have, sha)) {
      unlink(tmp); /* the same file is already there: just adopt it */
      tmp[0] = 0;
    } else {
      char fn[128];
      free_name(fn, sizeof(fn), c.filename);
      snprintf(dest, sizeof(dest), LIB_DIR "/%s", fn);
    }
  }
  if (tmp[0] && rename(tmp, dest)) {
    unlink(tmp);
    job_result(0, "%s: не удалось сохранить (%s)", c.name, strerror(errno));
    UNLOCK();
    return -1;
  }
  cat_write_meta(dest, &c, sha);
  if (old[0] && strcmp(old, dest)) {
    path_migrate(old, dest);
    remove_with_meta(old);
  }
  cfg_save();
  stats_save();
  scan_library();
  build_view();
  cat_states();
  char sz[32];
  fmt_size(sz, sizeof(sz), (long)size);
  job_result(1, "%s %s %s (%s)", c.name, c.version, old[0] ? "обновлена" : "скачана", sz);
  notify("%s", g_job.msg);
  if (q->run) {
    log_add(C_GOLD, "Запуск после загрузки: %s", base_name(dest));
    launch_path(dest);
  }
  UNLOCK();
  return 0;
}

static void *cat_worker(void *arg) {
  (void)arg;
  for (;;) {
    LOCK();
    int refresh = g_job.refresh_wanted, quiet = g_job.refresh_quiet, force = g_job.refresh_force;
    cat_q_t q;
    int have_q = 0;
    if (refresh) g_job.refresh_wanted = 0;
    else if (g_job.nq) {
      q = g_job.q[0];
      memmove(&g_job.q[0], &g_job.q[1], sizeof(cat_q_t) * (size_t)(g_job.nq - 1));
      g_job.nq--;
      have_q = 1;
    }
    if ((!refresh && !have_q) || g_unload) {
      g_job.running = 0;
      g_job.kind = 0;
      g_job.label[0] = 0;
      UNLOCK();
      return 0;
    }
    g_job.kind = refresh ? 1 : 2;
    g_job.cancel = 0;
    __atomic_store_n(&g_job.prog.done, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_job.prog.total, -1, __ATOMIC_RELAXED);
    UNLOCK();

    /* Offline: do not open any network connection (would hang/crash on a console
     * with no link). Report it and move on; the cached catalog still shows. */
    if (!net_up()) {
      LOCK();
      if (!quiet) job_result(0, "Нет сети — каталог доступен только из сохранённой копии");
      UNLOCK();
      continue;
    }

    if (refresh) {
      int ok = 0, fail = 0;
      char ferr[200] = "";
      cat_fetch_sources(force, &ok, &fail, ferr, sizeof(ferr));
      LOCK();
      cat_load_all();
      if (fail && !quiet) job_result(0, "Каталог не обновлён: %s", ferr);
      else if (ok || !quiet)
        job_result(1, "Каталог: %d нагрузок, обновлений: %d", g_ncat, g_cat_updates);
      if (quiet == 2 && g_cat_updates) notify("Каталог Payloader: доступно обновлений — %d", g_cat_updates);
      UNLOCK();
    } else {
      cat_download_one(&q);
    }
  }
}

/* called with g_lock held */
static void cat_kick(void) {
  if (g_job.running) return;
  g_job.running = 1;
  g_job.prog.cancel = &g_job.cancel;
  if (spawn_thread(cat_worker, 0, 1 << 20)) g_job.running = 0;
}

static void cat_request_refresh(int force, int quiet) {
  g_job.refresh_wanted = 1;
  g_job.refresh_force = force;
  g_job.refresh_quiet = quiet;
  cat_kick();
}

/* queues a download/update of catalog item k; returns 0 or -1 */
static int cat_enqueue(int k, int run, char *msg, size_t n) {
  if (k < 0 || k >= g_ncat) {
    snprintf(msg, n, "Нет такой нагрузки в каталоге");
    return -1;
  }
  cat_t *c = &g_cat[k];
  for (int i = 0; i < g_job.nq; i++)
    if (!strcmp(g_job.q[i].id, c->id) && !strcmp(g_job.q[i].src, g_src[c->src].url)) {
      snprintf(msg, n, "%s уже в очереди", c->name);
      return -1;
    }
  if (g_job.nq >= (int)(sizeof(g_job.q) / sizeof(g_job.q[0]))) {
    snprintf(msg, n, "Очередь загрузок заполнена");
    return -1;
  }
  cat_q_t *q = &g_job.q[g_job.nq++];
  snprintf(q->src, sizeof(q->src), "%s", g_src[c->src].url);
  snprintf(q->id, sizeof(q->id), "%s", c->id);
  q->run = run;
  snprintf(msg, n, "%s: %s в очереди", c->name, c->state == CS_UPDATE ? "обновление" : "загрузка");
  cat_kick();
  return 0;
}

static int cat_update_all(char *msg, size_t n) {
  int cnt = 0;
  char m[160];
  for (int k = 0; k < g_ncat; k++)
    if (g_cat[k].state == CS_UPDATE && !cat_enqueue(k, 0, m, sizeof(m))) cnt++;
  if (cnt) snprintf(msg, n, "В очереди обновлений: %d", cnt);
  else snprintf(msg, n, "Обновлений нет");
  return cnt;
}

/* the catalog should be refreshed now (old or never fetched); after a failed
   attempt wait 10 minutes before trying again on our own */
static int cat_stale(void) {
  long now = (long)time(0);
  for (int i = 0; i < g_nsrc; i++) {
    src_t *s = &g_src[i];
    if (!s->enabled) continue;
    if (s->tried && now - s->tried < 600) continue;
    if (!s->fetched || now - s->fetched > CAT_STALE_S) return 1;
  }
  return 0;
}

static const char *cat_state_name(int s) {
  switch (s) {
  case CS_INSTALLED: return "Установлено";
  case CS_UPDATE: return "Обновление";
  case CS_LOCAL: return "Есть в библиотеке";
  }
  return "Скачать";
}
