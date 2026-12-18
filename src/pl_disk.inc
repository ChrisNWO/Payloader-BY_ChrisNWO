/* Payloader BY_ChrisNWO — disk space analyzer.
 *
 * Counts file lengths: an installed app.pkg reports far fewer blocks than it
 * holds (found on a real console; ps5-disk-space-analyzer counts lengths for
 * the same reason). Never follows symlinks and never leaves the device it
 * started on, so nothing is counted twice. What the folders do not explain
 * (system reserve, databases, update data) is shown as "System and other",
 * so the groups add up to the used space. Runs in a background thread; the result is kept until the next scan.
 * Groups: every game/app (with its patch and add-ons), captures, user data,
 * temporary files and caches, payloads, traces of deleted games.
 * Part of payloader.c. */

enum { DK_GAME, DK_APP, DK_CAPTURES, DK_USERS, DK_TEMP, DK_CACHE, DK_PAYLOADS, DK_ORPHAN, DK_FOLDER, DK_SYSTEM,
       DK_NKINDS };

typedef struct {
  int kind;
  char id[16];
  char name[80];
  char where[16];        /* "внутр.", "ext0", "ext1" */
  long long app, patch, addcont, total;
} disk_item_t;

#define MAX_DISK 400
static disk_item_t g_disk[MAX_DISK];
static int g_ndisk;
static long long g_disk_kind[DK_NKINDS];
static long g_disk_time; /* unix time of the last finished scan */
static int g_disk_ms;    /* how long it took */

static struct {
  int running;
  volatile int cancel;
  char cur[96];
  long files;
} g_dscan;

static const char *disk_kind_name(int k) {
  switch (k) {
  case DK_GAME: return "Игры";
  case DK_APP: return "Приложения и homebrew";
  case DK_CAPTURES: return "Снимки и видео";
  case DK_USERS: return "Данные пользователей";
  case DK_TEMP: return "Временные файлы";
  case DK_CACHE: return "Кэш";
  case DK_PAYLOADS: return "Нагрузки";
  case DK_ORPHAN: return "Следы удалённых игр";
  case DK_FOLDER: return "Другие папки";
  case DK_SYSTEM: return "Система и прочее";
  }
  return "?";
}

/* allocated bytes of a tree; same device only, no symlinks */
static long long du_blocks(const char *p, dev_t dev, int depth, long *files) {
  struct stat st;
  if (g_dscan.cancel || lstat(p, &st)) return 0;
  if (dev && st.st_dev != dev) return 0; /* another file system mounted here */
  if (S_ISLNK(st.st_mode)) return 0;
  if (!S_ISDIR(st.st_mode)) {
    (*files)++;
    return S_ISREG(st.st_mode) ? (long long)st.st_size : 0;
  }
  if (depth > 32) return 0;
  long long t = 0;
  DIR *d = opendir(p);
  struct dirent *e;
  if (!d) return 0;
  while ((e = readdir(d)) && !g_dscan.cancel) {
    char q[PATH_LEN];
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if ((size_t)snprintf(q, sizeof(q), "%s/%s", p, e->d_name) >= sizeof(q)) continue;
    t += du_blocks(q, st.st_dev, depth + 1, files);
  }
  closedir(d);
  return t;
}

static long long du_dir(const char *p, long *files) {
  struct stat st;
  if (lstat(p, &st) || !S_ISDIR(st.st_mode)) return 0;
  return du_blocks(p, 0, 0, files);
}

static void dscan_cur(const char *fmt, ...) {
  va_list ap;
  LOCK();
  va_start(ap, fmt);
  vsnprintf(g_dscan.cur, sizeof(g_dscan.cur), fmt, ap);
  va_end(ap);
  UNLOCK();
}

typedef struct {
  disk_item_t *it;
  int n;
} dres_t;

static disk_item_t *dres_add(dres_t *r, int kind, const char *id, const char *where) {
  for (int i = 0; i < r->n; i++)
    if (r->it[i].kind == kind && !strcmp(r->it[i].id, id) && !strcmp(r->it[i].where, where)) return &r->it[i];
  if (r->n >= MAX_DISK) return 0;
  disk_item_t *d = &r->it[r->n++];
  memset(d, 0, sizeof(*d));
  d->kind = kind;
  snprintf(d->id, sizeof(d->id), "%s", id);
  snprintf(d->where, sizeof(d->where), "%s", where);
  return d;
}

/* games/apps of one storage: <root>/user/app/<ID> (+ patch, addcont on the same root) */
static void dscan_apps(dres_t *r, const char *root, const char *where, long *files) {
  char dir[PATH_LEN];
  snprintf(dir, sizeof(dir), "%s/user/app", root);
  DIR *d = opendir(dir);
  struct dirent *e;
  if (!d) return;
  while ((e = readdir(d)) && !g_dscan.cancel) {
    if (!is_title_id(e->d_name) || !strncmp(e->d_name, "NPXS", 4)) continue;
    char p[PATH_LEN];
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    struct stat st;
    if (lstat(p, &st) || !S_ISDIR(st.st_mode)) continue;
    dscan_cur("%s · %s", where, e->d_name);
    long long app = du_blocks(p, 0, 0, files);
    snprintf(p, sizeof(p), "%s/user/patch/%s", root, e->d_name);
    long long patch = du_dir(p, files);
    snprintf(p, sizeof(p), "%s/user/addcont/%s", root, e->d_name);
    long long add = du_dir(p, files);
    disk_item_t *it = dres_add(r, is_game_id(e->d_name) ? DK_GAME : DK_APP, e->d_name, where);
    if (!it) break;
    it->app += app;
    it->patch += patch;
    it->addcont += add;
    it->total = it->app + it->patch + it->addcont;
  }
  closedir(d);
}

/* /user/playgo/{app,patch,addcont}/<content ID>: install data of a title */
static void dscan_playgo(dres_t *r, long *files) {
  static const char *kinds[] = {"app", "patch", "addcont"};
  for (int k = 0; k < 3 && !g_dscan.cancel; k++) {
    char dir[PATH_LEN];
    snprintf(dir, sizeof(dir), ROOT "/user/playgo/%s", kinds[k]);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) && !g_dscan.cancel) {
      char id[10];
      if (strlen(e->d_name) < 17 || e->d_name[6] != '-') continue;
      memcpy(id, e->d_name + 7, 9);
      id[9] = 0;
      if (!is_title_id(id)) continue;
      char p[PATH_LEN];
      snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
      long long sz = du_dir(p, files);
      disk_item_t *it = 0;
      for (int i = 0; i < r->n && !it; i++)
        if ((r->it[i].kind == DK_GAME || r->it[i].kind == DK_APP) && !strcmp(r->it[i].id, id)) it = &r->it[i];
      if (!it) it = dres_add(r, DK_ORPHAN, id, "внутр.");
      if (!it) break;
      it->app += sz;
      it->total += sz;
    }
    if (d) closedir(d);
  }
}

/* every entry of a folder except the ones listed in skip; one item each */
static void dscan_children(dres_t *r, const char *dir, const char *label_prefix, const char **skip, int kind,
                           long *files) {
  DIR *d = opendir(dir);
  struct dirent *e;
  long long loose = 0;
  while (d && (e = readdir(d)) && !g_dscan.cancel) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    int sk = 0;
    for (int i = 0; skip && skip[i]; i++)
      if (!strcmp(e->d_name, skip[i])) sk = 1;
    if (sk) continue;
    char p[PATH_LEN];
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    struct stat st;
    if (lstat(p, &st)) continue;
    if (S_ISREG(st.st_mode)) {
      loose += (long long)st.st_size;
      (*files)++;
      continue;
    }
    if (!S_ISDIR(st.st_mode)) continue;
    dscan_cur("%s/%s", label_prefix, e->d_name);
    long long sz = du_blocks(p, 0, 0, files);
    if (sz <= 0) continue;
    char id[16];
    snprintf(id, sizeof(id), "%08x", crc32_str(p));
    disk_item_t *it = dres_add(r, kind, id, "внутр.");
    if (!it) break;
    snprintf(it->name, sizeof(it->name), "%s/%s", label_prefix, e->d_name);
    utf8_cut(it->name, sizeof(it->name) - 1);
    it->total = it->app = sz;
  }
  if (d) closedir(d);
  if (loose > 0) {
    char id[16];
    snprintf(id, sizeof(id), "%08x", crc32_str(dir));
    disk_item_t *it = dres_add(r, kind, id, "внутр.");
    if (it) {
      snprintf(it->name, sizeof(it->name), "%s (файлы в папке)", label_prefix);
      it->total = it->app = loose;
    }
  }
}

static void dscan_run(dres_t *r) {
  long files = 0;
  /* games and apps: internal, then extended storage; their install data */
  dscan_apps(r, ROOT "", "внутр.", &files);
  dscan_apps(r, ROOT "/mnt/ext0", "ext0", &files);
  dscan_apps(r, ROOT "/mnt/ext1", "ext1", &files);
  dscan_cur("данные установки (playgo)");
  dscan_playgo(r, &files);
  /* folders with a known meaning */
  static const struct {
    int kind;
    const char *id, *path, *name;
  } fixed[] = {
      {DK_CAPTURES, "captures", ROOT "/user/av_contents", "Снимки экрана и видео"},
      {DK_USERS, "users", ROOT "/user/home", "Пользователи (сохранения и др.)"},
      {DK_TEMP, "temp", ROOT "/user/temp", "Временные файлы"},
      {DK_CACHE, "httpcache", ROOT "/system_data/httpcache", "Кэш браузера и магазина"},
      {DK_FOLDER, "appmeta", ROOT "/user/appmeta", "Метаданные и плитки приложений"},
      {DK_PAYLOADS, "payloader", BASE_DIR, "Payloader (нагрузки и каталог)"},
      {DK_PAYLOADS, "onionhen", ROOT "/data/OnionHEN", "OnionHEN"},
      {DK_PAYLOADS, "data_payloads", ROOT "/data/payloads", "/data/payloads"},
  };
  for (unsigned i = 0; i < sizeof(fixed) / sizeof(fixed[0]) && !g_dscan.cancel; i++) {
    dscan_cur("%s", fixed[i].name);
    long long sz = du_dir(fixed[i].path, &files);
    if (sz <= 0) continue;
    disk_item_t *it = dres_add(r, fixed[i].kind, fixed[i].id, "внутр.");
    if (!it) break;
    snprintf(it->name, sizeof(it->name), "%s", fixed[i].name);
    it->total = it->app = sz;
  }
  /* updates / add-ons of games that are not installed */
  {
    static const char *dirs[] = {ROOT "/user/patch", ROOT "/user/addcont"};
    for (int k = 0; k < 2 && !g_dscan.cancel; k++) {
      DIR *d = opendir(dirs[k]);
      struct dirent *e;
      while (d && (e = readdir(d))) {
        if (!is_game_id(e->d_name) || game_present(e->d_name) || app_running(e->d_name)) continue;
        char p[PATH_LEN];
        snprintf(p, sizeof(p), "%s/%s", dirs[k], e->d_name);
        long long sz = du_dir(p, &files);
        disk_item_t *it = dres_add(r, DK_ORPHAN, e->d_name, "внутр.");
        if (!it) break;
        it->total += sz;
        if (k == 0) it->patch += sz;
        else it->addcont += sz;
      }
      if (d) closedir(d);
    }
  }
  /* everything else in /data (homebrew, dumps, other payloads) and in /user */
  {
    static const char *skip_data[] = {"payloader", "OnionHEN", "payloads", 0};
    dscan_children(r, ROOT "/user/data", "/data", skip_data, DK_FOLDER, &files);
    static const char *skip_user[] = {"app",  "patch", "addcont", "playgo", "home", "av_contents",
                                      "temp", "data",  "appmeta", 0};
    dscan_children(r, ROOT "/user", "/user", skip_user, DK_FOLDER, &files);
  }
  /* the rest of the used space of the internal drive */
  {
    long long counted = 0;
    for (int i = 0; i < r->n; i++)
      if (!strcmp(r->it[i].where, "внутр.")) counted += r->it[i].total;
    long long used = 0;
#ifndef PREVIEW
    struct statfs st;
    if (!statfs(ROOT "/user", &st)) used = (long long)(st.f_blocks - st.f_bfree) * (long long)st.f_bsize;
#endif
    if (used > counted) {
      disk_item_t *it = dres_add(r, DK_SYSTEM, "system", "внутр.");
      if (it) {
        snprintf(it->name, sizeof(it->name), "Система и прочее (резерв, базы данных)");
        it->total = it->app = used - counted;
      }
    }
  }
  LOCK();
  g_dscan.files = files;
  UNLOCK();
}

static int disk_cmp(const void *a, const void *b) {
  long long x = ((const disk_item_t *)a)->total, y = ((const disk_item_t *)b)->total;
  return x < y ? 1 : x > y ? -1 : 0;
}

static void *disk_worker(void *arg) {
  (void)arg;
  dres_t r = {calloc(MAX_DISK, sizeof(disk_item_t)), 0};
  uint64_t t0 = now_ms();
  if (r.it) dscan_run(&r);
  LOCK();
  if (r.it && !g_dscan.cancel) {
    /* names (meta_title has a shared buffer: under the lock) */
    for (int i = 0; i < r.n; i++)
      if (!r.it[i].name[0]) meta_title(r.it[i].id, r.it[i].name, sizeof(r.it[i].name));
    qsort(r.it, (size_t)r.n, sizeof(disk_item_t), disk_cmp);
    memcpy(g_disk, r.it, sizeof(disk_item_t) * (size_t)r.n);
    g_ndisk = r.n;
    memset(g_disk_kind, 0, sizeof(g_disk_kind));
    for (int i = 0; i < r.n; i++) g_disk_kind[r.it[i].kind] += r.it[i].total;
    g_disk_time = (long)time(0);
    g_disk_ms = (int)(now_ms() - t0);
    long long all = 0;
    for (int k = 0; k < DK_NKINDS; k++) all += g_disk_kind[k];
    char fb[32];
    fmt_bytes(fb, sizeof(fb), (uint64_t)all);
    log_add(C_OK, "Анализ места: %d групп, %s, %ld файлов за %.1f с", r.n, fb, g_dscan.files, g_disk_ms / 1000.0);
  }
  g_dscan.running = 0;
  g_dscan.cur[0] = 0;
  UNLOCK();
  free(r.it);
  return 0;
}

/* called with g_lock held */
static int disk_scan_start(void) {
  if (g_dscan.running) return -1;
  g_dscan.running = 1;
  g_dscan.cancel = 0;
  g_dscan.files = 0;
  if (spawn_thread(disk_worker, 0, 512 << 10)) {
    g_dscan.running = 0;
    return -1;
  }
  return 0;
}
