/* Payloader BY_ChrisNWO — cleanup: junk files and traces of deleted games.
 *
 * Rules (modelled on PS5-Cleanup by xXBneutzerNameXx, GPL-3.0, where they
 * are tested on real consoles):
 *  - scan first, delete only what the user selected;
 *  - leftovers of games go through Sony's own uninstall service
 *    (sceAppInstUtilAppUnInstall / ...Pat / ...Addcont), so the database
 *    and the home screen stay consistent; files are removed only after that;
 *  - only game title IDs (PPSA/CUSA + 5 digits); system apps, homebrew
 *    tiles and anything that runs right now (/mnt/sandbox/<ID>_000) are
 *    never offered;
 *  - a game counts as present when it is in /user/app, on extended storage
 *    (/mnt/ext0, /mnt/ext1) or in /system_ex/app;
 *  - deletion never follows symlinks and stays inside a fixed list of
 *    folders.
 * Part of payloader.c. */

enum { CL_TEMP, CL_HTTPCACHE, CL_META, CL_PATCH, CL_ADDCONT, CL_APPLEFT, CL_PLLOG, CL_HBTILE, CL_WEBDATA,
       CL_DUMP, CL_PART, CL_BIGLOG, CL_PKG, CL_PLAYGO, CL_PUP, CL_TMPFILE,
       CL_STORECACHE, CL_SYSTEMP, CL_ERRREP, CL_EXTMETA, CL_DLDATA, CL_SHARE, CL_ADDMETA };

#define HOME_DIR ROOT "/user/home"

/* the home screen database: scanned as raw bytes for title IDs (read only) */
#define APP_DB ROOT "/system_data/priv/mms/app.db"

typedef struct {
  int kind;
  char id[16];
  char name[80];
  char path[PATH_LEN]; /* main folder / file */
  long long size;
  int def;  /* selected by default = safe: nothing installed needs it */
  int warn; /* ShadowMount present: a leftover may belong to a mounted image */
  char reason[160];
  long long fsize; /* single files: size and mtime at scan time, checked again */
  long fmtime;     /* right before deleting */
} clean_t;

#define MAX_CLEAN 512
static clean_t g_clean[MAX_CLEAN];
static int g_nclean, g_clean_gen;
static long long g_clean_last_freed;

static const char *g_clean_roots[] = {
    ROOT "/user/temp/share/",     ROOT "/system_data/httpcache/nobackup/",
    ROOT "/user/appmeta/",        ROOT "/system_data/priv/appmeta/",
    ROOT "/user/patch/",          ROOT "/user/addcont/",
    ROOT "/user/app/",                ROOT "/user/playgo/",
    ROOT "/user/data/ps5-coredump-dumper/coredumps/", ROOT "/data/ps5-coredump-dumper/coredumps/",
    /* places PS5-Cleanup (xXBneutzerNameXx) found to be safe on real consoles */
    ROOT "/user/catalog_downloader/conceptmeta/", ROOT "/user/catalog_downloader/appmeta/",
    ROOT "/user/bgft/trash/",          ROOT "/user/savedata/temp/",      ROOT "/user/temp/gls/screenshot/",
    ROOT "/user/temp/video_recording/", ROOT "/user/temp/common_temp/telemetry/",
    ROOT "/system_data/priv/error/history/", ROOT "/system_data/priv/appmeta/external/",
    ROOT "/user/download/",            ROOT "/user/system/share/",       ROOT "/user/appmeta/addcont/",
    ROOT "/user/appmeta/external/addcont/",
};

static int g_rm_logged; /* failures written to the log in this cleanup run */

/* path must be strictly inside one of the allowed folders */
static int clean_allowed(const char *p) {
  if (strstr(p, "/../") || strstr(p, "/./")) return 0;
  for (unsigned i = 0; i < sizeof(g_clean_roots) / sizeof(g_clean_roots[0]); i++) {
    size_t l = strlen(g_clean_roots[i]);
    if (!strncmp(p, g_clean_roots[i], l) && p[l] && p[l] != '/') return 1;
  }
  return 0;
}

/* size of a file/folder tree, symlinks not followed */
static long long du_path(const char *p, int depth) {
  struct stat st;
  if (lstat(p, &st)) return 0;
  if (!S_ISDIR(st.st_mode)) return S_ISREG(st.st_mode) ? (long long)st.st_size : 0;
  if (depth > 24) return 0;
  long long t = 0;
  DIR *d = opendir(p);
  struct dirent *e;
  if (!d) return 0;
  while ((e = readdir(d))) {
    char q[PATH_LEN];
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if ((size_t)snprintf(q, sizeof(q), "%s/%s", p, e->d_name) >= sizeof(q)) continue;
    t += du_path(q, depth + 1);
  }
  closedir(d);
  return t;
}

static void rm_fail(const char *p) {
  if (g_rm_logged++ < 5) log_add(C_WARN, "Не удалось удалить %s: %s", p, strerror(errno));
}

/* recursive delete; returns number of entries that could not be removed */
static int rm_tree(const char *p, int depth) {
  struct stat st;
  int fails = 0;
  if (!clean_allowed(p) || lstat(p, &st)) return 0;
  if (S_ISDIR(st.st_mode) && depth < 24) {
    DIR *d = opendir(p);
    struct dirent *e;
    if (d) {
      while ((e = readdir(d))) {
        char q[PATH_LEN];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if ((size_t)snprintf(q, sizeof(q), "%s/%s", p, e->d_name) >= sizeof(q)) {
          fails++;
          continue;
        }
        fails += rm_tree(q, depth + 1);
      }
      closedir(d);
    }
    if (rmdir(p)) {
      if (!fails) rm_fail(p); /* a folder that kept something: its files are already logged */
      fails++;
    }
  } else if (unlink(p)) { /* files and symlinks themselves */
    rm_fail(p);
    fails++;
  }
  return fails;
}

/* delete what is inside a folder, keep the folder */
static int rm_children(const char *dir) {
  DIR *d = opendir(dir);
  struct dirent *e;
  int fails = 0;
  if (!d) return 0;
  while ((e = readdir(d))) {
    char q[PATH_LEN];
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if ((size_t)snprintf(q, sizeof(q), "%s/%s", dir, e->d_name) >= sizeof(q)) continue;
    fails += rm_tree(q, 0);
  }
  closedir(d);
  return fails;
}

static int is_game_id(const char *id) {
  if (strlen(id) != 9) return 0;
  if (strncmp(id, "PPSA", 4) && strncmp(id, "CUSA", 4)) return 0;
  for (int i = 4; i < 9; i++)
    if (id[i] < '0' || id[i] > '9') return 0;
  return 1;
}

/* AAAA00000: four capital letters + five digits */
static int is_title_id(const char *id) {
  if (strlen(id) != 9) return 0;
  for (int i = 0; i < 4; i++)
    if (id[i] < 'A' || id[i] > 'Z') return 0;
  for (int i = 4; i < 9; i++)
    if (id[i] < '0' || id[i] > '9') return 0;
  return 1;
}

/* homebrew/payload tiles: not Sony system apps, not games, not trophies */
static int is_homebrew_id(const char *id) {
  return is_title_id(id) && !is_game_id(id) && strncmp(id, "NPXS", 4) &&
         strncmp(id, "NPWR", 4) && strncmp(id, "NPXX", 4);
}

static int update_work_file(const char *n) {
  static const char *names[] = {"delta.pkg", "latest.pbm", "latest.pbm.backup",
                                "patch_disc.relocinfo", "latest_deltasource.map"};
  for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    if (!strcmp(n, names[i])) return 1;
  return 0;
}

/* 1 = folder missing, empty or only update work files (no game), 0 = game */
static int app_dir_without_game(const char *p) {
  DIR *d = opendir(p);
  struct dirent *e;
  int empty = 1;
  if (!d) return errno == ENOENT ? 1 : 0;
  while ((e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (update_work_file(e->d_name)) continue;
    empty = 0;
    break;
  }
  closedir(d);
  return empty;
}

static int game_present(const char *id) {
  char p[PATH_LEN];
  static const char *where[] = {ROOT "/user/app", ROOT "/mnt/ext0/user/app",
                                ROOT "/mnt/ext1/user/app", ROOT "/system_ex/app"};
  for (unsigned i = 0; i < sizeof(where) / sizeof(where[0]); i++) {
    snprintf(p, sizeof(p), "%s/%s", where[i], id);
    if (!app_dir_without_game(p)) return 1;
  }
  return 0;
}

static int app_running(const char *id) {
  char p[PATH_LEN];
  snprintf(p, sizeof(p), ROOT "/mnt/sandbox/%s_000", id);
  return dir_exists(p);
}

/* titleName from appmeta param.json, "" if unknown */
static void meta_title(const char *id, char *out, size_t n) {
  static const char *where[] = {ROOT "/user/appmeta", ROOT "/system_data/priv/appmeta"};
  static char buf[16384];
  out[0] = 0;
  for (unsigned i = 0; i < 2 && !out[0]; i++) {
    char p[PATH_LEN];
    snprintf(p, sizeof(p), "%s/%s/param.json", where[i], id);
    if (read_small_file(p, buf, sizeof(buf)) <= 0) continue;
    const char *k = strstr(buf, "\"titleName\"");
    if (!k || !(k = strchr(k + 11, '"'))) continue;
    js_str(k, out, n);
  }
}

static clean_t *clean_add(int kind, const char *id, const char *path, int def) {
  if (g_nclean >= MAX_CLEAN) return 0;
  clean_t *c = &g_clean[g_nclean];
  for (int i = 0; i < g_nclean; i++) /* one entry per kind + id */
    if (g_clean[i].kind == kind && id[0] && !strcmp(g_clean[i].id, id)) return &g_clean[i];
  memset(c, 0, sizeof(*c));
  c->kind = kind;
  snprintf(c->id, sizeof(c->id), "%s", id);
  snprintf(c->path, sizeof(c->path), "%s", path);
  c->def = def;
  g_nclean++;
  return c;
}

static const char *clean_kind_name(int k) {
  switch (k) {
  case CL_TEMP: return "Временные файлы";
  case CL_HTTPCACHE: return "Кэш браузера и HTTP (может хранить офлайн-вебкит)";
  case CL_META: return "Следы удалённой игры (метаданные, плитка)";
  case CL_PATCH: return "Обновление без игры";
  case CL_ADDCONT: return "Дополнения без игры";
  case CL_APPLEFT: return "Остатки папки игры";
  case CL_PLLOG: return "Журнал Payloader";
  case CL_HBTILE: return "Ярлык программы без файлов";
  case CL_WEBDATA: return "Cookies браузера PS5";
  case CL_DUMP: return "Дамп сбоя";
  case CL_PART: return "Недокачанный файл";
  case CL_BIGLOG: return "Большой журнал";
  case CL_PKG: return "Установщик уже установленного";
  case CL_PLAYGO: return "Данные установки удалённой игры";
  case CL_PUP: return "Файл обновления системы";
  case CL_TMPFILE: return "Старый временный файл";
  case CL_STORECACHE: return "Кэш картинок Магазина";
  case CL_SYSTEMP: return "Временные файлы системы (загрузки, запись, телеметрия)";
  case CL_ERRREP: return "Отчёты об ошибках";
  case CL_EXTMETA: return "Сведения об играх на USB-дисках";
  case CL_DLDATA: return "Данные приложения без приложения";
  case CL_SHARE: return "Настройки «Поделиться» удалённых игр";
  case CL_ADDMETA: return "Сведения о дополнениях удалённых игр";
  }
  return "?";
}

/* scan games-related folder for orphans */
static void clean_scan_ids(const char *dir, int kind, int shadow) {
  DIR *d = opendir(dir);
  struct dirent *e;
  if (!d) return;
  while ((e = readdir(d))) {
    char p[PATH_LEN];
    if (!is_game_id(e->d_name) || app_running(e->d_name)) continue;
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    if (kind == CL_APPLEFT) {
      struct stat st;
      if (lstat(p, &st) || !S_ISDIR(st.st_mode) || !app_dir_without_game(p)) continue;
      /* same id present elsewhere (ext storage) = not a leftover */
      char q[PATH_LEN];
      int other = 0;
      for (int x = 0; x < 2 && !other; x++) {
        snprintf(q, sizeof(q), ROOT "/mnt/ext%d/user/app/%s", x, e->d_name);
        other = !app_dir_without_game(q);
      }
      if (other) continue;
    } else if (game_present(e->d_name)) {
      continue;
    }
    clean_t *c = clean_add(kind, e->d_name, p, 0);
    if (!c) break;
    c->size += du_path(p, 0);
    c->warn = shadow;
  }
  closedir(d);
}

/* a homebrew tile is orphaned when no copy of the app has its param.json */
static int hb_files_present(const char *id) {
  static const char *where[] = {ROOT "/user/app", ROOT "/mnt/ext0/user/app",
                                ROOT "/mnt/ext1/user/app", ROOT "/system_ex/app"};
  char p[PATH_LEN];
  for (unsigned i = 0; i < sizeof(where) / sizeof(where[0]); i++) {
    snprintf(p, sizeof(p), "%s/%s/sce_sys/param.json", where[i], id);
    if (file_exists(p)) return 1;
  }
  return 0;
}

static void hb_consider(const char *id) {
  if (!is_homebrew_id(id) || app_running(id) || hb_files_present(id)) return;
  clean_t *c = clean_add(CL_HBTILE, id, "", 0);
  if (!c) return;
  char p[PATH_LEN];
  snprintf(p, sizeof(p), ROOT "/user/appmeta/%s", id);
  if (dir_exists(p)) {
    snprintf(c->path, sizeof(c->path), "%s", p);
    c->size = du_path(p, 0);
  }
}

/* tiles registered in the database whose program is gone (for example a
   payload that put its icon into /system_ex, which is reset on reboot) */
static void clean_scan_tiles(void) {
  DIR *d;
  struct dirent *e;
  static const char *metas[] = {ROOT "/user/appmeta", ROOT "/system_data/priv/appmeta"};
  for (unsigned i = 0; i < 2; i++)
    if ((d = opendir(metas[i]))) {
      while ((e = readdir(d))) hb_consider(e->d_name);
      closedir(d);
    }
  FILE *f = fopen(APP_DB, "rb");
  if (!f) return;
  static char buf[65536 + 16];
  size_t keep = 0, n;
  while ((n = fread(buf + keep, 1, 65536, f)) > 0) {
    size_t len = keep + n;
    for (size_t i = 0; i + 9 <= len; i++) {
      /* standalone ID: not glued to other letters/digits, not "ID_00" of a content id */
      if (i > 0 && (isalnum((unsigned char)buf[i - 1]) || buf[i - 1] == '-')) continue;
      if (i + 9 < len && (isalnum((unsigned char)buf[i + 9]) || buf[i + 9] == '_')) continue;
      if (i + 9 == len) break; /* may continue in the next block */
      char id[10];
      memcpy(id, buf + i, 9);
      id[9] = 0;
      if (is_title_id(id)) hb_consider(id);
    }
    keep = len < 10 ? len : 10;
    memmove(buf, buf + len - keep, keep);
  }
  fclose(f);
}

static int ver_cmp(const char *a, const char *b); /* pl_catalog.inc: PLK version rules */

/* ---------- files: crash dumps, unfinished transfers, big logs, installers ----------
 * Rules follow ps5-disk-space-analyzer (igorwojda, GPL-3.0), which takes the
 * package header rules from ps5upload. Only the internal drive is walked;
 * game folders, saves, system folders and the folders game loaders run
 * packages from are never entered. */
#define CL_MIB (1024ll * 1024)
#define CL_PART_AGE (24 * 3600)
#define CL_AVA_AGE (7 * 24 * 3600)
#define CL_QUIET 3600

static int ends_with_ci(const char *s, const char *t) {
  size_t a = strlen(s), b = strlen(t);
  return a >= b && !strcasecmp(s + a - b, t);
}

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t le64(const unsigned char *p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
  return v;
}

static int read_at(int fd, uint64_t off, void *buf, size_t n) {
  return pread(fd, buf, n, (off_t)off) == (ssize_t)n ? 0 : -1;
}

typedef struct {
  char title[10];
  char content[40];
  char kind; /* 'b' game, 'p' update, 'd' add-on, 'l' license, 0 unknown */
  char version[24];
} pkginfo_t;

/* "\x7FCNT" package, or the PS5 container "\x7FFIH" around it */
static int pkg_info(const char *path, long long size, pkginfo_t *pi) {
  memset(pi, 0, sizeof(*pi));
  int fd = open(path, O_RDONLY | O_NOFOLLOW);
  if (fd < 0) return -1;
  unsigned char head[0xA0], cnt[0xA0];
  uint64_t base = 0;
  int ok = size >= 0xA0 && !read_at(fd, 0, head, sizeof(head));
  if (ok && be32(head) == 0x7F464948u) {
    base = le64(head + 0x58);
    ok = base && base < (uint64_t)size && (uint64_t)size - base >= 0xA0 && !read_at(fd, base, cnt, sizeof(cnt));
  } else if (ok) {
    memcpy(cnt, head, sizeof(cnt));
  }
  if (ok && be32(cnt) == 0x7F434E54u) {
    char cid[37];
    memcpy(cid, cnt + 0x40, 36);
    cid[36] = 0;
    if (strlen(cid) >= 20 && cid[6] == '-' && cid[16] == '_') {
      memcpy(pi->title, cid + 7, 9);
      pi->title[9] = 0;
      if (!is_title_id(pi->title)) pi->title[0] = 0;
    }
    if (pi->title[0]) {
      snprintf(pi->content, sizeof(pi->content), "%s", cid);
      uint32_t type = be32(cnt + 0x74), flags = be32(cnt + 0x78);
      if (type == 0x1B || type == 0x21) pi->kind = 'd';
      else if (type == 0x1C || type == 0x22) pi->kind = 'l';
      else if (flags & 0x40100000u) pi->kind = 'p';
      else if (type == 0x1A || type == 0x20 || type == 0x26) pi->kind = 'b';
      uint32_t entries = be32(cnt + 0x10), table = be32(cnt + 0x18);
      if (entries && entries <= 1024 && base + table + (uint64_t)entries * 0x20 <= (uint64_t)size) {
        unsigned char *t = malloc((size_t)entries * 0x20);
        uint32_t js_off = 0, js_sz = 0, sfo_off = 0, sfo_sz = 0;
        if (t && !read_at(fd, base + table, t, (size_t)entries * 0x20))
          for (uint32_t i = 0; i < entries; i++) {
            uint32_t id = be32(t + i * 0x20);
            if (id == 0x2000) js_off = be32(t + i * 0x20 + 0x10), js_sz = be32(t + i * 0x20 + 0x14);
            if (id == 0x1000) sfo_off = be32(t + i * 0x20 + 0x10), sfo_sz = be32(t + i * 0x20 + 0x14);
          }
        free(t);
        if (js_sz && js_sz <= 65536 && base + js_off + js_sz <= (uint64_t)size) {
          char *js = calloc(1, js_sz + 1);
          if (js && !read_at(fd, base + js_off, js, js_sz)) {
            const char *keys[] = {"\"contentVersion\"", "\"masterVersion\""};
            for (int k = 0; k < 2 && !pi->version[0]; k++) {
              const char *q = strstr(js, keys[k]);
              if (q && (q = strchr(q + strlen(keys[k]), '"'))) js_str(q, pi->version, sizeof(pi->version));
            }
          }
          free(js);
        }
        if (!pi->version[0] && sfo_sz >= 0x14 && sfo_sz <= 65536 && base + sfo_off + sfo_sz <= (uint64_t)size) {
          unsigned char *sf = calloc(1, sfo_sz + 1);
          if (sf && !read_at(fd, base + sfo_off, sf, sfo_sz) && !memcmp(sf, "\0PSF", 4)) {
            uint32_t ko = (uint32_t)sf[8] | sf[9] << 8 | sf[10] << 16 | (uint32_t)sf[11] << 24;
            uint32_t dof = (uint32_t)sf[12] | sf[13] << 8 | sf[14] << 16 | (uint32_t)sf[15] << 24;
            uint32_t n = (uint32_t)sf[16] | sf[17] << 8 | sf[18] << 16 | (uint32_t)sf[19] << 24;
            for (uint32_t i = 0; i < n && 0x14 + (i + 1) * 16 <= sfo_sz; i++) {
              const unsigned char *e = sf + 0x14 + i * 16;
              uint32_t kof = (uint32_t)e[0] | e[1] << 8, len = (uint32_t)e[4] | e[5] << 8 | e[6] << 16;
              uint32_t dof2 = (uint32_t)e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
              if (ko + kof < sfo_sz && !strcmp((const char *)sf + ko + kof, "APP_VER") &&
                  dof + dof2 + len <= sfo_sz) {
                snprintf(pi->version, sizeof(pi->version), "%.*s", (int)len, (const char *)sf + dof + dof2);
                break;
              }
            }
          }
          free(sf);
        }
      }
    }
  }
  close(fd);
  return pi->title[0] ? 0 : -1;
}

/* the installed copy (regular file, not a link) on any drive */
static int installed_file(const char *rel, struct stat *out) {
  static const char *roots[] = {ROOT "/user", ROOT "/mnt/ext0/user", ROOT "/mnt/ext1/user"};
  for (unsigned i = 0; i < 3; i++) {
    char p[PATH_LEN];
    snprintf(p, sizeof(p), "%s/%s", roots[i], rel);
    if (!lstat(p, out) && S_ISREG(out->st_mode)) return 0;
  }
  return -1;
}

/* an installer .pkg whose content is installed: 1 safe, 0 check, -1 not listed */
static int pkg_installed(const char *path, const struct stat *pst, char *why, size_t n) {
  pkginfo_t pi;
  if (pkg_info(path, (long long)pst->st_size, &pi)) return -1;
  char game[80] = "", rel[PATH_LEN];
  meta_title(pi.title, game, sizeof(game));
  if (!game[0]) snprintf(game, sizeof(game), "%s", pi.title);
  struct stat ist;
  long now = (long)time(0);
  if (pi.kind == 'b') {
    snprintf(rel, sizeof(rel), "app/%s/app.pkg", pi.title);
    if (installed_file(rel, &ist)) return -1;
    if (ist.st_ino == pst->st_ino && ist.st_dev == pst->st_dev) return -1; /* it IS the game */
    /* the installed app.pkg is half to twice the installer */
    if ((long long)ist.st_size * 2 < (long long)pst->st_size || (long long)ist.st_size > 2 * (long long)pst->st_size)
      return -1;
    snprintf(why, n, "%s установлена — это её установщик", game);
    return now - (long)ist.st_mtime > CL_QUIET ? 1 : 0; /* an install may still run */
  }
  if (pi.kind == 'p') {
    snprintf(rel, sizeof(rel), "patch/%s/patch.pkg", pi.title);
    if (installed_file(rel, &ist) || (ist.st_ino == pst->st_ino && ist.st_dev == pst->st_dev)) return -1;
    char ip[PATH_LEN];
    pkginfo_t ii;
    snprintf(ip, sizeof(ip), ROOT "/user/%s", rel);
    int known = pi.version[0] && !pkg_info(ip, (long long)ist.st_size, &ii) && ii.version[0];
    if (known && ver_cmp(ii.version, pi.version) >= 0) {
      snprintf(why, n, "Обновление %s %s уже установлено (стоит %s)", game, pi.version, ii.version);
      return now - (long)ist.st_mtime > CL_QUIET ? 1 : 0;
    }
    snprintf(why, n, "Обновление %s: установленную версию сравнить не удалось — проверьте", game);
    return 0;
  }
  if (pi.kind == 'd') {
    char dir[PATH_LEN];
    snprintf(dir, sizeof(dir), ROOT "/user/addcont/%s", pi.title);
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;
    while (d && (e = readdir(d)) && !found) {
      if (e->d_name[0] == '.') continue;
      char ap[PATH_LEN];
      snprintf(ap, sizeof(ap), "%s/%s/ac.pkg", dir, e->d_name);
      pkginfo_t ai;
      if (!lstat(ap, &ist) && S_ISREG(ist.st_mode) && !(ist.st_ino == pst->st_ino && ist.st_dev == pst->st_dev) &&
          !pkg_info(ap, (long long)ist.st_size, &ai) && !strcmp(ai.content, pi.content))
        found = 1;
    }
    if (d) closedir(d);
    if (!found) return -1;
    snprintf(why, n, "Дополнение к %s установлено — это его установщик", game);
    return now - (long)ist.st_mtime > CL_QUIET ? 1 : 0;
  }
  return -1; /* licenses and unknown kinds: never guessed */
}

static int is_digits(const char *a, const char *b) {
  if (a >= b) return 0;
  for (; a < b; a++)
    if (*a < '0' || *a > '9') return 0;
  return 1;
}

static clean_t *clean_add_file(int kind, const char *path, const struct stat *st, int def, const char *why) {
  if (g_nclean >= MAX_CLEAN) return 0;
  clean_t *c = &g_clean[g_nclean++];
  memset(c, 0, sizeof(*c));
  c->kind = kind;
  snprintf(c->path, sizeof(c->path), "%s", path);
  snprintf(c->name, sizeof(c->name), "%s", base_name(path));
  utf8_cut(c->name, sizeof(c->name) - 1);
  snprintf(c->reason, sizeof(c->reason), "%s", why);
  c->size = (long long)st->st_size;
  c->fsize = (long long)st->st_size;
  c->fmtime = (long)st->st_mtime;
  c->def = def;
  return c;
}

static void clean_file(const char *p, const struct stat *st, long now) {
  const char *name = base_name(p);
  long age = now - (long)st->st_mtime;
  long long sz = (long long)st->st_size;
  char why[160];
  if (ends_with_ci(name, ".prosperodmp")) {
    clean_add_file(CL_DUMP, p, st, 1, "Дамп сбоя приложения (нужен только разработчикам)");
    return;
  }
  if (ends_with_ci(name, ".pkg")) {
    int r = pkg_installed(p, st, why, sizeof(why));
    if (r >= 0) clean_add_file(CL_PKG, p, st, r == 1, why);
    return;
  }
  if (ends_with_ci(name, ".pup")) {
    clean_add_file(CL_PUP, p, st, 0, "Файл обновления системы: консоль может установить его отсюда — проверьте");
    return;
  }
  if (ends_with_ci(name, ".ava-part")) {
    if (sz >= CL_MIB && age > CL_AVA_AGE) clean_add_file(CL_PART, p, st, 1, "Недокачанная загрузка ps5upload старше 7 дней");
    return;
  }
  static const char *tails[] = {".pkg.part", ".part", ".ferry-part", ".crdownload"};
  for (unsigned i = 0; i < 4; i++)
    if (ends_with_ci(name, tails[i])) {
      if (sz >= CL_MIB && age > CL_PART_AGE) {
        snprintf(why, sizeof(why), "Недокачанный файл, не менялся %ld дн.", age / 86400);
        clean_add_file(CL_PART, p, st, 1, why);
      }
      return;
    }
  if (ends_with_ci(name, ".partial")) {
    char js[PATH_LEN + 8];
    snprintf(js, sizeof(js), "%s.json", p);
    if (sz >= CL_MIB && age > CL_PART_AGE && !file_exists(js))
      clean_add_file(CL_PART, p, st, 0, "Недокачанная загрузка — проверьте, что не будете её докачивать");
    return;
  }
  if (ends_with_ci(name, ".tmp")) {
    if (sz >= CL_MIB && age > CL_PART_AGE)
      clean_add_file(CL_TMPFILE, p, st, 0, "Временный файл, не менялся больше суток — проверьте");
    return;
  }
  /* app.log, debug.log.1, events.log.old; 000123.log is LevelDB data */
  char b[256];
  snprintf(b, sizeof(b), "%s", name);
  size_t l = strlen(b);
  if (ends_with_ci(b, ".old") || ends_with_ci(b, ".bak")) b[l -= 4] = 0;
  char *dot = strrchr(b, '.');
  if (dot && is_digits(dot + 1, b + l)) *dot = 0;
  if (!ends_with_ci(b, ".log") || sz < 10 * CL_MIB) return;
  b[strlen(b) - 4] = 0;
  if (is_digits(b, b + strlen(b))) return;
  if (age < CL_QUIET) return; /* still being written: space would come back only later */
  clean_add_file(CL_BIGLOG, p, st, 1, "Журнал программы больше 10 МБ, давно не пишется");
}

/* folders never entered: games, saves, system data, game loaders' folders */
static int clean_skip_dir(const char *p) {
  static const char *skip[] = {
      ROOT "/user/app",          ROOT "/user/patch",        ROOT "/user/addcont",      ROOT "/user/playgo",
      ROOT "/user/home",         ROOT "/user/system",       ROOT "/user/license",      ROOT "/user/settings",
      ROOT "/user/appmeta",      ROOT "/user/av_contents",  ROOT "/user/data/homebrew", ROOT "/user/data/etaHEN",
      ROOT "/user/data/krakenmount", ROOT "/user/data/shadowmount", ROOT "/user/data/playden",
      ROOT "/user/data/playden-games", ROOT "/user/data/payloader", ROOT "/user/temp/share",
      ROOT "/user/data/ps5-coredump-dumper"};
  for (unsigned i = 0; i < sizeof(skip) / sizeof(skip[0]); i++)
    if (!strcmp(p, skip[i])) return 1;
  return ends_with_ci(p, "/backports");
}

static void clean_walk(const char *dir, int depth, long now, int *budget) {
  if (depth > 12 || --*budget < 0) return;
  DIR *d = opendir(dir);
  struct dirent *e;
  if (!d) return;
  while ((e = readdir(d)) && *budget > 0 && g_nclean < MAX_CLEAN) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char p[PATH_LEN];
    if ((size_t)snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= sizeof(p)) continue;
    struct stat st;
    if (lstat(p, &st)) continue;
    if (S_ISDIR(st.st_mode)) {
      if (!clean_skip_dir(p)) clean_walk(p, depth + 1, now, budget);
    } else if (S_ISREG(st.st_mode)) {
      --*budget;
      clean_file(p, &st, now);
    }
  }
  closedir(d);
}

/* /user/playgo/{app,patch,addcont}/<content ID> of games that are not installed */
static void clean_scan_playgo(int shadow) {
  static const char *kinds[] = {"app", "patch", "addcont"};
  for (int k = 0; k < 3; k++) {
    char dir[PATH_LEN];
    snprintf(dir, sizeof(dir), ROOT "/user/playgo/%s", kinds[k]);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
      char id[10], p[PATH_LEN];
      if (strlen(e->d_name) < 17 || e->d_name[6] != '-') continue;
      memcpy(id, e->d_name + 7, 9);
      id[9] = 0;
      if (!is_game_id(id) || game_present(id) || app_running(id)) continue;
      snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
      char key[16];
      snprintf(key, sizeof(key), "%.9s%c", id, kinds[k][1]);
      clean_t *c = clean_add(CL_PLAYGO, key, p, 0);
      if (!c) break;
      snprintf(c->id, sizeof(c->id), "%s", id);
      c->size = du_path(p, 0);
      c->warn = shadow;
    }
    if (d) closedir(d);
  }
}

/* an app is still known to the console somewhere: its data is needed */
static int app_known(const char *id) {
  char p[PATH_LEN];
  if (game_present(id) || app_running(id)) return 1;
  static const char *metas[] = {ROOT "/user/appmeta", ROOT "/system_data/priv/appmeta",
                                ROOT "/system_data/priv/appmeta/external"};
  for (unsigned i = 0; i < 3; i++) {
    snprintf(p, sizeof(p), "%s/%s", metas[i], id);
    if (dir_exists(p)) return 1;
  }
  return 0;
}

/* /download0 of these must stay: YouTube's is the Y2JB jailbreak entry,
   PS5LM Plus keeps its storage there (PS5-Cleanup, ps5-disk-space-analyzer) */
static int keep_download(const char *id) {
  return !strcmp(id, "PPSA01650") || !strcmp(id, "PPSA01651") || !strcmp(id, "PPSA01652") ||
         !strcmp(id, "PPSA99581");
}

/* one entry for everything inside a folder (the folder stays) */
static void clean_add_contents(int kind, const char *key, const char *dir, int def, const char *name) {
  if (!dir_exists(dir)) return;
  long long sz = du_path(dir, 0);
  if (sz <= 0) return;
  clean_t *c = clean_add(kind, key, dir, def);
  if (!c) return;
  c->size = sz;
  snprintf(c->name, sizeof(c->name), "%s", name);
}

/* one entry per <title ID> sub-folder that matches want(id) */
static void clean_add_ids(int kind, const char *dir, int def, int (*want)(const char *), int shadow) {
  DIR *d = opendir(dir);
  struct dirent *e;
  while (d && (e = readdir(d))) {
    if (!is_title_id(e->d_name) || !strncmp(e->d_name, "NPXS", 4) || !want(e->d_name)) continue;
    char p[PATH_LEN], key[16];
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    struct stat st;
    if (lstat(p, &st) || !S_ISDIR(st.st_mode)) continue;
    snprintf(key, sizeof(key), "%s", e->d_name);
    clean_t *c = clean_add(kind, key, p, def);
    if (!c) break;
    c->size = du_path(p, 0);
    c->warn = shadow;
  }
  if (d) closedir(d);
}

static int want_unknown(const char *id) { return !app_known(id) && !keep_download(id); }
static int want_not_present(const char *id) { return !game_present(id) && !app_running(id); }
static int want_any(const char *id) { (void)id; return 1; }

static void clean_scan_system(int shadow) {
  clean_add_contents(CL_STORECACHE, "store1", ROOT "/user/catalog_downloader/conceptmeta", 1,
                     "/user/catalog_downloader/conceptmeta");
  clean_add_contents(CL_STORECACHE, "store2", ROOT "/user/catalog_downloader/appmeta", 1,
                     "/user/catalog_downloader/appmeta");
  static const char *tmps[] = {ROOT "/user/bgft/trash", ROOT "/user/savedata/temp", ROOT "/user/temp/gls/screenshot",
                               ROOT "/user/temp/video_recording", ROOT "/user/temp/common_temp/telemetry"};
  for (unsigned i = 0; i < sizeof(tmps) / sizeof(tmps[0]); i++) {
    char key[16];
    snprintf(key, sizeof(key), "tmp%u", i);
    clean_add_contents(CL_SYSTEMP, key, tmps[i], 1, tmps[i] + strlen(ROOT));
  }
  /* error reports: only the *.json files */
  {
    DIR *d = opendir(ROOT "/system_data/priv/error/history");
    struct dirent *e;
    long long sz = 0;
    int n = 0;
    while (d && (e = readdir(d))) {
      if (!ends_with_ci(e->d_name, ".json")) continue;
      char p[PATH_LEN];
      struct stat st;
      snprintf(p, sizeof(p), ROOT "/system_data/priv/error/history/%s", e->d_name);
      if (!lstat(p, &st) && S_ISREG(st.st_mode)) {
        sz += (long long)st.st_size;
        n++;
      }
    }
    if (d) closedir(d);
    clean_t *c;
    if (n && (c = clean_add(CL_ERRREP, "errors", ROOT "/system_data/priv/error/history", 1))) {
      c->size = sz;
      snprintf(c->name, sizeof(c->name), "Отчётов: %d", n);
    }
  }
  clean_add_ids(CL_EXTMETA, ROOT "/system_data/priv/appmeta/external", 1, want_any, 0);
  clean_add_ids(CL_DLDATA, ROOT "/user/download", 0, want_unknown, shadow);
  clean_add_ids(CL_SHARE, ROOT "/user/system/share", 0, want_not_present, shadow);
  clean_add_ids(CL_ADDMETA, ROOT "/user/appmeta/addcont", 0, want_not_present, shadow);
  clean_add_ids(CL_ADDMETA, ROOT "/user/appmeta/external/addcont", 0, want_not_present, shadow);
}

static void clean_scan(void) {
  int shadow = dir_exists(ROOT "/data/shadowmount") || proc_running("shadowmountplus");
  g_nclean = 0;
  g_clean_gen++;

  clean_t *c;
  if ((c = clean_add(CL_TEMP, "", ROOT "/user/temp/share", 1))) c->size = du_path(c->path, 0);

  clean_scan_ids(ROOT "/user/appmeta", CL_META, shadow);
  clean_scan_ids(ROOT "/system_data/priv/appmeta", CL_META, shadow);
  clean_scan_ids(ROOT "/user/patch", CL_PATCH, shadow);
  clean_scan_ids(ROOT "/user/addcont", CL_ADDCONT, shadow);
  clean_scan_ids(ROOT "/user/app", CL_APPLEFT, shadow);
  clean_scan_tiles();
  clean_scan_playgo(shadow);
  clean_scan_system(shadow);

  /* crash dumps saved by the core dump payload */
  {
    clean_t *cd;
    const char *cdp = dir_exists(ROOT "/data/ps5-coredump-dumper/coredumps")
                          ? ROOT "/data/ps5-coredump-dumper/coredumps"
                          : ROOT "/user/data/ps5-coredump-dumper/coredumps";
    if (dir_exists(cdp) && (cd = clean_add(CL_DUMP, "coredumper", cdp, 1))) {
      cd->size = du_path(cd->path, 0);
      snprintf(cd->name, sizeof(cd->name), "ps5-coredump-dumper/coredumps");
      snprintf(cd->reason, sizeof(cd->reason), "Дампы сбоев, сохранённые нагрузкой ps5-coredump-dumper");
    }
  }
  /* files: walk the internal drive (and /devlog, where the system keeps crash dumps) */
  {
    long now = (long)time(0);
    int budget = 200000;
    clean_walk(ROOT "/user", 0, now, &budget);
    if (dir_exists(ROOT "/devlog")) clean_walk(ROOT "/devlog", 0, now, &budget);
  }


  struct stat st;
  if (!stat(LOG_PATH, &st) && st.st_size > 256 * 1024 &&
      (c = clean_add(CL_PLLOG, "", LOG_PATH, 1)))
    c->size = (long long)st.st_size;

  /* drop empty generic entries; names for game ids */
  int j = 0;
  for (int i = 0; i < g_nclean; i++) {
    c = &g_clean[i];
    if ((c->kind == CL_TEMP || c->kind == CL_HTTPCACHE || c->kind == CL_WEBDATA || c->kind == CL_DUMP) &&
        c->size <= 0)
      continue;
    if (c->kind == CL_HBTILE && !strcmp(c->id, APP_TITLE_ID)) continue; /* ours: own button */
    if (c->id[0] && is_title_id(c->id) && c->kind != CL_WEBDATA) meta_title(c->id, c->name, sizeof(c->name));
    if (!c->reason[0]) {
      const char *r = "";
      switch (c->kind) {
      case CL_TEMP: r = "Временные файлы системы и приложений"; break;
      case CL_HTTPCACHE: r = "Кэш браузера. ВНИМАНИЕ: в офлайн-схеме тут может лежать вебкит-загрузчик — очищайте, только если хост онлайн"; break;
      case CL_META: r = "Игры нет ни на одном диске; снимается службой Sony"; break;
      case CL_PATCH: r = "Обновление игры, которой нет ни на одном диске"; break;
      case CL_ADDCONT: r = "Дополнения игры, которой нет ни на одном диске"; break;
      case CL_APPLEFT: r = "В папке игры остались только файлы незавершённой установки"; break;
      case CL_PLLOG: r = "Журнал Payloader больше 256 КБ (будет начат заново)"; break;
      case CL_HBTILE: r = "Плитка в меню есть, а самой программы нет"; break;
      case CL_WEBDATA: r = "Только cookies браузера (вход на сайты сбросится). Офлайн-вебкит в webkit/shell не трогается"; break;
      case CL_PLAYGO: r = "Данные установки игры, которой нет ни на одном диске"; break;
      case CL_STORECACHE: r = "Обложки и картинки Магазина: консоль скачает заново"; break;
      case CL_SYSTEMP: r = "Временные файлы фоновых загрузок, сохранений, скриншотов, записи и телеметрии"; break;
      case CL_ERRREP: r = "Сохранённые отчёты об ошибках (в «Настройки → Система» их больше не будет)"; break;
      case CL_EXTMETA: r = "Сведения об играх на USB-дисках: консоль создаст их заново"; break;
      case CL_DLDATA: r = "Данные приложения (download0), самого приложения нет ни на одном диске"; break;
      case CL_SHARE: r = "Настройки трансляций и снимков для игры, которой больше нет"; break;
      case CL_ADDMETA: r = "Сведения о дополнениях игры, которой нет ни на одном диске"; break;
      }
      snprintf(c->reason, sizeof(c->reason), "%s", r);
    }
    g_clean[j++] = *c;
  }
  g_nclean = j;
}

static long long clean_total(int only_default) {
  long long t = 0;
  for (int i = 0; i < g_nclean; i++)
    if (!only_default || g_clean[i].def) t += g_clean[i].size;
  return t;
}

static int clean_count(int kind_min) {
  int n = 0;
  for (int i = 0; i < g_nclean; i++)
    if (g_clean[i].kind >= kind_min && g_clean[i].kind <= CL_APPLEFT) n++;
  return n;
}

/* 1 if the id occurs in the home screen database */
static int tile_in_db(const char *id) {
  FILE *f = fopen(APP_DB, "rb");
  if (!f) return 0;
  static char buf[65536 + 16];
  size_t keep = 0, n, l = strlen(id);
  int found = 0;
  while (!found && (n = fread(buf + keep, 1, 65536, f)) > 0) {
    size_t len = keep + n;
    for (size_t i = 0; i + l <= len && !found; i++)
      if (!memcmp(buf + i, id, l)) found = 1;
    keep = len < 10 ? len : 10;
    memmove(buf, buf + len - keep, keep);
  }
  fclose(f);
  return found;
}

/* Sony's install service must be initialised before uninstall calls */
static void appinst_init(void) {
  static int done;
  if (done) return;
  done = 1;
  int (*init)(void) = (int (*)(void))dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilInitialize");
  if (init) log_add(C_DIM, "sceAppInstUtilInitialize: 0x%x", init());
}

typedef int (*uninst_fn)(const char *);
typedef int (*uninst_ac_fn)(const char *, const char *);

/* removes a home screen tile by title id through Sony's uninstall service,
   then its metadata folders. Returns 0 when the tile is gone from the
   database (or was not there), 1 otherwise. msg: human readable result. */
static int tile_remove(const char *id, char *msg, size_t n) {
  char p[PATH_LEN];
  int r = -1;
  appinst_init();
  uninst_fn un = (uninst_fn)dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppUnInstall");
  if (un) {
    r = un(id);
    log_add(r ? C_WARN : C_OK, "Удаление ярлыка %s службой Sony: 0x%x", id, r);
  }
  snprintf(p, sizeof(p), ROOT "/user/appmeta/%s", id);
  rm_tree(p, 0);
  snprintf(p, sizeof(p), ROOT "/system_data/priv/appmeta/%s", id);
  rm_tree(p, 0);
  snprintf(p, sizeof(p), ROOT "/user/app/%s", id);
  if (app_dir_without_game(p)) rm_tree(p, 0);
  /* 0x80A30010-ish "not installed" codes still mean: nothing left in the DB */
  int ok = un && (r == 0 || !tile_in_db(id));
  if (msg)
    snprintf(msg, n, ok ? "Ярлык %s удалён. Если он ещё виден — перезагрузите консоль"
                        : "Служба Sony не удалила ярлык %s (код 0x%x)",
             id, r);
  return ok ? 0 : 1;
}

/* deletes one entry; returns 0 when nothing is left */
/* a single file found by the walk: still the same file, still in an allowed place */
static int clean_file_ok(const clean_t *c) {
  const char *p = c->path;
  if (strstr(p, "/../") || strstr(p, "/./")) return 0;
  if (strncmp(p, ROOT "/user/", strlen(ROOT "/user/")) && strncmp(p, ROOT "/devlog/", strlen(ROOT "/devlog/")))
    return 0;
  char dir[PATH_LEN];
  snprintf(dir, sizeof(dir), "%s", p);
  for (char *sl; (sl = strrchr(dir, '/')) && sl > dir;) {
    *sl = 0;
    if (clean_skip_dir(dir)) return 0;
  }
  struct stat st;
  return !lstat(p, &st) && S_ISREG(st.st_mode) && (long long)st.st_size == c->fsize && (long)st.st_mtime == c->fmtime;
}

static int clean_one(clean_t *c) {
  int fails = 0, r;
  char p[PATH_LEN];
  if (c->kind >= CL_META && c->kind <= CL_APPLEFT) appinst_init();
  switch (c->kind) {
  case CL_TEMP:
  case CL_HTTPCACHE:
    fails = rm_children(c->path);
    break;
  case CL_DUMP:
    if (dir_exists(c->path)) fails = rm_children(c->path);
    else if (!clean_file_ok(c)) {
      log_add(C_WARN, "Пропущен (файл изменился): %s", c->path);
      fails = 1;
    } else if (unlink(c->path)) fails = 1;
    break;
  case CL_PART:
  case CL_BIGLOG:
  case CL_PKG:
  case CL_PUP:
  case CL_TMPFILE:
    if (!clean_file_ok(c)) {
      log_add(C_WARN, "Пропущен (файл изменился или в защищённой папке): %s", c->path);
      fails = 1;
    } else if (unlink(c->path)) {
      log_add(C_WARN, "Не удалось удалить %s: %s", c->path, strerror(errno));
      fails = 1;
    }
    break;
  case CL_PLAYGO:
  case CL_EXTMETA:
  case CL_DLDATA:
  case CL_SHARE:
  case CL_ADDMETA:
    if (dir_exists(c->path)) fails = rm_tree(c->path, 0);
    break;
  case CL_STORECACHE:
  case CL_SYSTEMP:
    fails = rm_children(c->path);
    break;
  case CL_ERRREP: {
    DIR *d = opendir(c->path);
    struct dirent *e;
    while (d && (e = readdir(d))) {
      if (!ends_with_ci(e->d_name, ".json")) continue;
      snprintf(p, sizeof(p), "%s/%s", c->path, e->d_name);
      fails += rm_tree(p, 0);
    }
    if (d) closedir(d);
    break;
  }
  case CL_PLLOG: {
    FILE *f = fopen(c->path, "w");
    if (f) fclose(f);
    else fails = 1;
    break;
  }
  case CL_META:
  case CL_APPLEFT: {
    uninst_fn un = (uninst_fn)dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppUnInstall");
    if (un) {
      r = un(c->id);
      log_add(C_DIM, "Удаление %s службой Sony: 0x%x", c->id, r);
    }
    snprintf(p, sizeof(p), ROOT "/user/appmeta/%s", c->id);
    fails += rm_tree(p, 0);
    snprintf(p, sizeof(p), ROOT "/system_data/priv/appmeta/%s", c->id);
    fails += rm_tree(p, 0);
    if (c->kind == CL_APPLEFT) {
      snprintf(p, sizeof(p), ROOT "/user/app/%s", c->id);
      if (app_dir_without_game(p)) fails += rm_tree(p, 0);
    }
    break;
  }
  case CL_HBTILE:
    fails = tile_remove(c->id, 0, 0);
    break;
  case CL_PATCH: {
    uninst_fn un = (uninst_fn)dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppUnInstallPat");
    if (un) log_add(C_DIM, "Удаление обновления %s службой Sony: 0x%x", c->id, un(c->id));
    if (dir_exists(c->path)) fails += rm_tree(c->path, 0);
    break;
  }
  case CL_ADDCONT: {
    uninst_ac_fn un =
        (uninst_ac_fn)dyn_sym("libSceAppInstUtil.sprx", "sceAppInstUtilAppUnInstallAddcont");
    DIR *d = un ? opendir(c->path) : 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
      if (e->d_name[0] == '.') continue;
      log_add(C_DIM, "Удаление дополнения %s/%s службой Sony: 0x%x", c->id, e->d_name,
              un(c->id, e->d_name));
    }
    if (d) closedir(d);
    if (dir_exists(c->path)) fails += rm_tree(c->path, 0);
    break;
  }
  }
  return fails;
}

/* sel: indices from the last scan (gen must match). -1 = default selection */
static int clean_run(const int *sel, int nsel, int gen, char *msg, size_t n) {
  int done = 0, bad = 0;
  long long freed = 0;
  char failed[120] = "";
  g_rm_logged = 0;
  if (gen != g_clean_gen) {
    snprintf(msg, n, "Список устарел — нажмите «Сканировать» ещё раз");
    return -1;
  }
  for (int k = 0; k < nsel; k++) {
    int i = sel[k];
    if (i < 0 || i >= g_nclean) continue;
    clean_t *c = &g_clean[i];
    long long before = c->size;
    int f = clean_one(c);
    long long after = c->kind == CL_PLLOG ? 0 : du_path(c->path, 0);
    freed += before > after ? before - after : 0;
    log_add(f ? C_WARN : C_OK, "Очистка: %s %s%s", clean_kind_name(c->kind), c->id,
            f ? " — удалено не всё" : "");
    if (f) {
      bad++;
      if (strlen(failed) < 80)
        snprintf(failed + strlen(failed), sizeof(failed) - strlen(failed), "%s%s", failed[0] ? ", " : "",
                 clean_kind_name(c->kind));
    } else {
      done++;
    }
  }
  g_clean_last_freed = freed;
  clean_scan(); /* indices change after deleting */
  char fb[32];
  fmt_bytes(fb, sizeof(fb), (uint64_t)freed);
  if (bad)
    snprintf(msg, n, "Очищено: %d, освобождено %s. Не всё удалось: %s (файлы заняты системой — подробности в журнале)",
             done, fb, failed);
  else
    snprintf(msg, n, "Очищено: %d, освобождено %s", done, fb);
  log_add(bad ? C_WARN : C_OK, "%s", msg);
  return bad ? 1 : 0;
}

/* on-screen UI: temp files + caches + big log (the default selection) */
static int clean_safe(char *msg, size_t n) {
  int sel[MAX_CLEAN], ns = 0;
  g_clean_last_freed = 0;
  clean_scan();
  for (int i = 0; i < g_nclean; i++)
    if (g_clean[i].def) sel[ns++] = i;
  if (!ns) {
    snprintf(msg, n, "Безопасного мусора нет — чистить нечего");
    return 0;
  }
  return clean_run(sel, ns, g_clean_gen, msg, n);
}
