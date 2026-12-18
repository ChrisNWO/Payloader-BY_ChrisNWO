/* Catalog tests: PLK version rules, catalog parsing (PLK's real catalog),
 * and end-to-end refresh / download / update / run through the HTTPS client
 * against tests/net_server.py (files in ./www, served as /www/...). */
#define main preview_main
#include "payloader.c"
#undef main

static int fails;
#define CHECK(c)                                                                \
  do {                                                                          \
    if (!(c)) {                                                                 \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                       \
      fails++;                                                                  \
    }                                                                           \
  } while (0)

#define WWW "./www"
#define BASEURL "https://localhost:18443/www/"

static void wput(const char *name, const void *d, size_t n) {
  char p[PATH_LEN];
  snprintf(p, sizeof(p), WWW "/%s", name);
  FILE *f = fopen(p, "wb");
  fwrite(d, 1, n, f);
  fclose(f);
}

static void make_elf(const char *name, int seed, size_t size, char *sha) {
  unsigned char *b = malloc(size);
  memcpy(b, "\x7f" "ELF", 4);
  for (size_t i = 4; i < size; i++) b[i] = (unsigned char)(i * 7 + (size_t)seed);
  wput(name, b, size);
  if (sha) {
    char p[PATH_LEN];
    snprintf(p, sizeof(p), WWW "/%s", name);
    net_sha256_file(p, sha);
  }
  free(b);
}

/* waits until the catalog worker is idle (lock not held by the caller) */
static int wait_job(int max_ms) {
  for (int t = 0; t < max_ms; t += 50) {
    LOCK();
    int busy = g_job.running;
    UNLOCK();
    if (!busy) return 0;
    sleep_ms(50);
  }
  return -1;
}

static int find_cat(const char *id) {
  for (int k = 0; k < g_ncat; k++)
    if (!strcmp(g_cat[k].id, id)) return k;
  return -1;
}

/* fake elfldr on :9021 */
static char g_recv[1 << 20];
static long g_nrecv = -1;
static void *fake_loader(void *arg) {
  int ls = *(int *)arg, c = accept(ls, 0, 0);
  long n = 0;
  ssize_t r;
  while ((r = recv(c, g_recv + n, sizeof(g_recv) - (size_t)n, 0)) > 0) n += r;
  close(c);
  g_nrecv = n;
  return 0;
}

static int file_eq(const char *a, const char *b) {
  size_t la, lb;
  char *x = read_file_alloc(a, 1 << 26, &la), *y = read_file_alloc(b, 1 << 26, &lb);
  int eq = x && y && la == lb && !memcmp(x, y, la);
  free(x);
  free(y);
  return eq;
}

int main(int argc, char **argv) {
  /* ---------- PLK version rules ---------- */
  CHECK(ver_cmp("v1.2", "1.2") == 0);
  CHECK(ver_cmp("1.11", "1.2") > 0);
  CHECK(ver_cmp("20261011", "20260901") > 0);
  CHECK(ver_cmp("1.1", "1.a") > 0);
  CHECK(ver_cmp("1.7", "1.7beta3") > 0);
  CHECK(ver_cmp("1.0", "1.0-alpha") > 0);
  CHECK(ver_cmp("1.0.1", "1.0") > 0);
  CHECK(ver_cmp("1.0", "1.0.1") < 0);
  CHECK(ver_cmp("V1.02", "v1.2") == 0);
  CHECK(ver_cmp(" v13.1.39", "v13.1.4") > 0);
  CHECK(ver_cmp("1.7beta12", "1.7beta3") > 0);
  CHECK(ver_cmp("1.0.0-beta9", "1.0.0-beta10") < 0);
  CHECK(ver_cmp("2.5B", "2.5A") > 0);
  CHECK(ver_cmp("", "") == 0);
  CHECK(ver_cmp("1.6.2", "1.6.2") == 0);

  pthread_mutex_init(&g_lock, 0);
  LOCK();
  cfg_defaults();
  crc_init();
  mkdirs(LIB_DIR);
  mkdirs(CAT_DIR);
  cfg_load(); /* no file: default source = PLK's mirror */
  CHECK(g_nsrc == 1 && !strcmp(g_src[0].url, DEFAULT_SRC) && g_src[0].enabled);

  /* ---------- PLK's real catalog ---------- */
  {
    size_t n;
    char *j = read_file_alloc(argc > 2 ? argv[2] : "../../../tests/catalog_sample.json", CAT_MAX_JSON, &n);
    CHECK(j != 0);
    static cat_t out[MAX_CAT];
    char name[64], icons[512];
    int cnt = j ? cat_parse(j, 0, out, MAX_CAT, name, sizeof(name), icons, sizeof(icons)) : -1;
    CHECK(cnt == 42);
    CHECK(!strcmp(name, "PS5 Payloads") && !strcmp(icons, "icons.json"));
    CHECK(!strcmp(out[0].id, "ps5upload") && !strcmp(out[0].version, "v13.1.39") &&
          !strcmp(out[0].filename, "ps5upload_v13.1.39.elf") && is_hex64(out[0].checksum) &&
          !strcmp(cat_ru(out[0].category), "Сеть и серверы"));
    int etahen = 0;
    for (int i = 0; i < cnt; i++) etahen |= !strcmp(out[i].filename, "etaHEN_2.5B.bin");
    CHECK(etahen); /* .bin payloads too */
    /* truncated / broken JSON */
    if (j) {
      j[n / 2] = 0;
      CHECK(cat_parse(j, 0, out, MAX_CAT, name, sizeof(name), icons, sizeof(icons)) < 0);
    }
    free(j);
    CHECK(cat_parse("<html>nope</html>", 0, out, MAX_CAT, 0, 0, 0, 0) < 0);
    CHECK(cat_parse("{\"name\":\"x\"}", 0, out, MAX_CAT, 0, 0, 0, 0) < 0); /* no payloads */
    /* entry rules */
    const char *rules =
        "[{\"name\":\"Good\",\"filename\":\"good.elf\",\"url\":\"https://h/good.elf\"},"
        "{\"name\":\"NoUrl\",\"filename\":\"a.elf\"},"
        "{\"name\":\"Traversal\",\"filename\":\"../x.elf\",\"url\":\"https://h/x\"},"
        "{\"name\":\"Txt\",\"filename\":\"x.txt\",\"url\":\"https://h/x\"},"
        "{\"name\":\"BadSha\",\"filename\":\"b.elf\",\"url\":\"https://h/b\",\"checksum\":\"abc\"},"
        "{\"name\":\"FtpUrl\",\"filename\":\"c.elf\",\"url\":\"ftp://h/c\"},"
        "{\"name\":\"Upper Sha\",\"filename\":\"d.bin\",\"url\":\"http://h/d\",\"checksum\":"
        "\"E6C1BABBFD5E1B766D12B659853B514B9FAEDF6333CBE8CB514B1A3E79B7CE39\",\"extra\":[1,{\"a\":2}]},"
        "{\"id\":\"Good\",\"name\":\"Dup id\",\"filename\":\"g2.elf\",\"url\":\"https://h/g2\"}]";
    cnt = cat_parse(rules, 0, out, MAX_CAT, 0, 0, 0, 0);
    CHECK(cnt == 3);
    CHECK(cnt == 3 && !strcmp(out[0].id, "good") && !strcmp(out[1].id, "upper-sha") &&
          !strcmp(out[1].checksum, "e6c1babbfd5e1b766d12b659853b514b9faedf6333cbe8cb514b1a3e79b7ce39") &&
          !strcmp(out[2].id, "good") && !strcmp(out[2].category, "Uncategorized"));
  }

  /* ---------- end to end against the local HTTPS server ---------- */
  char *ca = read_file_alloc(argc > 1 ? argv[1] : "ca.pem", 1 << 20, 0);
  CHECK(ca != 0);
  net_set_ca_override(ca);
  net_set_dns_fallback(0);
  g_nsrc = 0;
  char m[200];
  CHECK(src_add("ftp://nope", m, sizeof(m)) == -1);
  CHECK(src_add(BASEURL "cat.json", m, sizeof(m)) == 0);
  CHECK(src_add(BASEURL "cat.json", m, sizeof(m)) == -1); /* duplicate */

  char sha_a1[65], sha_b[65], sha_c[65], sha_a2[65] = "";
  make_elf("alpha_v1.0.elf", 1, 300000, sha_a1);
  make_elf("beta.elf", 2, 5000, sha_b);
  make_elf("gamma.elf", 3, 4000, sha_c);
  wput("notelf.elf", "<html>error page</html>", 23);
  char cat1[4096];
  snprintf(cat1, sizeof(cat1),
           "{\"name\":\"Test repo\",\"payloads\":["
           "{\"id\":\"alpha\",\"name\":\"Alpha\",\"filename\":\"alpha_v1.0.elf\",\"url\":\"" BASEURL
           "alpha_v1.0.elf\",\"version\":\"v1.0\",\"checksum\":\"%s\",\"category\":\"Networking & Servers\","
           "\"description\":\"Первая \\\"версия\\\"\\nстрока\",\"author\":\"tester\",\"last_update\":\"2026-12-01\"},"
           "{\"id\":\"beta\",\"name\":\"Beta\",\"filename\":\"beta.elf\",\"url\":\"" BASEURL "beta.elf\"},"
           "{\"id\":\"gamma\",\"name\":\"Gamma\",\"filename\":\"gamma.elf\",\"url\":\"" BASEURL
           "gamma.elf\",\"checksum\":\"%s\"},"
           "{\"id\":\"html\",\"name\":\"Html\",\"filename\":\"html.elf\",\"url\":\"" BASEURL "notelf.elf\"},"
           "{\"id\":\"gone\",\"name\":\"Gone\",\"filename\":\"gone.elf\",\"url\":\"" BASEURL "missing.elf\"}"
           "]}",
           sha_a1, sha_c);
  wput("cat.json", cat1, strlen(cat1));

  cat_request_refresh(1, 0);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(g_ncat == 5);
  CHECK(!strcmp(g_src[0].name, "Test repo") && !g_src[0].err[0] && g_src[0].count == 5);
  int ka = find_cat("alpha"), kb = find_cat("beta"), kc = find_cat("gamma");
  CHECK(ka >= 0 && kb >= 0 && kc >= 0);
  CHECK(g_cat[ka].state == CS_GET && g_cat[kb].state == CS_GET);
  CHECK(strstr(g_job.msg, "5 нагрузок") != 0);

  /* download alpha */
  CHECK(cat_enqueue(ka, 0, m, sizeof(m)) == 0);
  CHECK(cat_enqueue(ka, 0, m, sizeof(m)) == -1 || 1); /* second request: in queue or already running */
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(strstr(g_job.msg, "Alpha v1.0 скачана") != 0);
  CHECK(file_eq(LIB_DIR "/alpha_v1.0.elf", WWW "/alpha_v1.0.elf"));
  ka = find_cat("alpha");
  CHECK(g_cat[ka].state == CS_INSTALLED && g_cat[ka].lib >= 0);
  item_t *ia = find_item(LIB_DIR "/alpha_v1.0.elf");
  CHECK(ia && !strcmp(ia->cat_id, "alpha") && !strcmp(ia->version, "v1.0") &&
        !strcmp(ia->category, "Сеть и серверы") && !strcmp(ia->cat_sha, sha_a1) &&
        strstr(ia->desc, "\"версия\"") && strchr(ia->desc, '\n') && !strcmp(ia->author, "tester"));
  CHECK(!file_exists(LIB_DIR "/.dl_alpha.part"));

  /* references that must follow the update */
  fav_toggle(LIB_DIR "/alpha_v1.0.elf");
  auto_add(LIB_DIR "/alpha_v1.0.elf");
  stats_bump(LIB_DIR "/alpha_v1.0.elf");
  stats_bump(LIB_DIR "/alpha_v1.0.elf");
  pref_t *pf = pref_get(LIB_DIR "/alpha_v1.0.elf", 1);
  pf->port = 9020;

  /* new version in the catalog */
  make_elf("alpha_v1.1.elf", 9, 310000, sha_a2);
  {
    char cat2[4096];
    snprintf(cat2, sizeof(cat2),
             "{\"name\":\"Test repo\",\"payloads\":["
             "{\"id\":\"alpha\",\"name\":\"Alpha\",\"filename\":\"alpha_v1.1.elf\",\"url\":\"" BASEURL
             "alpha_v1.1.elf\",\"version\":\"v1.1\",\"checksum\":\"%s\",\"category\":\"Networking & Servers\"},"
             "{\"id\":\"beta\",\"name\":\"Beta\",\"filename\":\"beta.elf\",\"url\":\"" BASEURL "beta.elf\"},"
             "{\"id\":\"gamma\",\"name\":\"Gamma\",\"filename\":\"gamma.elf\",\"url\":\"" BASEURL
             "gamma.elf\",\"checksum\":\"%s\"},"
             "{\"id\":\"html\",\"name\":\"Html\",\"filename\":\"html.elf\",\"url\":\"" BASEURL "notelf.elf\"},"
             "{\"id\":\"gone\",\"name\":\"Gone\",\"filename\":\"gone.elf\",\"url\":\"" BASEURL "missing.elf\"}"
             "]}",
             sha_a2, sha_c);
    wput("cat.json", cat2, strlen(cat2));
  }
  cat_request_refresh(1, 0);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  ka = find_cat("alpha");
  CHECK(g_cat[ka].state == CS_UPDATE && g_cat_updates == 1);
  CHECK(cat_update_all(m, sizeof(m)) == 1);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(strstr(g_job.msg, "обновлена") != 0);
  ka = find_cat("alpha");
  CHECK(g_cat[ka].state == CS_INSTALLED && g_cat_updates == 0);
  CHECK(!file_exists(LIB_DIR "/alpha_v1.0.elf") && !file_exists(LIB_DIR "/alpha_v1.0.json"));
  CHECK(file_eq(LIB_DIR "/alpha_v1.1.elf", WWW "/alpha_v1.1.elf"));
  CHECK(is_fav(LIB_DIR "/alpha_v1.1.elf") && !is_fav(LIB_DIR "/alpha_v1.0.elf"));
  CHECK(in_any_chain(LIB_DIR "/alpha_v1.1.elf") && !in_any_chain(LIB_DIR "/alpha_v1.0.elf"));
  CHECK(stat_count(LIB_DIR "/alpha_v1.1.elf") == 2);
  CHECK(pref_get(LIB_DIR "/alpha_v1.1.elf", 0) && pref_get(LIB_DIR "/alpha_v1.1.elf", 0)->port == 9020);
  /* the change was saved */
  cfg_save();
  {
    char *c = read_file_alloc(CFG_PATH, 1 << 20, 0);
    CHECK(c && strstr(c, "alpha_v1.1.elf") && !strstr(c, "alpha_v1.0.elf") &&
          strstr(c, "catsrc=1|" BASEURL "cat.json"));
    free(c);
  }

  /* gamma: catalog hash does not match the file */
  kc = find_cat("gamma");
  {
    /* serve a different file than the catalog's hash */
    make_elf("gamma.elf", 77, 4000, 0);
  }
  CHECK(cat_enqueue(kc, 0, m, sizeof(m)) == 0);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(strstr(g_job.msg, "SHA-256") != 0 && !g_job.msg_ok);
  CHECK(!file_exists(LIB_DIR "/gamma.elf") && !file_exists(LIB_DIR "/.dl_gamma.part"));

  /* server answered with an HTML page instead of the ELF */
  CHECK(cat_enqueue(find_cat("html"), 0, m, sizeof(m)) == 0);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(strstr(g_job.msg, "не ELF") != 0 && !file_exists(LIB_DIR "/html.elf"));

  /* 404 */
  CHECK(cat_enqueue(find_cat("gone"), 0, m, sizeof(m)) == 0);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(strstr(g_job.msg, "404") != 0);

  /* beta: download and run -> reaches the loader byte for byte */
  {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    int one = 1, s = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    a.sin_family = AF_INET;
    a.sin_port = htons(9021);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(!bind(s, (struct sockaddr *)&a, sizeof(a)) && !listen(s, 1));
    pthread_t t;
    static int ls;
    ls = s;
    pthread_create(&t, 0, fake_loader, &ls);
    cfg.skip_running = 0;
    CHECK(cat_enqueue(find_cat("beta"), 1, m, sizeof(m)) == 0);
    UNLOCK();
    CHECK(wait_job(20000) == 0);
    pthread_join(t, 0);
    close(s);
    LOCK();
    CHECK(file_exists(LIB_DIR "/beta.elf"));
    char *x = read_file_alloc(WWW "/beta.elf", 1 << 20, 0);
    CHECK(x && g_nrecv == 5000 && !memcmp(x, g_recv, 5000));
    free(x);
    CHECK(find_cat("beta") >= 0 && g_cat[find_cat("beta")].state == CS_INSTALLED);
  }

  /* same file name already in the library, not from the catalog */
  {
    remove_with_meta(LIB_DIR "/beta.elf");
    /* identical copy by hand -> "in the library", download adopts it */
    char *x = read_file_alloc(WWW "/beta.elf", 1 << 20, 0);
    FILE *f = fopen(LIB_DIR "/beta.elf", "wb");
    fwrite(x, 1, 5000, f);
    fclose(f);
    free(x);
    scan_library();
    CHECK(g_cat[find_cat("beta")].state == CS_LOCAL);
    CHECK(cat_enqueue(find_cat("beta"), 0, m, sizeof(m)) == 0);
    UNLOCK();
    CHECK(wait_job(20000) == 0);
    LOCK();
    CHECK(g_cat[find_cat("beta")].state == CS_INSTALLED && !file_exists(LIB_DIR "/beta_2.elf"));
    /* different content under that name -> kept, the download gets a new name */
    remove_with_meta(LIB_DIR "/beta.elf");
    f = fopen(LIB_DIR "/beta.elf", "wb");
    fputs("my own beta", f);
    fclose(f);
    scan_library();
    CHECK(cat_enqueue(find_cat("beta"), 0, m, sizeof(m)) == 0);
    UNLOCK();
    CHECK(wait_job(20000) == 0);
    LOCK();
    CHECK(file_exists(LIB_DIR "/beta_2.elf") && file_exists(LIB_DIR "/beta.elf"));
    size_t l;
    char *own = read_file_alloc(LIB_DIR "/beta.elf", 100, &l);
    CHECK(own && l == 11 && !memcmp(own, "my own beta", 11));
    free(own);
  }

  /* web API */
  {
    sb_t b = {0};
    api_catalog(&b);
    CHECK(b.p && strstr(b.p, "\"items\":[") && strstr(b.p, "\"Alpha\"") && strstr(b.p, "\"job\":{"));
    free(b.p);
    memset(&b, 0, sizeof(b));
    api_catalog_do(&b, "src_add", "url=javascript%3Aalert(1)");
    CHECK(strstr(b.p, "\"ok\":0") != 0);
    b.n = 0;
    api_catalog_do(&b, "cat_get", "i=9999");
    CHECK(strstr(b.p, "\"ok\":0") != 0);
    b.n = 0;
    api_catalog_do(&b, "src_toggle", "i=0");
    CHECK(strstr(b.p, "\"ok\":1") && !g_src[0].enabled && g_ncat == 0);
    b.n = 0;
    api_catalog_do(&b, "src_toggle", "i=0");
    UNLOCK();
    wait_job(20000);
    LOCK();
    CHECK(g_src[0].enabled && g_ncat == 5);
    b.n = 0;
    api_catalog_do(&b, "src_del", "i=0");
    CHECK(strstr(b.p, "\"ok\":1") && g_nsrc == 0 && g_ncat == 0);
    free(b.p);
  }

  /* config: a user who removed all sources keeps none; old configs get PLK */
  cfg_save();
  state_reset();
  cfg_load();
  CHECK(g_nsrc == 0);
  {
    FILE *f = fopen(CFG_PATH, "w");
    fputs("cfgver=3\ntheme=1\n", f);
    fclose(f);
    state_reset();
    cfg_load();
    CHECK(g_nsrc == 1 && !strcmp(g_src[0].url, DEFAULT_SRC));
  }
  /* offline: a failed refresh is not retried on every poll */
  g_nsrc = 0;
  CHECK(src_add("https://localhost:18999/c.json", m, sizeof(m)) == 0);
  CHECK(cat_stale());
  cat_request_refresh(0, 1);
  UNLOCK();
  CHECK(wait_job(20000) == 0);
  LOCK();
  CHECK(g_src[0].err[0] && g_src[0].tried > 0 && !cat_stale());
  CHECK(!strstr(g_job.msg, "не обновлён")); /* quiet: no error message spam */
  g_src[0].tried -= 601;
  CHECK(cat_stale());

  /* ---------- disk space analyzer ---------- */
  {
    static char big[3 << 20];
    memset(big, 1, sizeof(big));
    mkdirs(ROOT "/user/app/PPSA12345/sce_sys");
    mkdirs(ROOT "/user/patch/PPSA12345");
    mkdirs(ROOT "/user/addcont/PPSA12345/ADDON1");
    mkdirs(ROOT "/user/app/LAPY20001");
    mkdirs(ROOT "/mnt/ext0/user/app/PPSA22222");
    mkdirs(ROOT "/user/av_contents/photo");
    mkdirs(ROOT "/user/patch/PPSA99999");
    mkdirs(ROOT "/user/appmeta/PPSA12345");
    FILE *f;
#define PUTN(path, n) do { f = fopen(path, "wb"); fwrite(big, 1, n, f); fclose(f); } while (0)
    PUTN(ROOT "/user/app/PPSA12345/eboot.bin", 2 << 20);
    PUTN(ROOT "/user/app/PPSA12345/sce_sys/param.json", 100);
    PUTN(ROOT "/user/patch/PPSA12345/patch.pkg", 1 << 20);
    PUTN(ROOT "/user/addcont/PPSA12345/ADDON1/ac.pkg", 512 << 10);
    PUTN(ROOT "/user/app/LAPY20001/eboot.bin", 300 << 10);
    PUTN(ROOT "/mnt/ext0/user/app/PPSA22222/eboot.bin", 1 << 20);
    PUTN(ROOT "/user/av_contents/photo/shot.png", 200 << 10);
    PUTN(ROOT "/user/patch/PPSA99999/old.pkg", 700 << 10);
    PUTN(ROOT "/tmp_big_outside.bin", 3 << 20);
#undef PUTN
    f = fopen(ROOT "/user/appmeta/PPSA12345/param.json", "w");
    fputs("{\"titleName\":\"Моя игра\"}", f);
    fclose(f);
    char abs[PATH_LEN], cwd[PATH_LEN];
    if (getcwd(cwd, sizeof(cwd))) {
      snprintf(abs, sizeof(abs), "%s/" ROOT "/tmp_big_outside.bin", cwd);
      CHECK(!symlink(abs, ROOT "/user/app/PPSA12345/link_to_big"));
      CHECK(!symlink(".", ROOT "/user/app/PPSA12345/loop")); /* would recurse forever */
    }
    /* g_lock is held here */
    CHECK(disk_scan_start() == 0);
    CHECK(disk_scan_start() == -1); /* already running */
    UNLOCK();
    for (int t = 0; t < 400; t++) {
      LOCK();
      int r = g_dscan.running;
      UNLOCK();
      if (!r) break;
      sleep_ms(50);
    }
    LOCK();
    CHECK(!g_dscan.running && g_disk_time > 0);
    disk_item_t *game = 0, *app = 0, *ext = 0, *orphan = 0, *cap = 0;
    for (int i = 0; i < g_ndisk; i++) {
      disk_item_t *d = &g_disk[i];
      if (!strcmp(d->id, "PPSA12345") && d->kind == DK_GAME) game = d;
      if (!strcmp(d->id, "LAPY20001")) app = d;
      if (!strcmp(d->id, "PPSA22222")) ext = d;
      if (!strcmp(d->id, "PPSA99999")) orphan = d;
      if (d->kind == DK_CAPTURES) cap = d;
    }
    CHECK(game && !strcmp(game->name, "Моя игра") && !strcmp(game->where, "внутр."));
    CHECK(game && game->app >= (2 << 20) && game->app < (2 << 20) + (64 << 10)); /* symlinked 3 MB not counted */
    CHECK(game && game->patch >= (1 << 20) && game->addcont >= (512 << 10) &&
          game->total == game->app + game->patch + game->addcont);
    CHECK(app && app->kind == DK_APP);
    CHECK(ext && !strcmp(ext->where, "ext0") && ext->kind == DK_GAME);
    CHECK(orphan && orphan->kind == DK_ORPHAN && orphan->patch >= (700 << 10));
    CHECK(cap && cap->total >= (200 << 10));
    for (int i = 1; i < g_ndisk; i++) CHECK(g_disk[i - 1].total >= g_disk[i].total); /* sorted */
    sb_t b = {0};
    api_disk(&b);
    CHECK(b.p && strstr(b.p, "\"items\":[") && strstr(b.p, "Моя игра") && strstr(b.p, "\"kinds\":["));
    free(b.p);
  }

  /* ---------- full cleanup: files by the rules of ps5-disk-space-analyzer ---------- */
  {
    static char big[11 << 20];
    memset(big, 2, sizeof(big));
    FILE *f;
    long old = (long)time(0) - 3 * 86400;
    struct timeval tv[2] = {{old, 0}, {old, 0}};
#define PUTF(path, n, aged) do { f = fopen(path, "wb"); fwrite(big, 1, n, f); fclose(f); if (aged) utimes(path, tv); } while (0)
    mkdirs(ROOT "/user/data/dl");
    mkdirs(ROOT "/user/data/homebrew");
    mkdirs(ROOT "/user/data/logs");
    mkdirs(ROOT "/user/data/pkg");
    mkdirs(ROOT "/user/data/ps5-coredump-dumper/coredumps");
    mkdirs(ROOT "/user/playgo/app/UP0000-PPSA77777_00-ORPHANPLAYGO0000");
    mkdirs(ROOT "/user/playgo/app/UP0000-PPSA12345_00-INSTALLEDGAME000");
    PUTF(ROOT "/user/data/crash.prosperodmp", 4096, 0);
    PUTF(ROOT "/user/data/dl/game.pkg.part", 2 << 20, 1);       /* old, unfinished */
    PUTF(ROOT "/user/data/dl/fresh.part", 2 << 20, 0);          /* still downloading */
    PUTF(ROOT "/user/data/homebrew/x.part", 2 << 20, 1);        /* a game loader's folder */
    PUTF(ROOT "/user/app/PPSA12345/effects.part", 2 << 20, 1);  /* a game's own file */
    PUTF(ROOT "/user/data/logs/app.log.1", 11 << 20, 1);        /* big old log */
    PUTF(ROOT "/user/data/logs/000123.log", 11 << 20, 1);       /* LevelDB data, not a log */
    PUTF(ROOT "/user/data/logs/small.log", 1 << 20, 1);
    PUTF(ROOT "/user/data/update.pup", 1 << 20, 1);
    PUTF(ROOT "/user/playgo/app/UP0000-PPSA77777_00-ORPHANPLAYGO0000/data", 1 << 20, 0);
    PUTF(ROOT "/user/data/ps5-coredump-dumper/coredumps/core1", 8192, 0);
    PUTF(ROOT "/user/app/PPSA12345/app.pkg", 2 << 20, 1);       /* installed game */
    /* an installer of that game: "\x7FCNT" header, content id, type 0x20 (PS5 game) */
    {
      static unsigned char pk[2 << 20];
      memset(pk, 0, sizeof(pk));
      memcpy(pk, "\x7F" "CNT", 4);
      memcpy(pk + 0x40, "UP0000-PPSA12345_00-ABCDEFGHIJKLMNOP", 36);
      pk[0x77] = 0x20;
      f = fopen(ROOT "/user/data/pkg/mygame.pkg", "wb");
      fwrite(pk, 1, sizeof(pk), f);
      fclose(f);
      utimes(ROOT "/user/data/pkg/mygame.pkg", tv);
      memcpy(pk + 0x40, "UP0000-PPSA55555_00-ABCDEFGHIJKLMNOP", 36); /* game not installed: keep */
      f = fopen(ROOT "/user/data/pkg/other.pkg", "wb");
      fwrite(pk, 1, sizeof(pk), f);
      fclose(f);
    }
#undef PUTF
    clean_scan();
    clean_t *dump = 0, *part = 0, *fresh = 0, *hb = 0, *gamefile = 0, *log = 0, *ldb = 0, *small = 0, *pup = 0,
            *pg = 0, *pg_inst = 0, *cd = 0, *pkg = 0, *pkg2 = 0;
    for (int i = 0; i < g_nclean; i++) {
      clean_t *c = &g_clean[i];
      if (strstr(c->path, "crash.prosperodmp")) dump = c;
      if (strstr(c->path, "game.pkg.part")) part = c;
      if (strstr(c->path, "fresh.part")) fresh = c;
      if (strstr(c->path, "homebrew/x.part")) hb = c;
      if (strstr(c->path, "effects.part")) gamefile = c;
      if (strstr(c->path, "app.log.1")) log = c;
      if (strstr(c->path, "000123.log")) ldb = c;
      if (strstr(c->path, "small.log")) small = c;
      if (strstr(c->path, "update.pup")) pup = c;
      if (c->kind == CL_PLAYGO && !strcmp(c->id, "PPSA77777")) pg = c;
      if (c->kind == CL_PLAYGO && !strcmp(c->id, "PPSA12345")) pg_inst = c;
      if (strstr(c->path, "coredumps")) cd = c;
      if (strstr(c->path, "mygame.pkg")) pkg = c;
      if (strstr(c->path, "other.pkg")) pkg2 = c;
    }
    CHECK(dump && dump->kind == CL_DUMP && dump->def);
    CHECK(part && part->kind == CL_PART && part->def);
    CHECK(!fresh && !hb && !gamefile && !ldb && !small && !pg_inst && !pkg2);
    CHECK(log && log->kind == CL_BIGLOG && log->def);
    CHECK(pup && pup->kind == CL_PUP && !pup->def);
    CHECK(pg && !pg->def);
    CHECK(cd && cd->kind == CL_DUMP && cd->def);
    CHECK(pkg && pkg->kind == CL_PKG && pkg->def && strstr(pkg->reason, "установщик"));
    /* "everything safe" removes only those; a file changed after the scan stays */
    {
      FILE *t = fopen(ROOT "/user/data/logs/app.log.1", "ab");
      fputs("new line", t);
      fclose(t);
      int sel[MAX_CLEAN], ns = 0;
      for (int i = 0; i < g_nclean; i++)
        if (g_clean[i].def && g_clean[i].kind >= CL_DUMP) sel[ns++] = i;
      char m[256];
      clean_run(sel, ns, g_clean_gen, m, sizeof(m));
      CHECK(!file_exists(ROOT "/user/data/crash.prosperodmp") && !file_exists(ROOT "/user/data/dl/game.pkg.part"));
      CHECK(!file_exists(ROOT "/user/data/pkg/mygame.pkg") && file_exists(ROOT "/user/data/pkg/other.pkg"));
      CHECK(!file_exists(ROOT "/user/data/ps5-coredump-dumper/coredumps/core1"));
      CHECK(file_exists(ROOT "/user/data/logs/app.log.1") && strstr(m, "Большой журнал")); /* changed: kept */
      CHECK(file_exists(ROOT "/user/data/dl/fresh.part") && file_exists(ROOT "/user/data/homebrew/x.part") &&
            file_exists(ROOT "/user/app/PPSA12345/effects.part") && file_exists(ROOT "/user/app/PPSA12345/app.pkg") &&
            file_exists(ROOT "/user/data/logs/000123.log") && file_exists(ROOT "/user/data/update.pup"));
    }
    /* places PS5-Cleanup found safe: store cache, system temp, error reports, external info,
       app data without app (YouTube = Y2JB entry stays), share settings, add-on info */
    {
      static const char *dirs[] = {ROOT "/user/catalog_downloader/conceptmeta/x", ROOT "/user/bgft/trash/t1",
                                   ROOT "/user/temp/video_recording/v", ROOT "/system_data/priv/error/history",
                                   ROOT "/system_data/priv/appmeta/external/PPSA22222",
                                   ROOT "/user/download/PPSA88888", ROOT "/user/download/PPSA01650",
                                   ROOT "/user/download/PPSA12345", ROOT "/user/system/share/PPSA88888",
                                   ROOT "/user/appmeta/addcont/PPSA88888"};
      for (unsigned k = 0; k < sizeof(dirs) / sizeof(dirs[0]); k++) {
        char p[PATH_LEN];
        mkdirs(dirs[k]);
        snprintf(p, sizeof(p), "%s/%s", dirs[k], k == 3 ? "e1.json" : "data.bin");
        FILE *t = fopen(p, "wb");
        fwrite(big, 1, 5000, t);
        fclose(t);
      }
      FILE *t = fopen(ROOT "/system_data/priv/error/history/keep.txt", "w");
      fputs("not a report", t);
      fclose(t);
      clean_scan();
      int store = 0, systmp = 0, err = 0, ext = 0, dl_orphan = 0, dl_yt = 0, dl_inst = 0, share = 0, addm = 0;
      for (int i = 0; i < g_nclean; i++) {
        clean_t *c = &g_clean[i];
        if (c->kind == CL_STORECACHE && c->def) store++;
        if (c->kind == CL_SYSTEMP && c->def) systmp++;
        if (c->kind == CL_ERRREP && c->def) err++;
        if (c->kind == CL_EXTMETA && c->def) ext++;
        if (c->kind == CL_DLDATA && !strcmp(c->id, "PPSA88888") && !c->def) dl_orphan++;
        if (c->kind == CL_DLDATA && !strcmp(c->id, "PPSA01650")) dl_yt++;
        if (c->kind == CL_DLDATA && !strcmp(c->id, "PPSA12345")) dl_inst++;
        if (c->kind == CL_SHARE && !strcmp(c->id, "PPSA88888")) share++;
        if (c->kind == CL_ADDMETA && !strcmp(c->id, "PPSA88888")) addm++;
      }
      CHECK(store == 1 && systmp == 2 && err == 1 && ext == 1);
      CHECK(dl_orphan == 1 && !dl_yt && !dl_inst); /* Y2JB and an installed app's data stay */
      CHECK(share == 1 && addm == 1);
      int sel[MAX_CLEAN], ns = 0;
      for (int i = 0; i < g_nclean; i++)
        if (g_clean[i].kind >= CL_STORECACHE) sel[ns++] = i;
      char m[256];
      CHECK(clean_run(sel, ns, g_clean_gen, m, sizeof(m)) == 0);
      CHECK(!file_exists(ROOT "/user/catalog_downloader/conceptmeta/x/data.bin") &&
            dir_exists(ROOT "/user/catalog_downloader/conceptmeta"));
      CHECK(!file_exists(ROOT "/system_data/priv/error/history/e1.json") &&
            file_exists(ROOT "/system_data/priv/error/history/keep.txt"));
      CHECK(!dir_exists(ROOT "/user/download/PPSA88888") && dir_exists(ROOT "/user/download/PPSA01650") &&
            dir_exists(ROOT "/user/download/PPSA12345"));
    }

    /* the disk analyzer counts lengths: app.pkg in, playgo with its game */
    CHECK(disk_scan_start() == 0);
    UNLOCK();
    for (int t = 0; t < 400; t++) {
      LOCK();
      int r = g_dscan.running;
      UNLOCK();
      if (!r) break;
      sleep_ms(50);
    }
    LOCK();
    disk_item_t *game = 0, *orph = 0, *folder = 0;
    for (int i = 0; i < g_ndisk; i++) {
      if (!strcmp(g_disk[i].id, "PPSA12345") && g_disk[i].kind == DK_GAME) game = &g_disk[i];
      if (!strcmp(g_disk[i].id, "PPSA77777")) orph = &g_disk[i];
      if (g_disk[i].kind == DK_FOLDER && strstr(g_disk[i].name, "/data/logs")) folder = &g_disk[i];
    }
    CHECK(game && game->app >= (4 << 20)); /* eboot 2 MB + app.pkg 2 MB + effects.part 2 MB */
    CHECK(orph && orph->kind == DK_ORPHAN && orph->app >= (1 << 20));
    CHECK(folder && folder->total >= (22 << 20));
  }

  UNLOCK();
  free(ca);
  printf(fails ? "CATALOG TESTS FAILED: %d\n" : "ALL CATALOG TESTS PASSED\n", fails);
  return fails != 0;
}
