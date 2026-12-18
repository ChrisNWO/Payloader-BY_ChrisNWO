/* Logic tests for Payloader BY_ChrisNWO (PC, PREVIEW build, run under ASan/UBSan). */
#define main preview_main
#include "payloader.c"
#undef main

static int fails;

/* fake elfldr on 127.0.0.1:9021: stores what the next connection sends */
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
static int start_fake_loader(pthread_t *t) {
  struct sockaddr_in a = {0};
  int one = 1, s = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  a.sin_family = AF_INET;
  a.sin_port = htons(9021);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 1)) return -1;
  static int ls;
  ls = s;
  g_nrecv = -1;
  pthread_create(t, 0, fake_loader, &ls);
  return s;
}
static int same_as_file(const char *path) {
  static char f[1 << 20];
  int fd = open(path, O_RDONLY);
  long n = fd < 0 ? -1 : read(fd, f, sizeof(f));
  if (fd >= 0) close(fd);
  return n == g_nrecv && !memcmp(f, g_recv, (size_t)n);
}
#define CHECK(c)                                                              \
  do {                                                                        \
    if (!(c)) {                                                               \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);            \
      fails++;                                                                \
    }                                                                         \
  } while (0)

int main(int argc, char **argv) {
  char v[64];
  (void)argc;
  /* full preview scenario first (creates the fake filesystem) */
  char *pargv[] = {argv[0], (char *)".", 0};
  preview_main(2, pargv);

  /* --- name matching / version parsing --- */
  CHECK(name_match("ftpsrv", "ftpsrv.elf"));
  CHECK(name_match("FTPSRV.ELF", "ftpsrv"));
  CHECK(name_match("onion_daemon.elf", "onion_daemon"));
  CHECK(!name_match("ftp", "ftpsrv.elf")); /* prefix shorter than 4 */
  CHECK(!name_match("", "x"));
  CHECK(parse_hen_ver("OnionHEN-v0.0.10.elf", v, sizeof(v)) && !strcmp(v, "0.0.10"));
  CHECK(parse_hen_ver("[info] OnionHEN v1.0.0-beta9 started", v, sizeof(v)) &&
        !strcmp(v, "1.0.0-beta9"));
  CHECK(!parse_hen_ver("OnionHEN.elf", v, sizeof(v)));
  CHECK(!parse_hen_ver("nothing here", v, sizeof(v)));

  /* --- JSON: good, unicode, malformed, nested --- */
  item_t it;
  memset(&it, 0, sizeof(it));
  CHECK(meta_parse(&it, "/d", "{\"title\":\"A\\u0436\\\"q\",\"port\":9020,\"x\":{\"y\":[1,{\"z\":\"}\"}]},"
                              "\"wait_port\":\"2121\",\"cover\":\"c.png\",\"ok\":true}") == 0);
  CHECK(!strcmp(it.title, "Aж\"q"));
  CHECK(it.port == 9020 && it.wait_port == 2121);
  CHECK(!strcmp(it.cover, "/d/c.png"));
  memset(&it, 0, sizeof(it));
  CHECK(meta_parse(&it, "/d", "{\"title\":\"unterminated") != 0);
  CHECK(meta_parse(&it, "/d", "{\"a\" 1}") != 0);
  CHECK(meta_parse(&it, "/d", "") != 0);
  CHECK(meta_parse(&it, "/d", "{\"desc\":\"\\u") != 0);
  { /* very long string is truncated, not overflowed */
    static char big[20000];
    strcpy(big, "{\"description\":\"");
    memset(big + strlen(big), 'x', 15000);
    strcat(big, "\"}");
    memset(&it, 0, sizeof(it));
    CHECK(meta_parse(&it, "/d", big) == 0 && strlen(it.desc) == sizeof(it.desc) - 1);
  }

  /* --- built-in OnionHEN knowledge --- */
  item_t *on = find_item(LIB_DIR "/OnionHEN-v0.0.10.elf");
  CHECK(on && on->port == PORT_ELFLDR && on->wait_port == PORT_ONION);
  CHECK(on && !strcmp(item_cat(on, 0), "Джейлбрейк"));
  CHECK(payload_port(LIB_DIR "/kstuff.elf", 0) == PORT_ELFLDR); /* default like pldmgr */
  port_str(v, sizeof(v), 0);
  CHECK(strstr(v, "9020") && strstr(v, "9021"));

  /* --- conflict check --- */
  char why[128];
  g_fake_nproc = 9; /* fake list contains onion_daemon.elf */
  CHECK(hen_conflict("/x/etaHEN-2.2b.bin", why, sizeof(why)));
  CHECK(!hen_conflict("/x/ftpsrv.elf", why, sizeof(why)));
  sys_refresh();
  CHECK(g_sys.hen_running); /* found by onion_daemon.elf */

  /* --- settings: every row, every direction --- */
  for (int r = 0; r < NSET; r++) {
    g_set_sel = r;
    if (r == S_BACKUP || r == S_RESTORE) continue;
    settings_input(BTN_RIGHT);
    settings_input(BTN_LEFT);
    settings_input(BTN_R2);
    settings_input(BTN_L2);
    settings_input(BTN_CROSS);
    g_menu.open = 0;
  }
  CHECK(cfg.port_elf == 0 || (cfg.port_elf >= 1 && cfg.port_elf <= 65535));
  for (int t = 0; t < NTHEMES * 2; t++) theme_apply(t % NTHEMES);
  theme_apply(0);

  /* --- editors: every field, every direction --- */
  cfg.active = 1;
  for (int k = 0; k < P()->n; k++) {
    ed_open(ED_CHAIN, k, P()->it[k].path, "t");
    for (int w = 0; w < 3; w++) {
      for (int s = 0; s < g_ed.n; s++) {
        g_ed.sel = s;
        ed_input(BTN_RIGHT);
        ed_input(BTN_LEFT);
        ed_input(BTN_R2);
        ed_input(BTN_L2);
        ed_input(BTN_CROSS);
        render();
      }
      g_ed.sel = 1;
      ed_input(BTN_RIGHT); /* cycle wait kind */
    }
    ed_input(BTN_CIRCLE);
  }
  for (int k = 0; k < g_nview; k++) {
    ed_open(ED_LIB, k, g_lib[g_view[k]].path, "t");
    for (int s = 0; s < g_ed.n; s++) {
      g_ed.sel = s;
      for (int i = 0; i < 20; i++) ed_input(BTN_RIGHT);
      ed_input(BTN_CROSS);
    }
    ed_input(BTN_CIRCLE);
  }

  /* --- profiles: create until full, rename, copy, delete --- */
  for (int i = 0; i < 10; i++) {
    g_menu.kind = M_PROF_PICK;
    g_menu.ctx = i % 3;
    menu_action(A_PROF_NAME0 + (i % NPROFNAMES));
  }
  CHECK(g_nprof <= MAX_PROFILES);
  for (int i = 0; i < 10 && g_nprof > 1; i++) {
    g_menu.kind = M_CONFIRM_PROF_DEL;
    g_menu.ctx = cfg.active;
    menu_action(A_YES);
  }
  CHECK(g_nprof >= 1 && cfg.active < g_nprof);
  for (int i = 0; i < MAX_CHAIN + 5; i++) auto_add(LIB_DIR "/ftpsrv.elf");
  CHECK(P()->n == MAX_CHAIN);

  /* --- launch from the on-screen UI path: bytes reach the loader --- */
  {
    pthread_t t;
    int ls = start_fake_loader(&t);
    CHECK(ls >= 0);
    cfg.skip_running = 0;
    CHECK(launch_path(LIB_DIR "/websrv.elf") == 0);
    pthread_join(t, 0);
    close(ls);
    CHECK(same_as_file(LIB_DIR "/websrv.elf"));
    CHECK(stat_count(LIB_DIR "/websrv.elf") >= 1);
    /* launch_path_ex(...,0): no statistics */
    int before = stat_count(LIB_DIR "/shsrv.elf");
    ls = start_fake_loader(&t);
    CHECK(launch_path_ex(LIB_DIR "/shsrv.elf", 0) == 0);
    pthread_join(t, 0);
    close(ls);
    CHECK(same_as_file(LIB_DIR "/shsrv.elf"));
    CHECK(stat_count(LIB_DIR "/shsrv.elf") == before);
    cfg.skip_running = 1;
  }
  CHECK(cfg.port_elf == PORT_ELFLDR || cfg.port_elf >= 0);

  /* --- Payloader stays resident: unloading needs a second confirmation --- */
  g_unload = 0;
  g_menu.kind = M_CONFIRM_EXIT;
  g_menu.ctx = 0;
  menu_action(A_UNLOAD);
  CHECK(g_menu.open && g_menu.kind == M_CONFIRM_UNLOAD && !g_unload);
  menu_action(A_NO);
  CHECK(!g_unload);
  g_menu.kind = M_CONFIRM_EXIT;
  menu_action(A_YES); /* "Свернуть": only closes the screen */
  CHECK(!g_unload && g_quit);
  g_quit = 0;
  g_menu.kind = M_CONFIRM_UNLOAD;
  menu_action(A_YES);
  CHECK(g_unload);
  g_unload = 0;
  g_quit = 0;

  /* --- a payload already running under its own file name --- */
  {
    char why[64];
    g_fake_nproc = 10;
    CHECK(running_check(LIB_DIR "/fps-monitor.elf", why, sizeof(why)) == 1);
    CHECK(running_check(LIB_DIR "/payload.elf", why, sizeof(why)) == 0);
    g_fake_nproc = 8;
    CHECK(running_check(LIB_DIR "/fps-monitor.elf", why, sizeof(why)) == 0);
  }

  /* --- tiles without a program: app.db scanned as bytes, appmeta dirs --- */
  {
    mkdirs(ROOT "/system_data/priv/mms");
    static const char db[] = "SQLite format 3\0\x01" "FPSM00001\x02IV0000-ABCD00001_00-X\0"
                             "NPXS40002\0PPSA01111\0LAPY20001\0xQQQQ12345\0ZZZZ0000\0";
    FILE *f = fopen(ROOT "/system_data/priv/mms/app.db", "wb");
    fwrite(db, 1, sizeof(db), f);
    for (int k = 0; k < 65532 - (int)sizeof(db); k++) fputc(1, f);
    fputs("WXYZ00042", f); /* crosses the 64 KB read boundary */
    fputc(0, f);
    fclose(f);
    mkdirs(ROOT "/user/app/LAPY20001/sce_sys");
    f = fopen(ROOT "/user/app/LAPY20001/sce_sys/param.json", "w");
    fputs("{}", f);
    fclose(f);
    mkdirs(ROOT "/user/appmeta/HBAP00001");
    mkdirs(ROOT "/user/appmeta/" APP_TITLE_ID);
  }
  clean_scan();
  {
    int fpsm = 0, abcd = 0, npxs = 0, lapy = 0, hbap = 0, ours = 0, glued = 0, ppsa_tile = 0;
    for (int i = 0; i < g_nclean; i++) {
      if (g_clean[i].kind != CL_HBTILE) continue;
      fpsm |= !strcmp(g_clean[i].id, "FPSM00001");
      abcd |= !strcmp(g_clean[i].id, "ABCD00001");
      npxs |= !strncmp(g_clean[i].id, "NPXS", 4);
      lapy |= !strcmp(g_clean[i].id, "LAPY20001");
      hbap |= !strcmp(g_clean[i].id, "HBAP00001");
      ours |= !strcmp(g_clean[i].id, APP_TITLE_ID);
      glued |= !strcmp(g_clean[i].id, "QQQQ12345");
      ppsa_tile |= !strncmp(g_clean[i].id, "PPSA", 4);
      CHECK(g_clean[i].def == 0); /* never preselected */
    }
    CHECK(fpsm && hbap);
    int wxyz = 0;
    for (int i = 0; i < g_nclean; i++) wxyz |= !strcmp(g_clean[i].id, "WXYZ00042");
    CHECK(wxyz);
    CHECK(!abcd && !npxs && !lapy && !ours && !glued && !ppsa_tile);
  }
  /* manual removal by id: validation (Sony service is absent on the PC) */
  {
    sb_t b = {0};
    api_do(&b, "a=tile_remove&id=NPXS40002");
    CHECK(b.p && strstr(b.p, "\"ok\":0") && strstr(b.p, "системное"));
    b.n = 0;
    api_do(&b, "a=tile_remove&id=ppsa02222");
    CHECK(strstr(b.p, "установленная игра") != 0);
    b.n = 0;
    api_do(&b, "a=tile_remove&id=FPSM0001");
    CHECK(strstr(b.p, "4 латинские") != 0);
    b.n = 0;
    api_do(&b, "a=tile_remove&id=" APP_TITLE_ID);
    CHECK(strstr(b.p, "Настройках") != 0);
    free(b.p);
  }

  /* browser cleanup was removed in build 11: Payloader never touches the
     system browser (cookies/cache/webkit), so the offline WebKit host that
     boots the jailbreak can never be damaged. Nothing to test here. */

  /* --- cleanup --- */
  clean_scan();
  int seen_orphan = 0, seen_present = 0, seen_running = 0, seen_sys = 0;
  for (int i = 0; i < g_nclean; i++) {
    if (!strcmp(g_clean[i].id, "PPSA01111")) seen_orphan = 1;
    if (!strcmp(g_clean[i].id, "PPSA02222")) seen_present = 1;
    if (!strcmp(g_clean[i].id, "PPSA04444")) seen_running = 1;
    if (!strcmp(g_clean[i].id, "NPXS40002")) seen_sys = 1;
  }
  CHECK(seen_orphan && !seen_present && !seen_running && !seen_sys);
  CHECK(!clean_allowed(ROOT "/user/app/"));
  CHECK(!clean_allowed(ROOT "/user/app/../system/x"));
  CHECK(!clean_allowed("/etc/passwd"));
  CHECK(clean_allowed(ROOT "/user/app/PPSA01111"));
  {
    char m[200];
    int all[MAX_CLEAN];
    for (int i = 0; i < g_nclean; i++) all[i] = i;
    CHECK(clean_run(all, g_nclean, g_clean_gen - 1, m, sizeof(m)) == -1); /* stale */
    /* game traces through the on-screen menu, then temp/cache through "safe" */
    open_clean_menu();
    CHECK(g_menu.open && g_menu.kind == M_CLEAN);
    menu_action(A_CLEAN_GAMES);
    CHECK(g_menu.open && g_menu.kind == M_CONFIRM_CLEAN_GAMES);
    menu_action(A_YES);
    CHECK(!dir_exists(ROOT "/user/patch/PPSA03333"));
    CHECK(clean_safe(m, sizeof(m)) == 0);
    (void)all;
    CHECK(!dir_exists(ROOT "/user/appmeta/PPSA01111"));
    CHECK(dir_exists(ROOT "/user/app/PPSA02222") && dir_exists(ROOT "/user/appmeta/PPSA04444"));
    CHECK(dir_exists(ROOT "/user/appmeta/NPXS40002"));
    CHECK(dir_exists(ROOT "/user/temp/share")); /* folder kept, contents gone */
  }

  /* --- chain run: nothing listens, so launches fail cleanly --- */
  cfg.on_fail_stop = 1;
  P()->n = 2;
  P()->it[0].delay_ms = 0;
  P()->it[1].delay_ms = 0;
  run_chain(0, 0, -1);
  CHECK(!g_quit);

  /* --- config round trip --- */
  int np = g_nprof, nst = g_nstat;
  cfg_save();
  stats_save();
  state_reset();
  cfg_load();
  stats_load();
  fprintf(stderr,"np %d->%d nst %d->%d\n",np,g_nprof,nst,g_nstat); CHECK(g_nprof == np && g_nstat == nst);

  /* --- import: duplicate, name clash, copy --- */
  scan_usb();
  for (int i = 0; i < g_nusb; i++) {
    import_request(&g_usb[i], 0);
    if (g_menu.open && g_menu.kind == M_IMPORT_NAME) menu_action(A_SAVE_COPY);
    else if (g_menu.open) menu_action(A_IMPORT_ANYWAY);
  }
  CHECK(file_exists(LIB_DIR "/ps5-versions.elf"));
  CHECK(file_exists(LIB_DIR "/ps5-versions.json")); /* companion copied */

  /* --- backup + restore --- */
  CHECK(backup_do(1) == 0);
  CHECK(file_exists(ROOT "/mnt/usb0/" BACKUP_DIR "/config.txt"));
  CHECK(file_exists(ROOT "/mnt/usb0/" BACKUP_DIR "/payloads/kstuff.elf"));
  unlink(LIB_DIR "/kstuff.elf");
  restore_do();
  CHECK(file_exists(LIB_DIR "/kstuff.elf"));

  /* --- every tab renders after all that --- */
  for (int t = 0; t < NTABS; t++) {
    g_tab = t;
    tab_entered();
    render();
    for (int i = 0; i < 40; i++) handle_input(BTN_DOWN);
    render();
  }
  if (fails) fprintf(stderr, "%d check(s) failed\n", fails);
  else fprintf(stderr, "ALL LOGIC TESTS PASSED\n");
  return fails != 0;
}
