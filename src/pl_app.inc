/* Payloader BY_ChrisNWO — chain runner, editor, input, main.
 * Part of payloader.c. */

/* ===================================================================== */
/* Input                                                                 */
/* ===================================================================== */
static int g_pad = -1;
static uint32_t g_prev;
static uint64_t g_hold_t;

#ifdef PREVIEW
static uint32_t g_fake_btn;
#endif

/* returns newly pressed buttons, with auto-repeat for the d-pad */
static uint32_t pad_poll(void) {
  uint32_t btn = 0, press;
#ifndef PREVIEW
  uint8_t pad[0x200];
  if (g_pad >= 0) {
    memset(pad, 0, sizeof(pad));
    if (scePadReadState(g_pad, pad) == 0) btn = *(uint32_t *)pad;
  }
#else
  btn = g_fake_btn;
#endif
  press = btn & ~g_prev;
  uint32_t dirs = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
  if (btn & dirs) {
    uint64_t t = now_ms();
    if (press & dirs) g_hold_t = t + 350;
    else if (t >= g_hold_t) {
      press |= btn & dirs;
      g_hold_t = t + 70;
    }
  }
  g_prev = btn;
  return press;
}

static int move_sel(int sel, int n, uint32_t press) {
  if (n <= 0) return 0;
  if (press & BTN_DOWN) sel++;
  if (press & BTN_UP) sel--;
  if (press & BTN_R2) sel += PAGE_ROWS;
  if (press & BTN_L2) sel -= PAGE_ROWS;
  if (sel < 0) sel = (press & BTN_UP) && !(press & BTN_L2) ? n - 1 : 0;
  if (sel >= n) sel = (press & BTN_DOWN) && !(press & BTN_R2) ? 0 : n - 1;
  return sel;
}

/* ===================================================================== */
/* Menus and actions                                                     */
/* ===================================================================== */
enum {
  M_LIB = 1, M_USB, M_AUTO, M_PROC, M_CONFIRM_DEL, M_CONFIRM_KILL, M_CONFIRM_EXIT,
  M_PROFILES, M_PROF_PICK, M_CONFIRM_PROF_DEL, M_IMPORT_DUP, M_IMPORT_NAME,
  M_BACKUP, M_RESTORE, M_RUNNING, M_CLEAN, M_CONFIRM_CLEAN_GAMES, M_CONFIRM_CLEAN_TILES, M_CONFIRM_UNLOAD, M_CAT, M_DISK
};
enum {
  A_LAUNCH = 1, A_FAV, A_AUTO_ADD, A_DELETE, A_COPY, A_MOVE, A_UP, A_DOWN,
  A_REMOVE, A_TEST, A_KILL, A_YES, A_NO, A_FROM, A_PROPS, A_COND,
  A_PROF_NEW, A_PROF_RENAME, A_PROF_COPY, A_PROF_DEL, A_PROF_AUTO, A_PROF_SWITCH,
  A_IMPORT_ANYWAY, A_REPLACE, A_SAVE_COPY, A_BACKUP_CFG, A_BACKUP_ALL,
  A_LAUNCH_FORCE, A_UNLOAD, A_CLEAN_SAFE, A_CLEAN_SCAN, A_CLEAN_GAMES, A_CLEAN_TILES, A_CAT_GET, A_CAT_GETRUN, A_CAT_RUN, A_CAT_CANCEL, A_DISK_SCAN,
  A_PROF_NAME0 = 100, /* + index into g_profile_names */
  A_PROF_GO0 = 200    /* + profile index */
};

static _Atomic int g_quit; /* also set by the web UI thread */
int http_start(void); /* pl_http.inc: 0 ok, -2 another Payloader runs */
void http_stop(void);
int http_poke(const char *path);
static void open_clean_menu(void);
static void open_disk_menu(void);
#ifdef WITH_INSTALLER
static void install_if_needed(int force);
#endif
static int g_auto_dirty; /* delay edited with the d-pad, saved when idle */

/* pending things that wait for a confirmation */
static char g_pend[PATH_LEN];
static int g_pend_mv;

static void refresh_all(void) {
  scan_library();
  build_view();
  scan_usb();
  for (int t = 0; t < NTABS; t++)
    if (t != TAB_SET) g_sel[t] = 0;
}

static void after_launch(int ok) {
  if (ok == 0 && cfg.exit_after_launch) g_quit = 1;
}

static void fav_toggle(const char *path) {
  int i = list_find(g_fav, g_nfav, path);
  if (i >= 0) {
    list_remove(g_fav, &g_nfav, i);
    set_status(C_DIM, "Убрано из избранного: %s", base_name(path));
  } else if (g_nfav < MAX_LIST) {
    snprintf(g_fav[g_nfav++], PATH_LEN, "%s", path);
    set_status(C_GOLD, "В избранном: %s", base_name(path));
  }
  cfg_save();
  build_view();
}

static void auto_add(const char *path) {
  profile_t *pr = P();
  item_t *it = find_item(path);
  if (pr->n >= MAX_CHAIN) {
    set_status(C_ERR, "В профиле уже %d шагов — это максимум", MAX_CHAIN);
    return;
  }
  chain_t *c = &pr->it[pr->n];
  chain_init(c, path);
  c->delay_ms = pr->n ? cfg.seq_delay_ms : 0;
  /* name.json may already say how to tell that the payload is up */
  if (it && it->wait_port) {
    c->wait_kind = W_PORT;
    c->wait_port = it->wait_port;
  } else if (it && it->wait_proc[0]) {
    c->wait_kind = W_PROC;
    snprintf(c->proc, sizeof(c->proc), "%s", it->wait_proc);
  }
  if (it && it->wait_timeout > 0) c->timeout_s = clampi(it->wait_timeout, 1, 120);
  pr->n++;
  cfg_save();
  set_status(C_GOLD, "Добавлено в «%s» (#%d): %s", pr->name, pr->n, base_name(path));
  log_add(C_GOLD, "Профиль «%s»: добавлен %s", pr->name, base_name(path));
}

static void profile_switch(int d) {
  if (g_nprof < 2) return;
  cfg.active = (cfg.active + d + g_nprof) % g_nprof;
  g_sel[TAB_AUTO] = 0;
  cfg_save();
  set_status(C_GOLD, "Профиль автозагрузки: %s (%d шагов)", P()->name, P()->n);
}

/* unique profile name based on a preset */
static void profile_name_unique(char *out, size_t n, const char *base, int except) {
  for (int k = 1; k < 50; k++) {
    int clash = 0;
    if (k == 1) snprintf(out, n, "%s", base);
    else snprintf(out, n, "%s %d", base, k);
    for (int p = 0; p < g_nprof; p++)
      if (p != except && !strcmp(g_prof[p].name, out)) clash = 1;
    if (!clash) return;
  }
}

/* ===================================================================== */
/* Chain runner                                                          */
/* ===================================================================== */
static int chain_cond_met(const chain_t *c) {
  if (c->wait_kind == W_PROC) return proc_running(c->proc[0] ? c->proc : c->path) != 0;
  if (c->wait_kind == W_PORT) return port_open(c->wait_port);
  return 0;
}

/* chain progress, shared with the web UI */
static struct {
  volatile int running, abort, skip;
  char prof[48];
  char msg[200];
  int frac;
  int launched, skipped, failed;
  char result[200];
} g_chain;

static int is_ui_thread(void) {
  return g_ui_active && pthread_equal(pthread_self(), g_ui_thread);
}

/* one step of a waiting loop. Called with g_lock held; releases it while
 * waiting so the web UI stays responsive. */
static uint32_t chain_frame(const char *msg, int frac) {
  uint32_t pr = 0;
  snprintf(g_chain.msg, sizeof(g_chain.msg), "%s", msg);
  g_chain.frac = frac;
  if (is_ui_thread()) {
    render();
    draw_chain_bar(msg, frac);
    UNLOCK();
    flip();
    LOCK();
    pr = pad_poll();
  } else {
    UNLOCK();
    sleep_ms(60);
    LOCK();
  }
  if (g_chain.abort) pr |= BTN_CIRCLE;
  if (g_chain.skip) {
    g_chain.skip = 0;
    pr |= BTN_CROSS;
  }
  return pr;
}

/* Runs the active profile. countdown_s>0 shows the start-up countdown
 * (← → switch profile there). only>=0 runs just that step. */
static void run_chain_inner(int countdown_s, int start, int only);
static void run_chain(int countdown_s, int start, int only) {
  if (g_chain.running) {
    set_status(C_WARN, "Цепочка уже выполняется");
    return;
  }
  g_chain.running = 1;
  g_chain.abort = g_chain.skip = 0;
  g_chain.launched = g_chain.skipped = g_chain.failed = 0;
  g_chain.result[0] = g_chain.msg[0] = 0;
  g_chain.frac = -1;
  run_chain_inner(countdown_s, start, only);
  snprintf(g_chain.result, sizeof(g_chain.result), "%s", g_status);
  g_chain.running = 0;
}

static void run_chain_inner(int countdown_s, int start, int only) {
  char buf[200];
  int prof_before = cfg.active;

  if (countdown_s > 0 && !is_ui_thread()) {
    /* headless (started in the background): plain wait, web UI can abort */
    uint64_t t0 = now_ms();
    while ((int)(now_ms() - t0) < countdown_s * 1000) {
      int left = countdown_s * 1000 - (int)(now_ms() - t0);
      snprintf(buf, sizeof(buf), "Автозагрузка «%s» через %d с", P()->name, (left + 999) / 1000);
      if (chain_frame(buf, -1) & BTN_CIRCLE) {
        log_add(C_WARN, "Автозагрузка отменена");
        set_status(C_WARN, "Автозагрузка отменена");
        return;
      }
    }
    countdown_s = 0;
  }
  if (countdown_s > 0) {
    uint64_t t0 = now_ms();
    for (;;) {
      int left = countdown_s * 1000 - (int)(now_ms() - t0);
      if (left <= 0) break;
      render();
      draw_countdown(left);
      UNLOCK();
      flip();
      LOCK();
      uint32_t pr = pad_poll();
      if (g_chain.abort) pr |= BTN_CIRCLE;
      if (pr & BTN_CIRCLE) {
        log_add(C_WARN, "Автозагрузка отменена кнопкой ○");
        set_status(C_WARN, "Автозагрузка отменена");
        if (cfg.active != prof_before) cfg_save();
        return;
      }
      if (pr & BTN_CROSS) break;
      if (pr & (BTN_LEFT | BTN_L2)) cfg.active = (cfg.active + g_nprof - 1) % g_nprof;
      if (pr & (BTN_RIGHT | BTN_R2)) cfg.active = (cfg.active + 1) % g_nprof;
    }
    if (cfg.active != prof_before) cfg_save();
  }

  profile_t *prof = P();
  int end = only >= 0 ? only + 1 : prof->n;
  if (only >= 0) start = only;
  if (start >= end) {
    set_status(C_WARN, "Профиль «%s» пуст — запускать нечего", prof->name);
    return;
  }
  int total = end - start, launched = 0, skipped = 0, failed = 0;
  snprintf(g_chain.prof, sizeof(g_chain.prof), "%s", prof->name);
  log_add(C_GOLD, "Профиль «%s»: запуск %d шаг(ов)", prof->name, total);

  for (int i = start; i < end; i++) {
    chain_t *c = &prof->it[i];
    const char *name = base_name(c->path);
    uint64_t ts = now_ms();

    while ((int)(now_ms() - ts) < c->delay_ms) {
      int el = (int)(now_ms() - ts);
      snprintf(buf, sizeof(buf), "[%d/%d] %s — пауза %d.%d с   (✕ — сразу, ○ — прервать)",
               i + 1, prof->n, name, (c->delay_ms - el) / 1000, (c->delay_ms - el) % 1000 / 100);
      uint32_t pr = chain_frame(buf, el * 1000 / (c->delay_ms ? c->delay_ms : 1));
      if (pr & BTN_CIRCLE) goto aborted;
      if (pr & BTN_CROSS) break;
    }
    if (!file_exists(c->path)) {
      log_add(C_ERR, "Шаг %d: нет файла %s", i + 1, c->path);
      failed++;
      if (cfg.on_fail_stop) goto stopped;
      continue;
    }
    {
      char why[96];
      if (hen_conflict(c->path, why, sizeof(why))) {
        log_add(C_ERR, "Шаг %d: %s не запущена — %s", i + 1, name, why);
        failed++;
        if (cfg.on_fail_stop) goto stopped;
        continue;
      }
    }
    if (cfg.skip_running && c->skip && c->wait_kind && chain_cond_met(c)) {
      log_add(C_DIM, "Шаг %d: %s уже запущена — пропуск", i + 1, name);
      skipped++;
      continue;
    }
    {
      char ps[32];
      port_str(ps, sizeof(ps), payload_port(c->path, 0));
      snprintf(buf, sizeof(buf), "[%d/%d] Запуск %s → 127.0.0.1:%s ...", i + 1, prof->n, name, ps);
    }
    chain_frame(buf, -1);
    if (launch_path(c->path)) {
      failed++;
      if (cfg.on_fail_stop) goto stopped;
      continue;
    }
    launched++;
    g_chain.launched = launched;
    if (!c->wait_kind) continue;

    /* wait until the payload is really up */
    uint64_t tw = now_ms(), tcheck = 0;
    int met = 0, tmo = c->timeout_s * 1000;
    char what[64];
    if (c->wait_kind == W_PROC) snprintf(what, sizeof(what), "процесс %s", c->proc[0] ? c->proc : name);
    else snprintf(what, sizeof(what), "порт %d", c->wait_port);
    for (;;) {
      int el = (int)(now_ms() - tw);
      if (now_ms() - tcheck >= 300) {
        tcheck = now_ms();
        if ((met = chain_cond_met(c))) break;
      }
      if (el >= tmo) break;
      snprintf(buf, sizeof(buf), "[%d/%d] %s — жду %s: %d.%d / %d с   (✕ — не ждать, ○ — прервать)",
               i + 1, prof->n, name, what, el / 1000, el % 1000 / 100, c->timeout_s);
      uint32_t pr = chain_frame(buf, el * 1000 / tmo);
      if (pr & BTN_CIRCLE) goto aborted;
      if (pr & BTN_CROSS) {
        met = -1;
        break;
      }
    }
    if (met > 0) {
      log_add(C_OK, "Шаг %d: %s готова (%s, %.1f с)", i + 1, name, what,
              (double)(now_ms() - tw) / 1000.0);
    } else if (met < 0) {
      log_add(C_WARN, "Шаг %d: ожидание %s пропущено кнопкой ✕", i + 1, what);
    } else {
      log_add(C_WARN, "Шаг %d: %s не появился за %d с", i + 1, what, c->timeout_s);
      failed++;
      if (cfg.on_fail_stop) goto stopped;
    }
  }
  g_chain.launched = launched;
  g_chain.skipped = skipped;
  g_chain.failed = failed;
  {
    uint32_t col = failed ? C_WARN : C_OK;
    log_add(col, "«%s» завершён: запущено %d, пропущено %d, ошибок %d", prof->name, launched,
            skipped, failed);
    set_status(col, "«%s»: запущено %d, уже работали %d, ошибок %d", prof->name, launched,
               skipped, failed);
    notify("%s: запущено %d, пропущено %d, ошибок %d", prof->name, launched, skipped, failed);
    after_launch(failed ? -1 : 0);
  }
  return;
aborted:
  log_add(C_WARN, "Цепочка «%s» прервана кнопкой ○", prof->name);
  set_status(C_WARN, "Цепочка прервана");
  return;
stopped:
  log_add(C_ERR, "Цепочка «%s» остановлена после ошибки (Настройки → «Если условие не выполнено»)",
          prof->name);
  set_status(C_ERR, "Цепочка остановлена после ошибки");
  notify("%s: цепочка остановлена после ошибки", prof->name);
}

/* ===================================================================== */
/* Property editor                                                       */
/* ===================================================================== */
enum { ED_CHAIN = 1, ED_LIB };
enum { E_DELAY = 1, E_WAIT, E_PROC, E_PORT, E_TIMEOUT, E_SKIP, E_LPORT, E_CAT };
static char g_ed_path[PATH_LEN];

static chain_t *ed_chain(void) {
  return g_ed.kind == ED_CHAIN && g_ed.ctx < P()->n ? &P()->it[g_ed.ctx] : 0;
}

static void ed_build(void) {
  chain_t *c = ed_chain();
  g_ed.n = 0;
  if (g_ed.kind == ED_CHAIN && c) {
    g_ed.ids[g_ed.n++] = E_DELAY;
    g_ed.ids[g_ed.n++] = E_WAIT;
    if (c->wait_kind == W_PROC) g_ed.ids[g_ed.n++] = E_PROC;
    if (c->wait_kind == W_PORT) g_ed.ids[g_ed.n++] = E_PORT;
    if (c->wait_kind) {
      g_ed.ids[g_ed.n++] = E_TIMEOUT;
      g_ed.ids[g_ed.n++] = E_SKIP;
    }
    g_ed.ids[g_ed.n++] = E_LPORT;
  } else {
    g_ed.ids[g_ed.n++] = E_LPORT;
    g_ed.ids[g_ed.n++] = E_CAT;
  }
  if (g_ed.sel >= g_ed.n) g_ed.sel = g_ed.n - 1;
}

static void ed_open(int kind, int ctx, const char *path, const char *title) {
  memset(&g_ed, 0, sizeof(g_ed));
  g_ed.open = 1;
  g_ed.kind = kind;
  g_ed.ctx = ctx;
  snprintf(g_ed_path, sizeof(g_ed_path), "%s", path);
  snprintf(g_ed.title, sizeof(g_ed.title), "%s", title);
  if (kind == ED_CHAIN) scan_procs();
  ed_build();
}

static const char *ed_label(int id) {
  switch (id) {
  case E_DELAY: return "Пауза перед запуском";
  case E_WAIT: return "После запуска ждать";
  case E_PROC: return "Процесс";
  case E_PORT: return "Порт";
  case E_TIMEOUT: return "Таймаут ожидания";
  case E_SKIP: return "Пропуск, если уже запущена";
  case E_LPORT: return "Куда отправить (загрузчик)";
  case E_CAT: return "Категория";
  }
  return "";
}

static const char *ed_help(int id) {
  switch (id) {
  case E_DELAY: return "← → ±0.25 с, L2/R2 ±1 с. Фиксированная пауза перед шагом.";
  case E_WAIT: return "Следующий шаг начнётся, когда появится процесс или откроется порт.";
  case E_PROC: return "← → — выбрать из запущенных сейчас процессов (запустите нагрузку один раз).";
  case E_PORT: return "← → ±1, L2/R2 ±100, ✕ — типовые: 2121 FTP, 1337, 8080, 9090, 9020, 9021.";
  case E_TIMEOUT: return "Сколько ждать условия. Дальше — по настройке «Если условие не выполнено».";
  case E_SKIP: return "Если условие уже выполнено до запуска, шаг не запускается повторно.";
  case E_LPORT: return "Свой порт: ✕ — по умолчанию / 9020 OnionHEN / 9021 elfldr / 9022 / 9090.";
  case E_CAT: return "← → — выбрать категорию. «Авто» — из .json или по имени файла.";
  }
  return "";
}

static void ed_value(int id, char *v, size_t n) {
  chain_t *c = ed_chain();
  pref_t *p;
  switch (id) {
  case E_DELAY: snprintf(v, n, "%d.%02d с", c->delay_ms / 1000, c->delay_ms % 1000 / 10); break;
  case E_WAIT:
    snprintf(v, n, "%s", c->wait_kind == W_PROC ? "Процесс" : c->wait_kind == W_PORT ? "Порт"
                                                                                       : "Ничего (только пауза)");
    break;
  case E_PROC: {
    const char *nm = c->proc[0] ? c->proc : base_name(c->path);
    int run = proc_running(nm);
    snprintf(v, n, "%s%s%s", c->proc[0] ? "" : "по имени: ", nm, run ? "  ✓ работает" : "");
    break;
  }
  case E_PORT: snprintf(v, n, "%d%s", c->wait_port, port_open(c->wait_port) ? "  ✓ открыт" : ""); break;
  case E_TIMEOUT: snprintf(v, n, "%d с", c->timeout_s); break;
  case E_SKIP: snprintf(v, n, "%s", c->skip ? "Да" : "Нет, запускать всегда"); break;
  case E_LPORT: {
    int src, port = payload_port(g_ed_path, &src);
    char ps[32];
    port_str(ps, sizeof(ps), port);
    snprintf(v, n, "%s (%s)", ps, port_src_name(src));
    break;
  }
  case E_CAT: {
    item_t *it = find_item(g_ed_path);
    int src = 0;
    p = pref_get(g_ed_path, 0);
    const char *cat = it ? item_cat(it, &src) : (p && p->cat[0] ? p->cat : "Прочее");
    snprintf(v, n, "%s%s", cat, src == 2 ? "" : src == 1 ? " (из .json)" : " (авто)");
    break;
  }
  }
}

static void ed_adjust(int id, int d, int big, int cross) {
  chain_t *c = ed_chain();
  pref_t *p;
  switch (id) {
  case E_DELAY: c->delay_ms = clampi(c->delay_ms + d * (big ? 1000 : 250), 0, 60000); break;
  case E_WAIT:
    c->wait_kind = (c->wait_kind + (d < 0 ? 2 : 1)) % 3;
    if (c->wait_kind == W_PORT && !c->wait_port) c->wait_port = 2121;
    ed_build();
    break;
  case E_PROC: {
    /* candidates: by file name, json name, then running non-system processes */
    static char cand[MAX_PROCS + 2][32];
    int nc = 0, cur = 0;
    item_t *it = find_item(c->path);
    cand[nc++][0] = 0;
    if (it && it->wait_proc[0]) snprintf(cand[nc++], 32, "%s", it->wait_proc);
    scan_procs();
    for (int i = 0; i < g_nproc; i++) {
      int dup = 0;
      if (proc_is_critical(g_proc[i].name) || !strncasecmp(g_proc[i].name, "Sce", 3)) continue;
      for (int k = 1; k < nc; k++)
        if (!strcmp(cand[k], g_proc[i].name)) dup = 1;
      if (!dup) snprintf(cand[nc++], 32, "%s", g_proc[i].name);
    }
    for (int k = 0; k < nc; k++)
      if (!strcmp(cand[k], c->proc)) cur = k;
    cur = (cur + (d < 0 ? nc - 1 : 1)) % nc;
    snprintf(c->proc, sizeof(c->proc), "%s", cand[cur]);
    break;
  }
  case E_PORT:
    if (cross) {
      static const int pre[] = {2121, 1337, 8080, 9090, 9020, 9021};
      int k = 0;
      for (int i = 0; i < 6; i++)
        if (pre[i] == c->wait_port) k = i + 1;
      c->wait_port = pre[k % 6];
    } else {
      c->wait_port = clampi(c->wait_port + d * (big ? 100 : 1), 1, 65535);
    }
    break;
  case E_TIMEOUT: c->timeout_s = clampi(c->timeout_s + d * (big ? 10 : 1), 1, 120); break;
  case E_SKIP: c->skip = !c->skip; break;
  case E_LPORT:
    if (!(p = pref_get(g_ed_path, 1))) break;
    if (cross) {
      static const int pre[] = {0, PORT_ONION, PORT_ELFLDR, 9022, 9090};
      int k = 0;
      for (int i = 0; i < 5; i++)
        if (pre[i] == p->port) k = i + 1;
      p->port = pre[k % 5];
    } else {
      int base = p->port ? p->port : payload_port(g_ed_path, 0);
      if (!base) base = PORT_ONION;
      p->port = clampi(base + d * (big ? 100 : 1), 1, 65535);
    }
    break;
  case E_CAT: {
    const char *list[NSTDCATS + MAX_CATS + 1];
    int nl = 0, cur = 0;
    if (!(p = pref_get(g_ed_path, 1))) break;
    list[nl++] = "";
    for (int i = 0; i < NSTDCATS; i++) list[nl++] = g_std_cats[i];
    for (int i = 0; i < g_ncats; i++) {
      int known = 0;
      for (int k = 0; k < nl; k++)
        if (!strcmp(list[k], g_cats[i])) known = 1;
      if (!known) list[nl++] = g_cats[i];
    }
    for (int k = 0; k < nl; k++)
      if (!strcmp(list[k], p->cat)) cur = k;
    cur = (cur + (d < 0 ? nl - 1 : 1)) % nl;
    snprintf(p->cat, sizeof(p->cat), "%s", list[cur]);
    build_cats();
    build_view();
    break;
  }
  }
}

static void draw_editor(void) {
  char v[128];
  if (!g_ed.open) return;
  dim_screen();
  int w = 1240, h = 210 + g_ed.n * 70, x = (SCR_W - w) / 2, y = (SCR_H - h) / 2;
  fill_rect(x, y, w, h, C_PANEL);
  frame_rect(x, y, w, h, 3, C_GOLD);
  frame_rect(x + 8, y + 8, w - 16, h - 16, 1, C_GOLD_DK);
  text_center(SCR_W / 2, y + 28, 1, C_GOLD_HI, g_ed.title);
  gold_rule(x + 40, y + 76, w - 80);
  for (int i = 0; i < g_ed.n; i++) {
    int iy = y + 96 + i * 70, s = i == g_ed.sel;
    if (s) {
      fill_rect(x + 40, iy, w - 80, 58, C_SEL);
      frame_rect(x + 40, iy, w - 80, 58, 2, C_GOLD);
    }
    text(x + 64, iy + 12, 1, s ? C_GOLD_HI : C_TEXT, ed_label(g_ed.ids[i]), 0);
    ed_value(g_ed.ids[i], v, sizeof(v));
    char vv[160];
    snprintf(vv, sizeof(vv), "‹  %s  ›", v);
    text_right(x + w - 64, iy + 12, s ? C_GOLD : C_DIM, vv);
  }
  text_center(SCR_W / 2, y + h - 96, 1, C_DIM, ed_help(g_ed.ids[g_ed.sel]));
  text_center(SCR_W / 2, y + h - 52, 1, C_FAINT, "↑ ↓ выбор   ← → изменить   ○ готово");
}

static void ed_input(uint32_t press) {
  if (press & BTN_DOWN) g_ed.sel = (g_ed.sel + 1) % g_ed.n;
  if (press & BTN_UP) g_ed.sel = (g_ed.sel + g_ed.n - 1) % g_ed.n;
  int id = g_ed.ids[g_ed.sel];
  if (press & (BTN_LEFT | BTN_RIGHT)) ed_adjust(id, (press & BTN_RIGHT) ? 1 : -1, 0, 0);
  if (press & (BTN_L2 | BTN_R2)) ed_adjust(id, (press & BTN_R2) ? 1 : -1, 1, 0);
  if (press & BTN_CROSS) ed_adjust(id, 1, 0, 1);
  if (press & (BTN_CIRCLE | BTN_TRIANGLE)) {
    g_ed.open = 0;
    cfg_save();
    set_status(C_GOLD, "Сохранено: %s", base_name(g_ed_path));
  }
}

/* ===================================================================== */
/* Launch / import entry points                                          */
/* ===================================================================== */
static void lib_launch(const char *path) {
  char why[96];
  if (hen_conflict(path, why, sizeof(why))) {
    snprintf(g_pend, sizeof(g_pend), "%s", path);
    menu_open(M_RUNNING, 0, "Конфликт OnionHEN и etaHEN");
    snprintf(g_menu.sub, sizeof(g_menu.sub), "%s", why);
    menu_add(A_NO, "Не запускать");
    menu_add(A_LAUNCH_FORCE, "Всё равно запустить");
    return;
  }
  if (cfg.skip_running && running_check(path, why, sizeof(why))) {
    char t[160];
    snprintf(g_pend, sizeof(g_pend), "%s", path);
    snprintf(t, sizeof(t), "%s уже запущена", base_name(path));
    menu_open(M_RUNNING, 0, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Признак: %s", why);
    menu_add(A_NO, "Не запускать");
    menu_add(A_LAUNCH_FORCE, "Запустить ещё раз");
    return;
  }
  after_launch(launch_path(path));
}

static void import_now(const char *src, const char *dst_name, int mv) {
  render();
  draw_chain_bar("Копирование и проверка целостности (CRC32)...", -1);
  flip();
  import_payload(src, dst_name, mv);
  scan_library();
  build_view();
  scan_usb();
  if (g_sel[TAB_USB] >= g_nusb) g_sel[TAB_USB] = g_nusb ? g_nusb - 1 : 0;
}

/* checks duplicates by CRC and name clashes before importing */
static void import_request(item_t *it, int mv) {
  char dst[PATH_LEN], t[160];
  snprintf(g_pend, sizeof(g_pend), "%s", it->path);
  g_pend_mv = mv;
  item_crc(it, 0);
  int d = it->has_crc ? lib_find_crc(it->crc, it->size, -1) : -1;
  if (d >= 0) {
    snprintf(t, sizeof(t), "Такая нагрузка уже есть: %s", g_lib[d].name);
    menu_open(M_IMPORT_DUP, 0, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Совпадают CRC32 %08x и размер — это тот же файл", it->crc);
    menu_add(A_NO, "Не импортировать");
    menu_add(A_IMPORT_ANYWAY, "Импортировать всё равно");
    log_add(C_WARN, "Импорт %s: дубликат %s (CRC %08x)", it->name, g_lib[d].name, it->crc);
    return;
  }
  snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, it->name);
  if (file_exists(dst)) {
    snprintf(t, sizeof(t), "%s уже есть во внутренней памяти", it->name);
    menu_open(M_IMPORT_NAME, 0, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Содержимое отличается (другая версия)");
    menu_add(A_NO, "Отмена");
    menu_add(A_REPLACE, "Заменить");
    menu_add(A_SAVE_COPY, "Сохранить рядом под новым именем");
    return;
  }
  import_now(it->path, it->name, mv);
}

static void open_profiles_menu(void) {
  char t[96];
  snprintf(t, sizeof(t), "Профили автозагрузки (активный: %s)", P()->name);
  menu_open(M_PROFILES, 0, t);
  for (int p = 0; p < g_nprof && g_menu.n < 6; p++) {
    char l[80];
    snprintf(l, sizeof(l), "%s %s (%d)", p == cfg.active ? "▸" : " ", g_prof[p].name, g_prof[p].n);
    menu_add(A_PROF_GO0 + p, l);
  }
  if (g_nprof < MAX_PROFILES) menu_add(A_PROF_NEW, "Новый профиль");
  menu_add(A_PROF_RENAME, "Переименовать активный");
  if (g_nprof < MAX_PROFILES) menu_add(A_PROF_COPY, "Копия активного");
  if (g_nprof > 1) menu_add(A_PROF_DEL, "Удалить активный");
  menu_add(A_PROF_AUTO, cfg.autoload_enabled ? "Автозагрузка при старте: выключить"
                                             : "Автозагрузка при старте: включить");
  menu_add(A_NO, "Закрыть");
}

static void open_name_picker(int mode) {
  menu_open(M_PROF_PICK, mode, mode == 0 ? "Название нового профиля"
                               : mode == 1 ? "Новое название профиля"
                                           : "Название копии");
  for (int i = 0; i < NPROFNAMES; i++) menu_add(A_PROF_NAME0 + i, g_profile_names[i]);
  menu_add(A_NO, "Отмена");
}

static void menu_action(int id) {
  int ctx = g_menu.ctx, kind = g_menu.kind;
  g_menu.open = 0;
  item_t *it = 0;
  if (kind == M_LIB && ctx < g_nview) it = &g_lib[g_view[ctx]];
  if (kind == M_USB && ctx < g_nusb) it = &g_usb[ctx];
  profile_t *pr = P();

  if (id >= A_PROF_GO0 && id < A_PROF_GO0 + MAX_PROFILES) {
    cfg.active = id - A_PROF_GO0;
    g_sel[TAB_AUTO] = 0;
    cfg_save();
    set_status(C_GOLD, "Активный профиль: %s", P()->name);
    return;
  }
  if (id >= A_PROF_NAME0 && id < A_PROF_NAME0 + NPROFNAMES) {
    char nm[48];
    const char *base = g_profile_names[id - A_PROF_NAME0];
    if (ctx == 1) { /* rename */
      profile_name_unique(nm, sizeof(nm), base, cfg.active);
      snprintf(pr->name, sizeof(pr->name), "%s", nm);
    } else if (g_nprof < MAX_PROFILES) {
      profile_name_unique(nm, sizeof(nm), base, -1);
      int src = cfg.active;
      profile_add(nm);
      if (ctx == 2) { /* copy steps */
        memcpy(g_prof[g_nprof - 1].it, g_prof[src].it, sizeof(g_prof[0].it));
        g_prof[g_nprof - 1].n = g_prof[src].n;
      }
      cfg.active = g_nprof - 1;
      g_sel[TAB_AUTO] = 0;
    }
    cfg_save();
    set_status(C_GOLD, "Профиль: %s", P()->name);
    log_add(C_GOLD, "Профиль «%s» %s", P()->name, ctx == 1 ? "переименован" : "создан");
    return;
  }

  switch (id) {
  case A_LAUNCH:
    if (it) {
      if (kind == M_LIB) lib_launch(it->path);
      else after_launch(launch_path(it->path));
    }
    break;
  case A_LAUNCH_FORCE:
    after_launch(launch_path(g_pend));
    break;
  case A_UNLOAD:
    /* Payloader is meant to stay resident: stopping it needs a second yes */
    menu_open(M_CONFIRM_UNLOAD, 0, "Выгрузить Payloader полностью?");
    snprintf(g_menu.sub, sizeof(g_menu.sub), "%s", "Веб-интерфейс и иконка перестанут работать до следующего запуска");
    menu_add(A_NO, "Нет, оставить в фоне");
    menu_add(A_YES, "Выгрузить");
    break;
  case A_CLEAN_SCAN:
    open_clean_menu();
    break;
  case A_CLEAN_GAMES: {
    char t[96], fb[32];
    long long sz = 0;
    int n = 0, warn = 0;
    for (int i = 0; i < g_nclean; i++)
      if (g_clean[i].kind >= CL_META && g_clean[i].kind <= CL_APPLEFT) {
        sz += g_clean[i].size;
        n++;
        warn |= g_clean[i].warn;
      }
    fmt_bytes(fb, sizeof(fb), (uint64_t)sz);
    snprintf(t, sizeof(t), "Удалить следы удалённых игр (%d, %s)?", n, fb);
    menu_open(M_CONFIRM_CLEAN_GAMES, g_clean_gen, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "%s",
             warn ? "Найден ShadowMount: сначала проверьте список в браузере"
                  : "Метаданные, плитки, патчи, дополнения. Удаление необратимо");
    menu_add(A_NO, "Отмена");
    menu_add(A_YES, "Удалить безвозвратно");
    break;
  }
  case A_CAT_GET:
  case A_CAT_GETRUN: {
    char m[160];
    int r = cat_enqueue(ctx, id == A_CAT_GETRUN, m, sizeof(m));
    set_status(r ? C_WARN : C_GOLD, "%s", m);
    break;
  }
  case A_DISK_SCAN:
    if (!disk_scan_start()) set_status(C_GOLD, "Анализ места запущен — результат появится в этом меню (△)");
    else set_status(C_WARN, "Анализ уже идёт: %s", g_dscan.cur);
    break;
  case A_CAT_RUN:
    if (ctx >= 0 && ctx < g_ncat && g_cat[ctx].lib >= 0) lib_launch(g_lib[g_cat[ctx].lib].path);
    break;
  case A_CAT_CANCEL:
    g_job.nq = 0;
    g_job.cancel = 1;
    set_status(C_WARN, "Загрузки отменены");
    break;
  case A_CLEAN_TILES: {
    char t[96];
    int n = 0;
    for (int i = 0; i < g_nclean; i++) n += g_clean[i].kind == CL_HBTILE;
    snprintf(t, sizeof(t), "Удалить ярлыки программ без файлов (%d)?", n);
    menu_open(M_CONFIRM_CLEAN_TILES, g_clean_gen, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Список с названиями — в браузере, блок «Очистка консоли»");
    menu_add(A_NO, "Отмена");
    menu_add(A_YES, "Удалить");
    break;
  }
  case A_CLEAN_SAFE: {
    char m[160];
    render();
    draw_chain_bar("Очистка безопасного мусора...", -1);
    flip();
    int r = clean_safe(m, sizeof(m));
    set_status(r ? C_WARN : C_OK, "%s", m);
    notify("%s", m);
    break;
  }
  case A_FAV:
    if (it) fav_toggle(it->path);
    break;
  case A_AUTO_ADD:
    if (it) auto_add(it->path);
    break;
  case A_PROPS:
    if (it) {
      char t[160];
      snprintf(t, sizeof(t), "Свойства: %s", it->name);
      ed_open(ED_LIB, ctx, it->path, t);
    }
    break;
  case A_DELETE: {
    char t[160];
    snprintf(t, sizeof(t), "Удалить %s?", it ? it->name : "");
    menu_open(M_CONFIRM_DEL, ctx, t);
    if (it && in_any_chain(it->path))
      snprintf(g_menu.sub, sizeof(g_menu.sub), "Нагрузка используется в автозагрузке");
    menu_add(A_NO, "Отмена");
    menu_add(A_YES, "Удалить безвозвратно");
    break;
  }
  case A_COPY:
  case A_MOVE:
    if (it) import_request(it, id == A_MOVE);
    break;
  case A_IMPORT_ANYWAY:
    if (file_exists(g_pend)) {
      char dst[PATH_LEN], nm[128];
      snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, base_name(g_pend));
      if (file_exists(dst)) free_name(nm, sizeof(nm), base_name(g_pend));
      else snprintf(nm, sizeof(nm), "%s", base_name(g_pend));
      import_now(g_pend, nm, g_pend_mv);
    }
    break;
  case A_REPLACE:
    import_now(g_pend, base_name(g_pend), g_pend_mv);
    break;
  case A_SAVE_COPY: {
    char nm[128];
    free_name(nm, sizeof(nm), base_name(g_pend));
    import_now(g_pend, nm, g_pend_mv);
    break;
  }
  case A_UP:
    if (ctx > 0) {
      chain_t t = pr->it[ctx];
      pr->it[ctx] = pr->it[ctx - 1];
      pr->it[ctx - 1] = t;
      g_sel[TAB_AUTO]--;
      cfg_save();
    }
    break;
  case A_DOWN:
    if (ctx < pr->n - 1) {
      chain_t t = pr->it[ctx];
      pr->it[ctx] = pr->it[ctx + 1];
      pr->it[ctx + 1] = t;
      g_sel[TAB_AUTO]++;
      cfg_save();
    }
    break;
  case A_COND:
    if (ctx < pr->n) {
      char t[160];
      snprintf(t, sizeof(t), "Шаг %d: %s", ctx + 1, base_name(pr->it[ctx].path));
      ed_open(ED_CHAIN, ctx, pr->it[ctx].path, t);
    }
    break;
  case A_REMOVE:
    if (ctx < pr->n) {
      memmove(&pr->it[ctx], &pr->it[ctx + 1], sizeof(chain_t) * (size_t)(pr->n - ctx - 1));
      pr->n--;
      if (g_sel[TAB_AUTO] >= pr->n) g_sel[TAB_AUTO] = pr->n ? pr->n - 1 : 0;
      cfg_save();
      set_status(C_DIM, "Шаг удалён из профиля «%s»", pr->name);
    }
    break;
  case A_FROM:
    if (ctx < pr->n) run_chain(0, ctx, -1);
    break;
  case A_TEST:
    if (ctx < pr->n) run_chain(0, ctx, ctx);
    break;
  case A_PROF_NEW: open_name_picker(0); break;
  case A_PROF_RENAME: open_name_picker(1); break;
  case A_PROF_COPY: open_name_picker(2); break;
  case A_PROF_DEL: {
    char t[96];
    snprintf(t, sizeof(t), "Удалить профиль «%s»?", pr->name);
    menu_open(M_CONFIRM_PROF_DEL, cfg.active, t);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Шагов в нём: %d. Сами нагрузки не удаляются.", pr->n);
    menu_add(A_NO, "Отмена");
    menu_add(A_YES, "Удалить профиль");
    break;
  }
  case A_PROF_AUTO:
    cfg.autoload_enabled = !cfg.autoload_enabled;
    cfg_save();
    set_status(C_GOLD, "Автозагрузка при старте %s", cfg.autoload_enabled ? "включена" : "выключена");
    break;
  case A_BACKUP_CFG:
  case A_BACKUP_ALL:
    render();
    draw_chain_bar("Запись резервной копии на USB...", -1);
    flip();
    backup_do(id == A_BACKUP_ALL);
    break;
  case A_KILL:
    if (ctx < g_nproc) {
#ifndef PREVIEW
      if (kill(g_proc[ctx].pid, SIGKILL)) {
        log_add(C_ERR, "Не удалось завершить %s (%d)", g_proc[ctx].name, g_proc[ctx].pid);
        set_status(C_ERR, "Не удалось завершить процесс");
      } else
#endif
      {
        log_add(C_WARN, "Процесс %s (%d) завершён", g_proc[ctx].name, g_proc[ctx].pid);
        set_status(C_OK, "Процесс %s завершён", g_proc[ctx].name);
      }
      sleep_ms(200);
      scan_procs();
      if (g_sel[TAB_PROC] >= g_nproc) g_sel[TAB_PROC] = g_nproc ? g_nproc - 1 : 0;
    }
    break;
  case A_YES:
    if (kind == M_CONFIRM_DEL) {
      item_t *d = ctx < g_nview ? &g_lib[g_view[ctx]] : 0;
      if (d && !unlink(d->path)) {
        log_add(C_WARN, "Удалён %s", d->path);
        set_status(C_OK, "Удалено: %s", d->name);
        int fi = list_find(g_fav, g_nfav, d->path);
        if (fi >= 0) list_remove(g_fav, &g_nfav, fi);
        cfg_save();
      } else {
        set_status(C_ERR, "Не удалось удалить файл");
      }
      scan_library();
      build_view();
      if (g_sel[TAB_LIB] >= g_nview) g_sel[TAB_LIB] = g_nview ? g_nview - 1 : 0;
    } else if (kind == M_CONFIRM_KILL) {
      g_menu.ctx = ctx;
      g_menu.kind = M_PROC;
      menu_action(A_KILL);
    } else if (kind == M_CONFIRM_EXIT) {
      g_quit = 1;
    } else if (kind == M_CONFIRM_UNLOAD) {
      g_unload = 1;
      g_quit = 1;
    } else if (kind == M_CONFIRM_PROF_DEL && g_nprof > 1 && ctx < g_nprof) {
      log_add(C_WARN, "Профиль «%s» удалён", g_prof[ctx].name);
      memmove(&g_prof[ctx], &g_prof[ctx + 1], sizeof(profile_t) * (size_t)(g_nprof - ctx - 1));
      g_nprof--;
      cfg.active = clampi(ctx, 0, g_nprof - 1);
      g_sel[TAB_AUTO] = 0;
      cfg_save();
      set_status(C_DIM, "Профиль удалён. Активный: %s", P()->name);
    } else if (kind == M_CONFIRM_CLEAN_GAMES || kind == M_CONFIRM_CLEAN_TILES) {
      int sel[MAX_CLEAN], ns = 0;
      char m[200];
      for (int i = 0; i < g_nclean; i++)
        if (kind == M_CONFIRM_CLEAN_TILES ? g_clean[i].kind == CL_HBTILE
                                          : g_clean[i].kind >= CL_META && g_clean[i].kind <= CL_APPLEFT)
          sel[ns++] = i;
      render();
      draw_chain_bar(kind == M_CONFIRM_CLEAN_TILES ? "Удаление ярлыков..." : "Удаление следов удалённых игр...", -1);
      flip();
      int r = clean_run(sel, ns, ctx, m, sizeof(m));
      set_status(r ? C_WARN : C_OK, "%s", m);
      notify("%s", m);
    } else if (kind == M_RESTORE) {
      render();
      draw_chain_bar("Восстановление с USB...", -1);
      flip();
      restore_do();
    }
    break;
  case A_NO:
  default:
    break;
  }
}

/* System tab, △: what takes the space (result of the last analysis) */
static void open_disk_menu(void) {
  char t[128], fb[32];
  menu_open(M_DISK, 0, "Место на диске");
  if (g_dscan.running) {
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Идёт анализ: %.60s", g_dscan.cur);
  } else if (!g_disk_time) {
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Анализа ещё не было · подробно — в браузере");
  } else {
    char w[48];
    fmt_when(w, sizeof(w), g_disk_time);
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Анализ от %s · подробно — в браузере", w);
    for (int i = 0; i < g_ndisk && g_menu.n < MAX_MENU - 2; i++) {
      disk_item_t *d = &g_disk[i];
      char nm[48];
      fmt_bytes(fb, sizeof(fb), (uint64_t)d->total);
      snprintf(nm, sizeof(nm), "%s", d->name[0] ? d->name : d->id);
      utf8_cut(nm, 76);
      snprintf(t, sizeof(t), "%s  %s%s", fb, nm, d->kind == DK_ORPHAN ? " (следы)" : strcmp(d->where, "внутр.") ? " ext" : "");
      utf8_cut(t, 111);
      menu_add(A_NO, t);
    }
  }
  menu_add(A_DISK_SCAN, g_disk_time ? "Анализировать заново" : "Анализировать");
  menu_add(A_NO, "Закрыть");
}

static void open_clean_menu(void) {
  char t[128], u[64], fb[32];
  render();
  draw_chain_bar("Поиск мусора и следов удалённых игр...", -1);
  flip();
  clean_scan();
  fmt_bytes(fb, sizeof(fb), (uint64_t)clean_total(1));
  menu_open(M_CLEAN, 0, "Очистка консоли");
  int games = clean_count(CL_META);
  web_url(u, sizeof(u));
  if (games)
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Следы удалённых игр: %d. Выбрать по одной — в браузере %s",
             games, u + 7);
  else
    snprintf(g_menu.sub, sizeof(g_menu.sub), "Следов удалённых игр не найдено");
  {
    int ns = 0;
    for (int i = 0; i < g_nclean; i++) ns += g_clean[i].def;
    snprintf(t, sizeof(t), "Очистить всё безопасное (%d, %s)", ns, fb);
  }
  menu_add(A_CLEAN_SAFE, t);
  if (games) menu_add(A_CLEAN_GAMES, "Удалить все следы удалённых игр...");
  int tiles = 0;
  for (int i = 0; i < g_nclean; i++) tiles += g_clean[i].kind == CL_HBTILE;
  if (tiles) {
    snprintf(t, sizeof(t), "Удалить ярлыки программ без файлов (%d)...", tiles);
    menu_add(A_CLEAN_TILES, t);
  }
  menu_add(A_CLEAN_SCAN, "Сканировать заново");
  menu_add(A_NO, "Закрыть");
}

static void open_item_menu(int kind, item_t *it, int ctx) {
  menu_open(kind, ctx, it->title[0] ? it->title : it->name);
  menu_add(A_LAUNCH, "Запустить");
  if (kind == M_LIB) {
    char l[80];
    menu_add(A_FAV, is_fav(it->path) ? "Убрать из избранного" : "В избранное");
    snprintf(l, sizeof(l), "Добавить в профиль «%s»", P()->name);
    menu_add(A_AUTO_ADD, l);
    menu_add(A_PROPS, "Свойства: порт загрузчика, категория");
    menu_add(A_DELETE, "Удалить");
  } else {
    menu_add(A_COPY, "Скопировать во внутреннюю память");
    menu_add(A_MOVE, "Переместить во внутреннюю память");
  }
  menu_add(A_NO, "Закрыть");
}

/* ===================================================================== */
/* Settings                                                              */
/* ===================================================================== */
static void settings_input(uint32_t press) {
  if (press & BTN_DOWN) g_set_sel = (g_set_sel + 1) % NSET;
  if (press & BTN_UP) g_set_sel = (g_set_sel + NSET - 1) % NSET;
  int d = (press & BTN_RIGHT) ? 1 : (press & BTN_LEFT) ? -1 : 0;
  int big = (press & BTN_R2) ? 100 : (press & BTN_L2) ? -100 : 0;
  int cross = (press & BTN_CROSS) != 0;
  if (g_set_sel >= S_BACKUP) {
    if (!cross) return;
    if (g_set_sel == S_BACKUP) {
      menu_open(M_BACKUP, 0, "Резервная копия на USB");
      snprintf(g_menu.sub, sizeof(g_menu.sub), "Папка " BACKUP_DIR " на первой доступной флешке");
      menu_add(A_BACKUP_CFG, "Настройки, профили, статистика");
      menu_add(A_BACKUP_ALL, "То же + нагрузки из внутренней памяти");
      menu_add(A_NO, "Отмена");
    } else if (g_set_sel == S_RESTORE) {
      char dir[PATH_LEN], info[96];
      if (backup_find(dir, sizeof(dir), info, sizeof(info)) < 0) {
        set_status(C_ERR, "На USB нет папки " BACKUP_DIR " с config.txt");
        return;
      }
      menu_open(M_RESTORE, 0, "Восстановить настройки с USB?");
      snprintf(g_menu.sub, sizeof(g_menu.sub), "Копия: %s. Текущие настройки заменятся.", info);
      menu_add(A_NO, "Отмена");
      menu_add(A_YES, "Восстановить");
    }
#ifdef WITH_INSTALLER
    else if (g_set_sel == S_REINSTALL) {
      install_if_needed(1);
    }
#endif
    return;
  }
  if (cross) d = 1;
  if (!d && !big) return;
  switch (g_set_sel) {
  case S_THEME: theme_apply((cfg.theme + (d < 0 ? NTHEMES - 1 : 1)) % NTHEMES); break;
  case S_AUTO: cfg.autoload_enabled = !cfg.autoload_enabled; break;
  case S_COUNT: cfg.autoload_delay = clampi(cfg.autoload_delay + d, 0, 30); break;
  case S_SEQ: cfg.seq_delay_ms = clampi(cfg.seq_delay_ms + d * 250, 0, 30000); break;
  case S_TIMEOUT: cfg.wait_timeout = clampi(cfg.wait_timeout + d + big / 10, 1, 120); break;
  case S_FAILSTOP: cfg.on_fail_stop = !cfg.on_fail_stop; break;
  case S_SKIP: cfg.skip_running = !cfg.skip_running; break;
  case S_CLEANSTART: cfg.clean_start = !cfg.clean_start; break;
  case S_PELF:
  case S_PBIN: {
    int *pp = g_set_sel == S_PELF ? &cfg.port_elf : &cfg.port_bin;
    if (cross) *pp = 0; /* back to auto */
    else *pp = clampi((*pp ? *pp : PORT_ONION) + d + big, 1, 65535);
    break;
  }
  case S_EXIT: cfg.exit_after_launch = !cfg.exit_after_launch; break;
  case S_USBROOT:
    cfg.scan_usb_root = !cfg.scan_usb_root;
    scan_usb();
    break;
  case S_CONFKILL: cfg.confirm_kill = !cfg.confirm_kill; break;
  case S_WEBLAN:
    g_web_lan = !g_web_lan;
    g_http_rebind = 1;
    break;
  }
  cfg_save();
}

static void tab_entered(void) {
  if (g_tab == TAB_CAT && g_nsrc && cat_stale() && !g_job.running) cat_request_refresh(0, 1);
  if (g_tab == TAB_PROC) scan_procs();
  if (g_tab == TAB_SYS) sys_refresh();
}

static void handle_input(uint32_t press) {
  clamp_selection();
  if (g_auto_dirty && !(g_prev & (BTN_LEFT | BTN_RIGHT))) {
    g_auto_dirty = 0;
    cfg_save();
  }
  if (g_menu.open) {
    if (press & BTN_DOWN) g_menu.sel = (g_menu.sel + 1) % g_menu.n;
    if (press & BTN_UP) g_menu.sel = (g_menu.sel + g_menu.n - 1) % g_menu.n;
    if (press & BTN_CROSS) menu_action(g_menu.ids[g_menu.sel]);
    else if (press & (BTN_CIRCLE | BTN_TRIANGLE)) g_menu.open = 0;
    return;
  }
  if (g_ed.open) {
    ed_input(press);
    return;
  }

  if (press & BTN_OPTIONS) {
    menu_open(M_CONFIRM_EXIT, 0, "Закрыть экран Payloader?");
    snprintf(g_menu.sub, sizeof(g_menu.sub), "В фоне останется веб-интерфейс: иконка в «Медиа»");
    menu_add(A_NO, "Остаться");
    menu_add(A_YES, "Свернуть (работать в фоне)");
    menu_add(A_UNLOAD, "Выгрузить Payloader полностью");
    return;
  }
  if (press & (BTN_L1 | BTN_R1)) {
    g_tab = (g_tab + ((press & BTN_R1) ? 1 : NTABS - 1)) % NTABS;
    tab_entered();
    return;
  }

  int *sel = &g_sel[g_tab];
  profile_t *pr = P();
  switch (g_tab) {
  case TAB_LIB:
    if (press & BTN_R3) {
      refresh_all();
      set_status(C_DIM, "Обновлено: библиотека %d, USB %d, дублей %d", g_nlib, g_nusb, g_ndups);
    }
    if (press & BTN_L3) {
      g_sort = (g_sort + 1) % 3;
      build_view();
      *sel = 0;
      set_status(C_GOLD, "Сортировка %s", g_sort_names[g_sort]);
    }
    if (press & (BTN_LEFT | BTN_RIGHT)) {
      int nf = nfilters();
      g_filter = (g_filter + ((press & BTN_RIGHT) ? 1 : nf - 1)) % nf;
      build_view();
      *sel = 0;
    }
    *sel = move_sel(*sel, g_nview, press);
    if (!g_nview) break;
    if (press & BTN_CROSS) lib_launch(g_lib[g_view[*sel]].path);
    else if (press & BTN_SQUARE) fav_toggle(g_lib[g_view[*sel]].path);
    else if (press & BTN_TRIANGLE) open_item_menu(M_LIB, &g_lib[g_view[*sel]], *sel);
    break;

  case TAB_CAT:
    if (press & BTN_R3) {
      if (!g_nsrc) set_status(C_WARN, "Нет источников — добавьте в веб-интерфейсе");
      else {
        cat_request_refresh(1, 0);
        set_status(C_DIM, "Обновляю каталог...");
      }
    }
    if (press & (BTN_LEFT | BTN_RIGHT)) {
      cat_build_view();
      int nf = 3 + g_ncatcats;
      g_catf = (g_catf + ((press & BTN_RIGHT) ? 1 : nf - 1)) % nf;
      cat_build_view();
      *sel = 0;
    }
    if (press & BTN_SQUARE) {
      char m[160];
      cat_update_all(m, sizeof(m));
      set_status(C_GOLD, "%s", m);
    }
    cat_build_view();
    *sel = move_sel(*sel, g_ncatview, press);
    if (!g_ncatview) break;
    if (press & BTN_CROSS) {
      int k = g_catview[*sel];
      cat_t *c = &g_cat[k];
      char m[160];
      if ((c->state == CS_INSTALLED || c->state == CS_LOCAL) && c->lib >= 0) {
        lib_launch(g_lib[c->lib].path);
      } else {
        int r = cat_enqueue(k, 0, m, sizeof(m));
        set_status(r ? C_WARN : C_GOLD, "%s", m);
      }
    } else if (press & BTN_TRIANGLE) {
      int k = g_catview[*sel];
      cat_t *c = &g_cat[k];
      menu_open(M_CAT, k, c->name);
      snprintf(g_menu.sub, sizeof(g_menu.sub), "%s · %s", c->version, cat_state_name(c->state));
      if (c->state == CS_GET || c->state == CS_LOCAL) {
        menu_add(A_CAT_GET, "Скачать в библиотеку");
        menu_add(A_CAT_GETRUN, "Скачать и запустить");
      }
      if (c->state == CS_UPDATE) {
        menu_add(A_CAT_GET, "Обновить");
        menu_add(A_CAT_GETRUN, "Обновить и запустить");
      }
      if (c->lib >= 0) menu_add(A_CAT_RUN, "Запустить из библиотеки");
      if (g_job.running) menu_add(A_CAT_CANCEL, "Отменить загрузки");
      menu_add(A_NO, "Закрыть");
    }
    break;

  case TAB_USB:
    if (press & BTN_R3) {
      scan_usb();
      set_status(C_DIM, "USB: найдено %d", g_nusb);
      *sel = 0;
    }
    *sel = move_sel(*sel, g_nusb, press);
    if (!g_nusb) break;
    if (press & BTN_CROSS) after_launch(launch_path(g_usb[*sel].path));
    else if (press & BTN_SQUARE) import_request(&g_usb[*sel], 0);
    else if (press & BTN_TRIANGLE) open_item_menu(M_USB, &g_usb[*sel], *sel);
    break;

  case TAB_AUTO:
    if (press & BTN_R3) {
      open_profiles_menu();
      break;
    }
    if (press & (BTN_L2 | BTN_R2)) {
      profile_switch((press & BTN_R2) ? 1 : -1);
      break;
    }
    if (press & (BTN_UP | BTN_DOWN)) *sel = move_sel(*sel, pr->n, press & (BTN_UP | BTN_DOWN));
    if (!pr->n) break;
    if (press & (BTN_LEFT | BTN_RIGHT)) {
      chain_t *c = &pr->it[*sel];
      c->delay_ms = clampi(c->delay_ms + ((press & BTN_RIGHT) ? 250 : -250), 0, 60000);
      g_auto_dirty = 1;
      set_status(C_GOLD, "Пауза перед «%s»: %d.%02d с", base_name(c->path), c->delay_ms / 1000,
                 c->delay_ms % 1000 / 10);
    }
    if (press & BTN_CROSS) run_chain(0, 0, -1);
    else if (press & BTN_SQUARE) {
      g_menu.ctx = *sel;
      g_menu.kind = M_AUTO;
      menu_action(A_COND);
    } else if (press & BTN_TRIANGLE) {
      char t[160];
      snprintf(t, sizeof(t), "«%s» #%d %s", pr->name, *sel + 1, base_name(pr->it[*sel].path));
      menu_open(M_AUTO, *sel, t);
      menu_add(A_COND, "Условие ожидания и порт…");
      menu_add(A_TEST, "Запустить только этот шаг");
      menu_add(A_FROM, "Запустить с этого шага");
      menu_add(A_UP, "Переместить выше");
      menu_add(A_DOWN, "Переместить ниже");
      menu_add(A_REMOVE, "Убрать из профиля");
      menu_add(A_NO, "Закрыть");
    }
    break;

  case TAB_PROC:
    if (press & BTN_R3) scan_procs();
    *sel = move_sel(*sel, g_nproc, press);
    if (!g_nproc) break;
    if (press & BTN_TRIANGLE) {
      char t[128];
      if (proc_is_critical(g_proc[*sel].name)) {
        set_status(C_ERR, "Нельзя завершить системный процесс %s", g_proc[*sel].name);
        break;
      }
      snprintf(t, sizeof(t), "Завершить %s (PID %d)?", g_proc[*sel].name, g_proc[*sel].pid);
      if (cfg.confirm_kill) {
        menu_open(M_CONFIRM_KILL, *sel, t);
        menu_add(A_NO, "Отмена");
        menu_add(A_YES, "Завершить");
      } else {
        g_menu.ctx = *sel;
        g_menu.kind = M_PROC;
        menu_action(A_KILL);
      }
    }
    break;

  case TAB_SYS:
    if (press & BTN_R3) sys_refresh();
    if (press & BTN_TRIANGLE) open_disk_menu();
    if (press & BTN_SQUARE) {
      open_clean_menu();
      break;
    }
    if (press & BTN_CROSS) {
      /* an empty connection: the loaders just drop it */
      g_sys.onion_loader = port_open(PORT_ONION) ? 1 : -1;
      g_sys.loader_state = port_open(PORT_ELFLDR) ? 1 : -1;
      log_add(g_sys.onion_loader > 0 || g_sys.loader_state > 0 ? C_OK : C_ERR,
              "Загрузчики: OnionHEN :%d %s, elfldr :%d %s", PORT_ONION,
              g_sys.onion_loader > 0 ? "работает" : "нет", PORT_ELFLDR,
              g_sys.loader_state > 0 ? "работает" : "нет");
    }
    break;

  case TAB_LOG:
    if (press & BTN_UP) g_log_scroll = clampi(g_log_scroll + 1, 0, g_nlog > 1 ? g_nlog - 1 : 0);
    if (press & BTN_DOWN) g_log_scroll = clampi(g_log_scroll - 1, 0, g_nlog);
    break;

  case TAB_SET:
    settings_input(press);
    break;
  }
}

/* ===================================================================== */
/* Home-screen app (Media) install                                       */
/* ===================================================================== */
#ifdef WITH_INSTALLER
int app_install(void);
#define STAMP_PATH BASE_DIR "/installed.ver"

void log_install(int ok, const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  log_add(ok ? C_OK : C_ERR, "%s", buf);
  set_status(ok ? C_OK : C_ERR, "%s", buf);
  notify("%s", buf);
}

static void install_if_needed(int force) {
  char ver[32] = "";
  FILE *f = fopen(STAMP_PATH, "r");
  if (f) {
    if (!fgets(ver, sizeof(ver), f)) ver[0] = 0;
    fclose(f);
  }
  /* stamp = version + icon kind; "web" = deeplink icon (PAYL00002) */
  if (!force && !strcmp(ver, "removed")) return; /* the user removed the icon */
  if (!force && !strcmp(ver, PAYLOADER_VERSION "-web") &&
      file_exists("/user/app/" APP_TITLE_ID "/sce_sys/icon0.png") &&
      file_exists("/user/app/" APP_TITLE_ID "/sce_sys/param.json"))
    return;
  log_add(C_GOLD, "Установка иконки " PAYLOADER_TITLE " в «Медиа»...");
  if (app_install() == 0 && (f = fopen(STAMP_PATH, "w"))) {
    fputs(PAYLOADER_VERSION "-web", f);
    fclose(f);
  }
}
#endif

#ifdef WITH_INSTALLER
/* removes our own tile; it is not put back until "Установить иконку" */
static int icon_remove(char *msg, size_t n) {
  int r = tile_remove(APP_TITLE_ID, msg, n);
  unlink(ROOT "/user/app/" APP_TITLE_ID "/sce_sys/param.json");
  unlink(ROOT "/user/app/" APP_TITLE_ID "/sce_sys/icon0.png");
  rmdir(ROOT "/user/app/" APP_TITLE_ID "/sce_sys");
  rmdir(ROOT "/user/app/" APP_TITLE_ID);
  FILE *f = fopen(STAMP_PATH, "w");
  if (f) {
    fwrite("removed", 1, 7, f);
    fclose(f);
  }
  return r;
}
#endif

/* ===================================================================== */
/* main                                                                  */
/* ===================================================================== */
#ifndef PREVIEW
/* first sign of life in klog, before anything that could fail */
static void klog_hello(void) {
  pl_klog("[PAYL] " PAYLOADER_TITLE " " PAYLOADER_VERSION " build %d started\n", PAYLOADER_BUILD);
}
#endif

static void init_common(void) {
  g_t_start = now_ms();
  g_status_color = C_DIM;
  cfg_defaults();
  crc_init();
  mkdirs(LIB_DIR);
  cfg_load();
  stats_load();
  scan_library();
  build_view();
  scan_usb();
  mkdirs(CAT_DIR);
  cat_load_all(); /* cached catalogs: the list works offline */
  log_add(C_GOLD, PAYLOADER_TITLE " " PAYLOADER_VERSION " запущен");
  log_add(C_DIM, "Библиотека: %d, USB: %d, профилей: %d, активный «%s» (%d шагов)", g_nlib,
          g_nusb, g_nprof, P()->name, P()->n);
  if (g_ndups) log_add(C_WARN, "Найдены дубликаты во внутренней памяти: %d (фильтр «Дубли»)", g_ndups);
}

#ifndef PREVIEW
/* returns the name of the first missing function, or NULL */
static const char *platform_resolve(void) {
#define PF_RESOLVE(lib, ret, name, args)                                       \
  if (!(pf_##name = (ret(*) args)dyn_sym(lib, #name))) return #name;
  PLATFORM_FUNCS(PF_RESOLVE)
  return 0;
}

/* Runs the on-screen UI until it is closed. Called without g_lock held.
 * Returns 0, or the VideoOutOpen error (screen busy). */
static int ui_session(int autoload) {
  int err;
  LOCK();
  err = video_init();
  if (err) {
    UNLOCK();
    return err;
  }
  scePadInit();
  if ((g_pad = scePadOpen(g_user, 0, 0, 0)) < 0)
    log_add(C_ERR, "scePadOpen: 0x%x (user %d)", g_pad, g_user);
  g_ui_thread = pthread_self();
  g_ui_active = 1;
  g_quit = 0;
  g_prev = 0;
  if (autoload && cfg.autoload_enabled && P()->n) run_chain(cfg.autoload_delay, 0, -1);
  while (!g_quit && !g_unload) {
    handle_input(pad_poll());
    if (g_quit || g_unload) break;
    if (g_tab == TAB_SYS && now_ms() - g_sys.t_refresh > 2000) sys_refresh();
    render();
    UNLOCK();
    flip();
    LOCK();
  }
  fill_rect(0, 0, SCR_W, SCR_H, 0xff000000);
  flip();
  if (g_pad >= 0) scePadClose(g_pad);
  g_pad = -1;
  video_close();
  covers_flush();
  g_ui_active = 0;
  UNLOCK();
  return 0;
}


/* background autoload when the screen is busy */
/* catalog updates after start-up: give the network time to come up, quiet
   on failure; a notification only when there is something to update */
static void *catcheck_thread(void *arg) {
  (void)arg;
  for (int i = 0; i < 200 && !g_unload; i++) sleep_ms(100); /* 20 s */
  /* Offline: never touch the network. The catalog needs the internet; without a
   * connection we skip it entirely so nothing can hang or crash. */
  if (!net_up()) {
    pl_klog("[PAYL] no network: skipping catalog check\n");
    return 0;
  }
  LOCK();
  if (!g_unload && g_nsrc) cat_request_refresh(0, 2); /* 2: notify about updates */
  UNLOCK();
  return 0;
}

/* "clean all safe junk on every start" (off by default) */
static void *cleanstart_thread(void *arg) {
  (void)arg;
  for (int i = 0; i < 100 && !g_unload; i++) sleep_ms(100); /* let the start settle: 10 s */
  char m[240];
  LOCK();
  if (!g_unload) {
    int r = clean_safe(m, sizeof(m));
    log_add(r ? C_WARN : C_DIM, "Автоочистка: %s", m);
    if (g_clean_last_freed > 0) notify("Payloader: %s", m);
  }
  UNLOCK();
  return 0;
}

static void *autoload_thread(void *arg) {
  (void)arg;
  LOCK();
  run_chain(cfg.autoload_delay, 0, -1);
  UNLOCK();
  return 0;
}

int main(void) {
  const char *missing;
  int no_screen = 0, first = 1, hs;
  klog_hello();
  pthread_mutex_init(&g_lock, 0);
  if ((missing = platform_resolve())) {
    /* no on-screen UI, but the web UI and autoload still work */
    pl_klog("[PAYL] %s missing, on-screen UI disabled\n", missing);
    no_screen = 1;
  }
  sceUserServiceInitialize(0);
  if (sceUserServiceGetForegroundUser(&g_user) && sceUserServiceGetInitialUser(&g_user))
    g_user = 0xff;

  LOCK();
  init_common();
  UNLOCK();

  /* a resident Payloader already runs: ask it to show itself and leave */
  if ((hs = http_start()) == -3) {
    /* another build is resident: ask it to unload, then take its place */
    pl_klog("[PAYL] another build is resident, replacing it\n");
    http_poke("/api/do?a=unload");
    for (int i = 0; i < 60 && (hs = http_start()) == -3; i++) sleep_ms(250);
    if (!hs) {
      /* read everything again: the old copy may have saved something last */
      LOCK();
      state_reset();
      init_common();
      log_add(C_GOLD, "Старая копия Payloader выгружена, работает сборка %d", PAYLOADER_BUILD);
      UNLOCK();
      notify("Payloader обновлён до сборки %d: старая копия выгружена", PAYLOADER_BUILD);
    }
  }
  if (hs == -2) {
    http_poke("/api/do?a=show");
    pl_klog("[PAYL] already resident, asked it to open\n");
    return 0;
  }
  LOCK();
#ifdef WITH_INSTALLER
  install_if_needed(0);
#endif
  if (hs) log_add(C_ERR, "Веб-интерфейс не запущен (порт %d)", WEB_PORT);
  if (g_ndups)
    set_status(C_WARN, "Найдено дублей: %d — Библиотека, фильтр «Дубли» (← →)", g_ndups);
  else
    set_status(C_GOLD, "Добро пожаловать. Нагрузок в библиотеке: %d", g_nlib);
  UNLOCK();
  if (cfg.clean_start) {
    pthread_t t;
    (void)t;
    spawn_thread(cleanstart_thread, 0, 512 << 10);
  }
  if (cfg.cat_check_start) {
    pthread_t t;
    (void)t;
    spawn_thread(catcheck_thread, 0, 512 << 10);
  }

  g_want_ui = !no_screen;
  if (no_screen) {
    notify("Откройте Payloader иконкой в «Медиа» (веб-интерфейс)");
    if (cfg.autoload_enabled && P()->n) {
      pthread_t t;
      (void)t, spawn_thread(autoload_thread, 0, 512 << 10);
    }
  }
  while (!g_unload) {
    if (g_want_ui && !no_screen) {
      int err;
      g_want_ui = 0;
      err = ui_session(first);
      if (err) {
        /* No pop-up: the manager keeps working (web UI, background, iconka in
         * «Медиа»). The reason is only written to the log for diagnostics. */
        log_add(C_DIM, "Экран не открыт (0x%x) — работаю в фоне/через веб (порт 8085)", err);
        if (first && cfg.autoload_enabled && P()->n) {
          pthread_t t;
          (void)t, spawn_thread(autoload_thread, 0, 512 << 10);
        }
      } else if (!g_unload) {
        notify("Payloader свёрнут и работает в фоне — иконка в «Медиа»");
      }
      first = 0;
    }
    sleep_ms(100);
  }
  /* wait for a running chain to finish its step */
  for (int i = 0; i < 50 && g_chain.running; i++) {
    g_chain.abort = 1;
    sleep_ms(100);
  }
  http_stop();
  LOCK();
  log_add(C_DIM, "Payloader выгружен");
  UNLOCK();
  notify("Payloader выгружен");
  return 0;
}
#else
/* PC preview: fake filesystem, screenshots of every screen */
static void touch(const char *p, int kb) {
  char d[PATH_LEN];
  snprintf(d, sizeof(d), "%s", p);
  *strrchr(d, '/') = 0;
  mkdirs(d);
  FILE *f = fopen(p, "wb");
  for (int i = 0; i < kb * 1024; i++) fputc((i * 7 + kb) & 0xff, f);
  fclose(f);
}

static void put(const char *p, const char *s) {
  FILE *f = fopen(p, "w");
  if (f) {
    fputs(s, f);
    fclose(f);
  }
}

static const char *g_out = ".";
static void shot(const char *name) {
  char path[PATH_LEN];
  flip();
  snprintf(path, sizeof(path), "%s/%s.ppm", g_out, name);
  save_ppm(path);
}

int main(int argc, char **argv) {
  char path[PATH_LEN];
  int serve = argc > 2 && !strcmp(argv[2], "--serve");
  /* PC tests only: trust a local test CA for the catalog */
  if (getenv("PAYLOADER_TEST_CA")) {
    static char ca[1 << 16];
    if (read_small_file(getenv("PAYLOADER_TEST_CA"), ca, sizeof(ca)) > 0) net_set_ca_override(ca);
    net_set_dns_fallback(0);
  }
  pthread_mutex_init(&g_lock, 0);
  LOCK(); /* the preview runs single-threaded with the lock held */
  g_out = argc > 1 ? argv[1] : ".";
  static const char *lib[] = {"OnionHEN-v0.0.10.elf", "ftpsrv.elf", "kstuff.elf",
                              "websrv.elf", "shsrv.elf", "klogsrv.elf",
                              "ps5-app-dumper.elf", "byepervisor.elf",
                              "offact.elf", "np-fake-signin.elf", "itemzflow.elf",
                              "cheat-menu.elf"};
  for (unsigned i = 0; i < sizeof(lib) / sizeof(lib[0]); i++) {
    snprintf(path, sizeof(path), LIB_DIR "/%s", lib[i]);
    touch(path, 40 + (int)i * 37);
  }
  /* duplicate: same bytes under another name */
  touch(LIB_DIR "/ftpsrv-copy.elf", 40 + 37);
  touch(ROOT "/data/payloads/fan-control.elf", 33);
  touch(ROOT "/mnt/usb0/payloads/ps5-versions.elf", 64);
  touch(ROOT "/mnt/usb0/payloads/ftpsrv.elf", 40 + 37);
  touch(ROOT "/mnt/usb0/payloads/fps-mod-menu.elf", 512);
  touch(ROOT "/mnt/usb0/kstuff-lite.elf", 210);
  touch(ROOT "/mnt/usb1/payloads/ps5debug.elf", 1300);
  put(LIB_DIR "/ftpsrv.json",
      "{\"title\":\"FTP-сервер\",\"version\":\"0.11\",\"author\":\"John Törnblom\","
      "\"category\":\"Сервисы\",\"description\":\"FTP на порту 2121: доступ к файлам консоли "
      "с ПК. Работает офлайн по кабелю или Wi-Fi.\",\"wait_port\":2121,\"cover\":\"ftpsrv.png\"}");
  put(LIB_DIR "/kstuff.json",
      "{\"title\":\"kstuff\",\"version\":\"1.4\",\"category\":\"Джейлбрейк\",\"description\":"
      "\"Патчи ядра для fSELF/fPKG. Запускать первым в цепочке «Джейлбрейк».\","
      "\"wait_proc\":\"kstuff\",\"wait_timeout\":20}");
  put(LIB_DIR "/cheat-menu.json",
      "{\"title\":\"Cheat Menu\",\"category\":\"Читы\",\"description\":\"Пример своей "
      "категории и обложки в формате JPG.\"}");
  put(ROOT "/mnt/usb0/payloads/ps5-versions.json", "{\"title\":\"PS5 Versions\"}");
  /* cleanup samples: orphan appmeta, orphan patch, game present, running
   * game, folder with update work files only, temp + http cache */
  mkdirs(ROOT "/user/appmeta/PPSA01111");
  put(ROOT "/user/appmeta/PPSA01111/param.json", "{\"titleName\":\"Удалённая игра\"}");
  touch(ROOT "/user/appmeta/PPSA01111/icon0.png", 120);
  touch(ROOT "/system_data/priv/appmeta/PPSA01111/pic0.png", 300);
  touch(ROOT "/user/patch/PPSA03333/patch.pkg", 900);
  touch(ROOT "/user/app/PPSA02222/eboot.bin", 64);
  touch(ROOT "/user/appmeta/PPSA02222/icon0.png", 50);
  touch(ROOT "/user/appmeta/PPSA04444/icon0.png", 50);
  mkdirs(ROOT "/mnt/sandbox/PPSA04444_000");
  touch(ROOT "/user/app/PPSA05555/delta.pkg", 64);
  touch(ROOT "/user/appmeta/NPXS40002/icon0.png", 10);
  touch(ROOT "/user/temp/share/junk.tmp", 700);
  touch(ROOT "/system_data/httpcache/nobackup/cache/blob1", 2048);
  touch(ROOT "/user/data/crash/NPXS40000.prosperodmp", 3000);
  touch(ROOT "/user/data/ps5upload/Game.pkg.part", 4000);
  touch(ROOT "/user/data/logs/server.log", 12000);
  touch(ROOT "/user/data/PS5UPDATE.PUP", 900);
  {
    long old = (long)time(0) - 3 * 86400;
    struct timeval tv[2] = {{old, 0}, {old, 0}};
    utimes(ROOT "/user/data/ps5upload/Game.pkg.part", tv);
    utimes(ROOT "/user/data/logs/server.log", tv);
  }
  mkdirs(ROOT "/mnt/usb0/" BACKUP_DIR);
  put(ROOT "/mnt/usb0/" BACKUP_DIR "/config.txt", "theme=0\n");
  put(ROOT "/mnt/usb0/" BACKUP_DIR "/backup_info.txt", "date=16.12.2026 21:40\n");
  /* catalog: PLK's real catalog as the cached copy of the default source,
     one payload up to date, one with an update available */
  {
    crc_init();
    size_t cl = 0;
    char *cj = read_file_alloc("../../tests/catalog_sample.json", CAT_MAX_JSON, &cl);
    if (cj) {
      char cp[PATH_LEN];
      src_t tmp;
      memset(&tmp, 0, sizeof(tmp));
      snprintf(tmp.url, sizeof(tmp.url), "%s", DEFAULT_SRC);
      mkdirs(CAT_DIR);
      src_cache_path(&tmp, cp, sizeof(cp), "src");
      put(cp, cj);
      free(cj);
    }
    char *ij = read_file_alloc("../../tests/catalog_icons_sample.json", CAT_MAX_ICONS, &cl);
    if (ij) {
      char ip[PATH_LEN];
      src_t tmp;
      memset(&tmp, 0, sizeof(tmp));
      snprintf(tmp.url, sizeof(tmp.url), "%s", DEFAULT_SRC);
      src_cache_path(&tmp, ip, sizeof(ip), "icons");
      put(ip, ij);
      free(ij);
    }
    touch(LIB_DIR "/kstuff-ng_v1.04.elf", 220);
    put(LIB_DIR "/kstuff-ng_v1.04.json",
        "{\"title\":\"kstuff-ng\",\"version\":\"v1.04\",\"category\":\"Джейлбрейк\","
        "\"catalog_id\":\"kstuff-ng\",\"catalog_source\":\"" DEFAULT_SRC "\"}");
    touch(LIB_DIR "/ps5-date-time-sync_v1.0.0.elf", 30);
    put(LIB_DIR "/ps5-date-time-sync_v1.0.0.json",
        "{\"title\":\"ps5-date-time-sync\",\"version\":\"v1.0.0\",\"category\":\"Утилиты\","
        "\"catalog_id\":\"ps5-date-time-sync\",\"catalog_source\":\"" DEFAULT_SRC "\"}");
  }
  /* some history */
  put(STATS_PATH, "14|1797516000|" LIB_DIR "/kstuff.elf\n"
                  "12|1797516030|" LIB_DIR "/OnionHEN-v0.0.10.elf\n"
                  "9|1797430000|" LIB_DIR "/ftpsrv.elf\n"
                  "2|1797000000|" LIB_DIR "/ps5-app-dumper.elf\n");

  init_common();
  video_init();
  g_web_ok = 1; /* screenshots show the web UI badge as on the console */
  if (!P()->n) {
    fav_toggle(LIB_DIR "/OnionHEN-v0.0.10.elf");
    fav_toggle(LIB_DIR "/ftpsrv.elf");
    recent_push(LIB_DIR "/kstuff.elf");
    auto_add(LIB_DIR "/kstuff.elf");
    auto_add(LIB_DIR "/OnionHEN-v0.0.10.elf");
    P()->it[1].delay_ms = 0;
    cfg.active = 1;
    auto_add(LIB_DIR "/OnionHEN-v0.0.10.elf");
    auto_add(LIB_DIR "/ftpsrv.elf");
    auto_add(LIB_DIR "/cheat-menu.elf");
    P()->it[2].wait_kind = 0;
    cfg.active = 2;
    auto_add(LIB_DIR "/ps5-app-dumper.elf");
    cfg.active = 0;
  }
  log_add(C_OK, "Запущен kstuff.elf (214016 байт → :9021)");
  log_add(C_OK, "Шаг 1: kstuff.elf готова (процесс kstuff, 2.3 с)");
  log_add(C_DIM, "Шаг 2: OnionHEN-v0.0.10.elf уже запущена — пропуск");
  log_add(C_ERR, "Загрузчик на 127.0.0.1:9021 не отвечает (ps5debug.elf)");
  set_status(C_OK, "«Джейлбрейк»: запущено 1, уже работали 1, ошибок 0");
  sys_refresh();

  static const char *tabs[NTABS] = {"tab0_library", "tab1_catalog", "tab2_usb",    "tab3_autoload",
                                    "tab4_proc",    "tab5_system",  "tab6_log", "tab7_settings"};
  for (int t = 0; t < NTABS; t++) {
    g_tab = t;
    tab_entered();
    if (t == TAB_LIB) g_sel[t] = 3;
    if (t == TAB_AUTO) g_sel[t] = 0;
    render();
    shot(tabs[t]);
  }
  /* library details with a cover, JPG cover, dups filter, sort by count */
  g_tab = TAB_LIB;
  for (int k = 0; k < g_nview; k++)
    if (!strcmp(g_lib[g_view[k]].name, "cheat-menu.elf")) g_sel[TAB_LIB] = k;
  render();
  shot("lib_cover_jpg");
  g_filter = F_DUPS;
  build_view();
  g_sel[TAB_LIB] = 0;
  render();
  shot("lib_dups");
  g_filter = F_ALL;
  g_sort = 1;
  build_view();
  g_sel[TAB_LIB] = 0;
  render();
  shot("lib_sort_freq");
  g_sort = 0;
  build_view();
  g_sel[TAB_LIB] = 3;
  open_item_menu(M_LIB, &g_lib[g_view[3]], 3);
  render();
  shot("menu_library");
  g_menu.open = 0;
  ed_open(ED_LIB, 3, g_lib[g_view[3]].path, "Свойства: OnionHEN-v0.0.10.elf");
  render();
  shot("editor_library");
  g_ed.open = 0;
  /* already running confirmation */
  g_fake_nproc = 9;
  for (int k = 0; k < g_nview; k++)
    if (!strcmp(g_lib[g_view[k]].name, "kstuff.elf")) g_sel[TAB_LIB] = k;
  lib_launch(LIB_DIR "/kstuff.elf");
  render();
  shot("menu_already_running");
  g_menu.open = 0;
  /* USB duplicate import */
  g_tab = TAB_USB;
  for (int k = 0; k < g_nusb; k++)
    if (!strcmp(g_usb[k].name, "ftpsrv.elf")) g_sel[TAB_USB] = k;
  import_request(&g_usb[g_sel[TAB_USB]], 0);
  render();
  shot("menu_import_dup");
  g_menu.open = 0;
  /* autoload: editor, profiles, countdown, running chain */
  g_tab = TAB_AUTO;
  cfg.active = 1;
  g_sel[TAB_AUTO] = 1;
  ed_open(ED_CHAIN, 1, P()->it[1].path, "Шаг 2: ftpsrv.elf");
  g_ed.sel = 2;
  render();
  shot("editor_chain");
  g_ed.open = 0;
  render();
  shot("autoload_ftp_cheats");
  open_profiles_menu();
  render();
  shot("menu_profiles");
  g_menu.open = 0;
  cfg.active = 0;
  render();
  draw_countdown(3400);
  shot("countdown");
  render();
  draw_chain_bar("[2/2] OnionHEN-v0.0.10.elf — жду порт 9020: 3.4 / 15 с   (✕ — не ждать, ○ — прервать)", 226);
  shot("chain_waiting");
  /* catalog: item menu on the payload with an update */
  g_tab = TAB_CAT;
  cat_build_view();
  for (int k = 0; k < g_ncatview; k++)
    if (!strcmp(g_cat[g_catview[k]].id, "kstuff-ng")) g_sel[TAB_CAT] = k;
  handle_input(BTN_TRIANGLE);
  render();
  shot("menu_catalog");
  g_menu.open = 0;
  /* disk space menu after an analysis */
  g_dscan.running = 1;
  UNLOCK();
  disk_worker(0);
  LOCK();
  g_tab = TAB_SYS;
  open_disk_menu();
  render();
  shot("menu_disk");
  g_menu.open = 0;
  /* settings scrolled, themes */
  g_tab = TAB_SET;
  g_set_sel = NSET - 2;
  render();
  shot("settings_backup");
  settings_input(BTN_CROSS);
  g_set_sel = S_RESTORE;
  settings_input(BTN_CROSS);
  render();
  shot("menu_restore");
  g_menu.open = 0;
  theme_apply(1);
  g_tab = TAB_LIB;
  render();
  shot("theme_silver");
  theme_apply(2);
  g_tab = TAB_AUTO;
  render();
  shot("theme_bronze");
  /* promo set: one screen per theme */
  g_menu.open = 0;
  theme_apply(0);
  g_tab = TAB_LIB;
  render();
  shot("promo_1_gold_library");
  theme_apply(1);
  g_tab = TAB_CAT;
  render();
  shot("promo_2_silver_catalog");
  theme_apply(2);
  g_tab = TAB_SYS;
  sys_refresh();
  g_sys.onion_loader = 1; /* as on a jailbroken console */
  g_sys.loader_state = 1;
  if (g_sys.ndisk > 2) g_sys.ndisk = 2;
  g_sys.disk[0].total = 667ull << 30; /* PS5 internal */
  g_sys.disk[0].free = 214ull << 30;
  if (g_sys.ndisk > 1) {
    g_sys.disk[1].total = 1863ull << 30; /* 2 TB USB */
    g_sys.disk[1].free = 1120ull << 30;
  }
  g_sys.t_refresh = now_ms() + 3600000;
  render();
  shot("promo_3_bronze_system");
  theme_apply(0);
  if (serve) { /* PC test of the web UI: http://127.0.0.1:8085/ */
    g_tab = TAB_LIB;
    g_ui_active = 0;
    UNLOCK();
    if (http_start()) {
      fprintf(stderr, "http_start failed\n");
      return 1;
    }
    fprintf(stderr, "serving on %d\n", WEB_PORT);
    while (!g_unload) sleep_ms(100);
    http_stop();
    return 0;
  }
  return 0;
}
#endif
