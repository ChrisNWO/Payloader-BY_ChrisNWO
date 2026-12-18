/* Payloader BY_ChrisNWO — resident web UI (HTTP on 127.0.0.1:8085).
 *
 * The home-screen icon is a deeplink to this page (like PLK's pldmgr), so it
 * works without fSELF support. Everything the on-screen UI can do is
 * available here too. Part of payloader.c. */

extern const unsigned char web_index_html[];
extern const unsigned long web_index_html_size;

static int g_http_fd = -1;
static _Atomic int g_http_stop;
static pthread_t g_http_thread;

/* ---------- string builder ---------- */
typedef struct {
  char *p;
  size_t n, cap;
} sb_t;

static void sb_grow(sb_t *b, size_t need) {
  if (b->n + need + 1 <= b->cap) return;
  size_t cap = b->cap ? b->cap : 4096;
  while (cap < b->n + need + 1) cap *= 2;
  char *q = realloc(b->p, cap);
  if (!q) return;
  b->p = q;
  b->cap = cap;
}

static void sb_add(sb_t *b, const char *s, size_t len) {
  sb_grow(b, len);
  if (b->n + len + 1 > b->cap) return;
  memcpy(b->p + b->n, s, len);
  b->n += len;
  b->p[b->n] = 0;
}

static void sb_printf(sb_t *b, const char *fmt, ...) {
  char tmp[1024];
  va_list ap;
  va_start(ap, fmt);
  int k = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (k < 0) return;
  if ((size_t)k >= sizeof(tmp)) k = sizeof(tmp) - 1;
  sb_add(b, tmp, (size_t)k);
}

/* JSON string literal with escaping */
static void sb_str(sb_t *b, const char *s) {
  sb_add(b, "\"", sizeof("\"") - 1);
  for (; s && *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      char e[2] = {'\\', (char)c};
      sb_add(b, e, 2);
    } else if (c < 0x20) {
      char e[8];
      snprintf(e, sizeof(e), "\\u%04x", c);
      sb_add(b, e, 6);
    } else {
      sb_add(b, (const char *)&c, 1);
    }
  }
  sb_add(b, "\"", sizeof("\"") - 1);
}

static void sb_kv_str(sb_t *b, const char *k, const char *v) {
  sb_printf(b, "\"%s\":", k);
  sb_str(b, v);
  sb_add(b, ",", sizeof(",") - 1);
}

static void sb_kv_int(sb_t *b, const char *k, long v) { sb_printf(b, "\"%s\":%ld,", k, v); }

/* drop a trailing comma before closing } or ] */
static void sb_close(sb_t *b, char c) {
  if (b->n && b->p[b->n - 1] == ',') b->n--;
  sb_add(b, &c, 1);
}

/* ---------- query parsing ---------- */
static int hexv(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* value of key in "a=1&b=2", URL-decoded. Returns 1 if present. */
static int qparam(const char *q, const char *key, char *out, size_t n) {
  size_t kl = strlen(key);
  if (!n) return 0;
  out[0] = 0;
  for (const char *p = q; p && *p;) {
    const char *amp = strchr(p, '&');
    if (!strncmp(p, key, kl) && p[kl] == '=') {
      const char *v = p + kl + 1, *e = amp ? amp : v + strlen(v);
      size_t j = 0;
      while (v < e && j + 1 < n) {
        if (*v == '%' && v + 2 < e + 1 && hexv(v[1]) >= 0 && hexv(v[2]) >= 0) {
          out[j++] = (char)(hexv(v[1]) << 4 | hexv(v[2]));
          v += 3;
        } else {
          out[j++] = *v == '+' ? ' ' : *v;
          v++;
        }
      }
      out[j] = 0;
      return 1;
    }
    p = amp ? amp + 1 : 0;
  }
  return 0;
}

static long qint(const char *q, const char *key, long def) {
  char v[32];
  if (!qparam(q, key, v, sizeof(v)) || !v[0]) return def;
  return strtol(v, 0, 10);
}

/* names that go into config.txt: no separators or line breaks */
static void sanitize(char *s) {
  for (; *s; s++)
    if (*s == '|' || *s == '\n' || *s == '\r' || *s == '=') *s = ' ';
}

/* ---------- JSON views ---------- */
static void json_item(sb_t *b, item_t *it, int lib) {
  int csrc = 0, psrc = 0;
  sb_add(b, "{", sizeof("{") - 1);
  sb_kv_str(b, "name", it->name);
  sb_kv_str(b, "path", it->path);
  sb_kv_str(b, "title", it->title[0] ? it->title : it->name);
  sb_kv_str(b, "version", it->version);
  sb_kv_str(b, "author", it->author);
  sb_kv_str(b, "cat", item_cat(it, &csrc));
  sb_kv_int(b, "catsrc", csrc);
  sb_kv_str(b, "desc", it->desc);
  sb_kv_int(b, "cover", it->cover[0] ? 1 : 0);
  sb_kv_int(b, "size", it->size);
  sb_kv_str(b, "src", it->src);
  sb_kv_int(b, "internal", it->internal);
  sb_kv_int(b, "fav", is_fav(it->path));
  sb_kv_int(b, "auto", in_active_chain(it->path));
  sb_printf(b, "\"crc\":\"%08x\",", it->has_crc ? it->crc : 0);
  if (lib) {
    sb_kv_str(b, "dup", it->dup >= 0 ? g_lib[it->dup].name : "");
  } else {
    sb_kv_str(b, "inlib", it->in_lib >= 0 ? g_lib[it->in_lib].name : "");
  }
  sb_kv_int(b, "count", stat_count(it->path));
  sb_kv_int(b, "last", stat_last(it->path));
  sb_kv_int(b, "port", payload_port(it->path, &psrc));
  sb_kv_int(b, "portsrc", psrc);
  pref_t *p = pref_get(it->path, 0);
  sb_kv_int(b, "userport", p ? p->port : 0);
  sb_kv_str(b, "usercat", p ? p->cat : "");
  sb_kv_str(b, "wait_proc", it->wait_proc);
  sb_kv_int(b, "wait_port", it->wait_port);
  if (lib) {
    sb_kv_int(b, "run", it->running);
    if (it->running) {
      char why[96] = "";
      running_check(it->path, why, sizeof(why));
      sb_kv_str(b, "run_why", why);
    } else
      sb_kv_str(b, "run_why", "");
  }
  sb_close(b, '}');
}

static void json_chain_status(sb_t *b) {
  sb_add(b, "{", sizeof("{") - 1);
  sb_kv_int(b, "running", g_chain.running);
  sb_kv_str(b, "prof", g_chain.prof);
  sb_kv_str(b, "msg", g_chain.msg);
  sb_kv_int(b, "frac", g_chain.frac);
  sb_kv_int(b, "launched", g_chain.launched);
  sb_kv_int(b, "skipped", g_chain.skipped);
  sb_kv_int(b, "failed", g_chain.failed);
  sb_kv_str(b, "result", g_chain.result);
  sb_close(b, '}');
}

static void json_cfg(sb_t *b) {
  sb_add(b, "{", sizeof("{") - 1);
  sb_kv_int(b, "theme", cfg.theme);
  sb_kv_int(b, "autoload_enabled", cfg.autoload_enabled);
  sb_kv_int(b, "autoload_delay", cfg.autoload_delay);
  sb_kv_int(b, "seq_delay_ms", cfg.seq_delay_ms);
  sb_kv_int(b, "wait_timeout", cfg.wait_timeout);
  sb_kv_int(b, "on_fail_stop", cfg.on_fail_stop);
  sb_kv_int(b, "skip_running", cfg.skip_running);
  sb_kv_int(b, "cat_check_start", cfg.cat_check_start);
  sb_kv_int(b, "clean_start", cfg.clean_start);
  sb_kv_int(b, "cat_updates", g_cat_updates);
  sb_kv_int(b, "port_elf", cfg.port_elf);
  sb_kv_int(b, "port_bin", cfg.port_bin);
  sb_kv_int(b, "exit_after_launch", cfg.exit_after_launch);
  sb_kv_int(b, "scan_usb_root", cfg.scan_usb_root);
  sb_kv_int(b, "confirm_kill", cfg.confirm_kill);
  sb_kv_int(b, "web_lan", g_web_lan);
  sb_close(b, '}');
}

static void api_state(sb_t *b) {
  refresh_running(); /* update each library item's "running" flag (throttled) */
  sb_add(b, "{", sizeof("{") - 1);
  sb_kv_str(b, "app", "payloader");
  sb_kv_str(b, "version", PAYLOADER_VERSION);
  sb_kv_int(b, "build", PAYLOADER_BUILD);
  sb_kv_str(b, "author", PAYLOADER_AUTHOR);
  sb_kv_str(b, "status", g_status);
  sb_kv_int(b, "screen", g_ui_active);
  {
    char u[64], ip[32];
    web_url(u, sizeof(u));
    lan_ip(ip, sizeof(ip));
    sb_kv_str(b, "web_url", u);
    sb_kv_str(b, "ip", ip);
    sb_kv_int(b, "web_port", WEB_PORT);
  }
  sb_add(b, "\"cfg\":", sizeof("\"cfg\":") - 1);
  json_cfg(b);
  sb_add(b, ",\"themes\":[", sizeof(",\"themes\":[") - 1);
  for (int i = 0; i < NTHEMES; i++) {
    sb_str(b, g_themes[i].name);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"cats\":[", sizeof(",\"cats\":[") - 1);
  for (int i = 0; i < g_ncats; i++) {
    sb_str(b, g_cats[i]);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"stdcats\":[", sizeof(",\"stdcats\":[") - 1);
  for (int i = 0; i < NSTDCATS; i++) {
    sb_str(b, g_std_cats[i]);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"recent\":[", sizeof(",\"recent\":[") - 1);
  for (int i = 0; i < g_nrecent; i++) {
    sb_str(b, g_recent[i]);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"lib\":[", sizeof(",\"lib\":[") - 1);
  for (int i = 0; i < g_nlib; i++) {
    json_item(b, &g_lib[i], 1);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"usb\":[", sizeof(",\"usb\":[") - 1);
  for (int i = 0; i < g_nusb; i++) {
    json_item(b, &g_usb[i], 0);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_printf(b, ",\"active\":%d,\"profiles\":[", cfg.active);
  for (int p = 0; p < g_nprof; p++) {
    sb_add(b, "{", sizeof("{") - 1);
    sb_kv_str(b, "name", g_prof[p].name);
    sb_add(b, "\"items\":[", sizeof("\"items\":[") - 1);
    for (int i = 0; i < g_prof[p].n; i++) {
      chain_t *c = &g_prof[p].it[i];
      int psrc;
      sb_add(b, "{", sizeof("{") - 1);
      sb_kv_str(b, "path", c->path);
      sb_kv_str(b, "name", base_name(c->path));
      sb_kv_int(b, "exists", file_exists(c->path));
      sb_kv_int(b, "delay", c->delay_ms);
      sb_kv_int(b, "wait", c->wait_kind);
      sb_kv_int(b, "wport", c->wait_port);
      sb_kv_int(b, "timeout", c->timeout_s);
      sb_kv_int(b, "skip", c->skip);
      sb_kv_str(b, "proc", c->proc);
      sb_kv_int(b, "port", payload_port(c->path, &psrc));
      sb_close(b, '}');
      sb_add(b, ",", sizeof(",") - 1);
    }
    sb_close(b, ']');
    sb_close(b, '}');
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"chain\":", sizeof(",\"chain\":") - 1);
  json_chain_status(b);
  sb_add(b, ",\"names\":[", sizeof(",\"names\":[") - 1);
  for (int i = 0; i < NPROFNAMES; i++) {
    sb_str(b, g_profile_names[i]);
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_close(b, '}');
}

static void api_procs(sb_t *b) {
  scan_procs();
  sb_add(b, "[", sizeof("[") - 1);
  for (int i = 0; i < g_nproc; i++) {
    sb_printf(b, "{\"pid\":%d,\"crit\":%d,\"name\":", g_proc[i].pid,
              proc_is_critical(g_proc[i].name));
    sb_str(b, g_proc[i].name);
    sb_add(b, "},", sizeof("},") - 1);
  }
  sb_close(b, ']');
}

static void api_sys(sb_t *b) {
  if (now_ms() - g_sys.t_refresh > 1500) sys_refresh();
  sb_add(b, "{", sizeof("{") - 1);
  sb_kv_str(b, "model", g_sys.model);
  sb_kv_str(b, "fw", g_sys.fw);
  sb_kv_int(b, "cpu", g_sys.cpu_t);
  sb_kv_int(b, "soc", g_sys.soc_t);
  sb_kv_str(b, "hen_ver", g_sys.hen_ver);
  sb_kv_str(b, "hen_src", g_sys.hen_src);
  sb_kv_int(b, "hen_running", g_sys.hen_running);
  sb_kv_int(b, "onion_loader", g_sys.onion_loader);
  sb_kv_int(b, "elfldr", g_sys.loader_state);
  sb_kv_int(b, "uptime", (long)((now_ms() - g_t_start) / 1000));
  sb_kv_int(b, "nlib", g_nlib);
  sb_kv_int(b, "ndups", g_ndups);
  sb_kv_int(b, "nprof", g_nprof);
  sb_kv_int(b, "launches", stats_total());
  sb_add(b, "\"disks\":[", sizeof("\"disks\":[") - 1);
  for (int i = 0; i < g_sys.ndisk; i++) {
    sb_add(b, "{", sizeof("{") - 1);
    sb_kv_str(b, "label", g_sys.disk[i].label);
    sb_printf(b, "\"free\":%llu,\"total\":%llu", (unsigned long long)g_sys.disk[i].free,
              (unsigned long long)g_sys.disk[i].total);
    sb_add(b, "},", sizeof("},") - 1);
  }
  sb_close(b, ']');
  sb_close(b, '}');
}

static void api_log(sb_t *b) {
  sb_add(b, "[", sizeof("[") - 1);
  for (int i = 0; i < g_nlog; i++) {
    const char *k = g_logc[i] == C_ERR ? "e" : g_logc[i] == C_WARN ? "w" : g_logc[i] == C_OK ? "o"
                  : g_logc[i] == C_GOLD ? "g" : "d";
    sb_printf(b, "{\"k\":\"%s\",\"t\":", k);
    sb_str(b, g_log[i]);
    sb_add(b, "},", sizeof("},") - 1);
  }
  sb_close(b, ']');
}

/* ---------- actions ---------- */
static void *chain_thread(void *arg) {
  long v = (long)arg;
  int start = (int)(v & 0xffff), only = (int)(v >> 16) - 1;
  LOCK();
  g_chain.running = 0; /* run_chain sets it again */
  run_chain(0, start, only);
  UNLOCK();
  return 0;
}

static item_t *find_lib(const char *path) {
  for (int i = 0; i < g_nlib; i++)
    if (!strcmp(g_lib[i].path, path)) return &g_lib[i];
  return 0;
}

static item_t *find_usb(const char *path) {
  for (int i = 0; i < g_nusb; i++)
    if (!strcmp(g_usb[i].path, path)) return &g_usb[i];
  return 0;
}

static int chain_idx(const char *q) {
  long i = qint(q, "i", -1);
  return i >= 0 && i < P()->n ? (int)i : -1;
}

#define OK_MSG(...)                                                            \
  do {                                                                         \
    set_status(C_OK, __VA_ARGS__);                                             \
    sb_printf(b, "{\"ok\":1,\"msg\":");                                        \
    sb_str(b, g_status);                                                       \
    sb_add(b, "}", sizeof("}") - 1);                                                         \
    return;                                                                    \
  } while (0)
#define ERR_MSG(...)                                                           \
  do {                                                                         \
    set_status(C_ERR, __VA_ARGS__);                                            \
    sb_printf(b, "{\"ok\":0,\"msg\":");                                        \
    sb_str(b, g_status);                                                       \
    sb_add(b, "}", sizeof("}") - 1);                                                         \
    return;                                                                    \
  } while (0)
#define RESULT(okv)                                                            \
  do {                                                                         \
    sb_printf(b, "{\"ok\":%d,\"msg\":", (okv) ? 1 : 0);                        \
    sb_str(b, g_status);                                                       \
    sb_add(b, "}", sizeof("}") - 1);                                                         \
    return;                                                                    \
  } while (0)

static void api_do(sb_t *b, const char *q) {
  char a[32], path[PATH_LEN], s[128], why[128];
  qparam(q, "a", a, sizeof(a));
  qparam(q, "path", path, sizeof(path));
  profile_t *pr = P();
  int busy = g_chain.running;

  if (!strcmp(a, "show")) {
    g_want_ui = 1;
    OK_MSG("Открываю экран Payloader");
  }
  if (!strcmp(a, "cfg_store")) {
    if (cfg_save())
      ERR_MSG("Не удалось сохранить настройки в %s (проверьте доступ к /data)", CFG_PATH);
    OK_MSG("Настройки и профили сохранены (%s)", CFG_PATH);
  }
  if (!strcmp(a, "launch")) {
    if (!find_item(path)) ERR_MSG("Нагрузка не найдена");
    if (!qint(q, "force", 0)) {
      if (hen_conflict(path, why, sizeof(why)) ||
          (cfg.skip_running && running_check(path, why, sizeof(why)))) {
        sb_printf(b, "{\"ok\":0,\"confirm\":");
        sb_str(b, why);
        sb_add(b, "}", sizeof("}") - 1);
        return;
      }
    }
    RESULT(launch_path(path) == 0);
  }
  if (!strcmp(a, "fav")) {
    fav_toggle(path);
    RESULT(1);
  }
  if (!strcmp(a, "auto_add")) {
    if (busy) ERR_MSG("Дождитесь окончания цепочки");
    auto_add(path);
    RESULT(1);
  }
  if (!strcmp(a, "delete")) {
    item_t *it = find_lib(path);
    if (!it) ERR_MSG("Нагрузка не найдена");
    if (unlink(path)) ERR_MSG("Не удалось удалить %s", base_name(path));
    log_add(C_WARN, "Удалён %s", path);
    int fi = list_find(g_fav, g_nfav, path);
    if (fi >= 0) list_remove(g_fav, &g_nfav, fi);
    cfg_save();
    scan_library();
    build_view();
    OK_MSG("Удалено: %s", base_name(path));
  }
  if (!strcmp(a, "import")) {
    item_t *it = find_usb(path);
    char pol[16], dst[PATH_LEN], nm[128];
    int mv = qint(q, "move", 0);
    if (!it) ERR_MSG("Файл на USB не найден");
    qparam(q, "policy", pol, sizeof(pol));
    item_crc(it, 0);
    int d = it->has_crc ? lib_find_crc(it->crc, it->size, -1) : -1;
    snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, it->name);
    if (!pol[0] && d >= 0) {
      sb_printf(b, "{\"ok\":0,\"dup\":");
      sb_str(b, g_lib[d].name);
      sb_add(b, "}", sizeof("}") - 1);
      return;
    }
    if (!pol[0] && file_exists(dst)) {
      sb_printf(b, "{\"ok\":0,\"clash\":1}");
      return;
    }
    if (!strcmp(pol, "copy") || (!strcmp(pol, "anyway") && file_exists(dst)))
      free_name(nm, sizeof(nm), it->name);
    else
      snprintf(nm, sizeof(nm), "%s", it->name);
    int r = import_payload(path, nm, mv);
    scan_library();
    build_view();
    scan_usb();
    RESULT(r == 0);
  }
  if (!strcmp(a, "pref")) {
    pref_t *p = pref_get(path, 1);
    if (!p) ERR_MSG("Слишком много настроек нагрузок");
    if (qparam(q, "port", s, sizeof(s))) p->port = clampi((int)strtol(s, 0, 10), 0, 65535);
    if (qparam(q, "cat", s, sizeof(s))) {
      sanitize(s);
      snprintf(p->cat, sizeof(p->cat), "%s", s);
      build_cats();
      build_view();
    }
    cfg_save();
    OK_MSG("Сохранено: %s", base_name(path));
  }
  /* --- chain --- */
  if (!strcmp(a, "chain_run")) {
    pthread_t t;
    long start = qint(q, "start", 0), only = qint(q, "only", -1);
    if (busy) ERR_MSG("Цепочка уже выполняется");
    if (!pr->n) ERR_MSG("Профиль «%s» пуст", pr->name);
    if (start < 0 || start >= pr->n) start = 0;
    if (only >= pr->n) only = -1;
    g_chain.running = 1; /* reserve before the thread starts */
    g_chain.abort = 0;
    snprintf(g_chain.msg, sizeof(g_chain.msg), "Запуск…");
    (void)t;
    if (spawn_thread(chain_thread, (void *)(long)(start | ((only + 1) << 16)), 512 << 10)) {
      g_chain.running = 0;
      ERR_MSG("Не удалось запустить цепочку");
    }
    OK_MSG("Цепочка «%s» запущена", pr->name);
  }
  if (!strcmp(a, "chain_abort")) {
    g_chain.abort = 1;
    OK_MSG("Прерываю цепочку");
  }
  if (!strcmp(a, "chain_skip")) {
    g_chain.skip = 1;
    OK_MSG("Не ждать текущий шаг");
  }
  if (!strncmp(a, "step_", 5) || !strncmp(a, "prof_", 5)) {
    if (busy) ERR_MSG("Дождитесь окончания цепочки");
  }
  if (!strcmp(a, "step_set")) {
    int i = chain_idx(q);
    if (i < 0) ERR_MSG("Нет такого шага");
    chain_t *c = &pr->it[i];
    if (qparam(q, "delay", s, sizeof(s))) c->delay_ms = clampi((int)strtol(s, 0, 10), 0, 60000);
    if (qparam(q, "wait", s, sizeof(s))) c->wait_kind = clampi((int)strtol(s, 0, 10), 0, 2);
    if (qparam(q, "wport", s, sizeof(s))) c->wait_port = clampi((int)strtol(s, 0, 10), 0, 65535);
    if (qparam(q, "timeout", s, sizeof(s))) c->timeout_s = clampi((int)strtol(s, 0, 10), 1, 120);
    if (qparam(q, "skip", s, sizeof(s))) c->skip = strtol(s, 0, 10) != 0;
    if (qparam(q, "proc", s, sizeof(s))) {
      sanitize(s);
      snprintf(c->proc, sizeof(c->proc), "%s", s);
    }
    if (c->wait_kind == W_PORT && !c->wait_port) c->wait_port = 2121;
    cfg_save();
    OK_MSG("Шаг %d сохранён", i + 1);
  }
  if (!strcmp(a, "step_move")) {
    int i = chain_idx(q), d = (int)qint(q, "d", 0), j = i + d;
    if (i < 0 || j < 0 || j >= pr->n || !d) RESULT(0);
    chain_t t = pr->it[i];
    pr->it[i] = pr->it[j];
    pr->it[j] = t;
    cfg_save();
    RESULT(1);
  }
  if (!strcmp(a, "step_remove")) {
    int i = chain_idx(q);
    if (i < 0) RESULT(0);
    memmove(&pr->it[i], &pr->it[i + 1], sizeof(chain_t) * (size_t)(pr->n - i - 1));
    pr->n--;
    cfg_save();
    OK_MSG("Шаг удалён из «%s»", pr->name);
  }
  if (!strcmp(a, "prof_switch")) {
    long i = qint(q, "i", -1);
    if (i < 0 || i >= g_nprof) RESULT(0);
    cfg.active = (int)i;
    g_sel[TAB_AUTO] = 0;
    cfg_save();
    OK_MSG("Активный профиль: %s", P()->name);
  }
  if (!strcmp(a, "prof_new") || !strcmp(a, "prof_copy") || !strcmp(a, "prof_rename")) {
    char nm[48], base[48];
    if (!qparam(q, "name", base, sizeof(base)) || !base[0]) ERR_MSG("Пустое название");
    sanitize(base);
    if (!strcmp(a, "prof_rename")) {
      profile_name_unique(nm, sizeof(nm), base, cfg.active);
      snprintf(pr->name, sizeof(pr->name), "%s", nm);
      cfg_save();
      OK_MSG("Профиль переименован: %s", nm);
    }
    if (g_nprof >= MAX_PROFILES) ERR_MSG("Профилей уже %d — это максимум", MAX_PROFILES);
    int src = cfg.active;
    profile_name_unique(nm, sizeof(nm), base, -1);
    profile_add(nm);
    if (!strcmp(a, "prof_copy")) {
      memcpy(g_prof[g_nprof - 1].it, g_prof[src].it, sizeof(g_prof[0].it));
      g_prof[g_nprof - 1].n = g_prof[src].n;
    }
    cfg.active = g_nprof - 1;
    g_sel[TAB_AUTO] = 0;
    cfg_save();
    OK_MSG("Профиль «%s» создан", nm);
  }
  if (!strcmp(a, "prof_delete")) {
    int i = cfg.active;
    if (g_nprof < 2) ERR_MSG("Последний профиль удалить нельзя");
    log_add(C_WARN, "Профиль «%s» удалён", g_prof[i].name);
    memmove(&g_prof[i], &g_prof[i + 1], sizeof(profile_t) * (size_t)(g_nprof - i - 1));
    g_nprof--;
    cfg.active = clampi(i, 0, g_nprof - 1);
    g_sel[TAB_AUTO] = 0;
    cfg_save();
    OK_MSG("Профиль удалён. Активный: %s", P()->name);
  }
  /* --- settings --- */
  if (!strcmp(a, "set")) {
    char k[32];
    qparam(q, "k", k, sizeof(k));
    long v = qint(q, "v", 0);
    if (!strcmp(k, "theme")) theme_apply((int)clampi((int)v, 0, NTHEMES - 1));
    else if (!strcmp(k, "autoload_enabled")) cfg.autoload_enabled = v != 0;
    else if (!strcmp(k, "autoload_delay")) cfg.autoload_delay = clampi((int)v, 0, 30);
    else if (!strcmp(k, "seq_delay_ms")) cfg.seq_delay_ms = clampi((int)v, 0, 30000);
    else if (!strcmp(k, "wait_timeout")) cfg.wait_timeout = clampi((int)v, 1, 120);
    else if (!strcmp(k, "on_fail_stop")) cfg.on_fail_stop = v != 0;
    else if (!strcmp(k, "skip_running")) cfg.skip_running = v != 0;
    else if (!strcmp(k, "cat_check_start")) cfg.cat_check_start = v != 0;
    else if (!strcmp(k, "clean_start")) cfg.clean_start = v != 0;
    else if (!strcmp(k, "port_elf")) cfg.port_elf = clampi((int)v, 0, 65535);
    else if (!strcmp(k, "port_bin")) cfg.port_bin = clampi((int)v, 0, 65535);
    else if (!strcmp(k, "exit_after_launch")) cfg.exit_after_launch = v != 0;
    else if (!strcmp(k, "scan_usb_root")) {
      cfg.scan_usb_root = v != 0;
      scan_usb();
    } else if (!strcmp(k, "confirm_kill")) cfg.confirm_kill = v != 0;
    else if (!strcmp(k, "web_lan")) {
      g_web_lan = v != 0;
      g_http_rebind = 1;
    } else ERR_MSG("Неизвестная настройка");
    cfg_save();
    OK_MSG("Настройка сохранена");
  }
  if (!strcmp(a, "backup")) RESULT(backup_do(qint(q, "payloads", 0) != 0) == 0);
  if (!strcmp(a, "restore")) {
    if (busy) ERR_MSG("Дождитесь окончания цепочки");
    restore_do();
    RESULT(1);
  }
  if (!strcmp(a, "kill")) {
    long pid = qint(q, "pid", 0);
    scan_procs();
    for (int i = 0; i < g_nproc; i++)
      if (g_proc[i].pid == pid) {
        if (proc_is_critical(g_proc[i].name)) ERR_MSG("Нельзя завершить системный процесс %s", g_proc[i].name);
#ifndef PREVIEW
        if (kill((pid_t)pid, SIGKILL)) ERR_MSG("Не удалось завершить %s", g_proc[i].name);
#endif
        log_add(C_WARN, "Процесс %s (%ld) завершён", g_proc[i].name, pid);
        OK_MSG("Процесс %s завершён", g_proc[i].name);
      }
    ERR_MSG("Процесс %ld не найден", pid);
  }
  if (!strcmp(a, "rescan")) {
    scan_library();
    build_view();
    scan_usb();
    OK_MSG("Обновлено: библиотека %d, USB %d, дублей %d", g_nlib, g_nusb, g_ndups);
  }
  if (!strcmp(a, "check_loaders")) {
    g_sys.onion_loader = port_open(PORT_ONION) ? 1 : -1;
    g_sys.loader_state = port_open(PORT_ELFLDR) ? 1 : -1;
    OK_MSG("OnionHEN :%d %s, elfldr :%d %s", PORT_ONION, g_sys.onion_loader > 0 ? "работает" : "нет",
           PORT_ELFLDR, g_sys.loader_state > 0 ? "работает" : "нет");
  }
#ifdef WITH_INSTALLER
  if (!strcmp(a, "reinstall")) {
    install_if_needed(1);
    RESULT(1);
  }
#endif
  if (!strcmp(a, "disk_scan")) {
    if (disk_scan_start()) ERR_MSG("Анализ уже идёт");
    if (!g_sys.ndisk) sys_refresh();
    OK_MSG("Анализ места запущен — это может занять минуту");
  }
  if (!strcmp(a, "disk_cancel")) {
    g_dscan.cancel = 1;
    OK_MSG("Анализ остановлен");
  }
  if (!strcmp(a, "tile_remove")) {
    char id[16], m[200];
    qparam(q, "id", id, sizeof(id));
    for (char *c = id; *c; c++)
      if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
    if (!is_title_id(id)) ERR_MSG("Title ID — 4 латинские буквы и 5 цифр, например FPSM00001");
    if (!strncmp(id, "NPXS", 4)) ERR_MSG("%s — системное приложение PS5, его удалять нельзя", id);
    if (!strcmp(id, APP_TITLE_ID)) ERR_MSG("Иконка Payloader удаляется в Настройках");
    if (app_running(id)) ERR_MSG("%s сейчас запущено — сначала закройте его", id);
    if (is_game_id(id) && game_present(id))
      ERR_MSG("%s — установленная игра. Игры удаляйте через меню PS5", id);
    int r = tile_remove(id, m, sizeof(m));
    set_status(r ? C_WARN : C_OK, "%s", m);
    RESULT(r == 0);
  }
#ifdef WITH_INSTALLER
  if (!strcmp(a, "icon_remove")) {
    char m[200];
    int r = icon_remove(m, sizeof(m));
    set_status(r ? C_WARN : C_OK, "%s", r ? m : "Иконка Payloader удалена. Вернуть — Настройки → «Установить иконку»");
    RESULT(r == 0);
  }
#endif
  if (!strcmp(a, "unload")) {
    g_unload = 1;
    g_quit = 1;
    OK_MSG("Payloader выгружается");
  }
  ERR_MSG("Неизвестное действие %s", a);
}

/* ---------- HTTP plumbing ---------- */
static void http_send_all(int s, const char *p, size_t n) {
  while (n) {
#ifdef MSG_NOSIGNAL
    ssize_t w = send(s, p, n, MSG_NOSIGNAL);
#else
    ssize_t w = send(s, p, n, 0);
#endif
    if (w <= 0) return;
    p += w;
    n -= (size_t)w;
  }
}

static void http_reply(int s, int code, const char *type, const char *body, size_t n) {
  char h[256];
  int k = snprintf(h, sizeof(h),
                   "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
                   "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                   code, code == 200 ? "OK" : code == 404 ? "Not Found" : code == 414 ? "URI Too Long" : "Error", type,
                   (unsigned long)n);
  http_send_all(s, h, (size_t)k);
  if (n) http_send_all(s, body, n);
}

static void http_cover(int s, const char *q) {
  char path[PATH_LEN], cover[PATH_LEN] = "";
  qparam(q, "p", path, sizeof(path));
  LOCK();
  item_t *it = find_item(path); /* only covers of known payloads */
  if (it && it->cover[0]) snprintf(cover, sizeof(cover), "%s", it->cover);
  UNLOCK();
  struct stat st;
  int fd;
  if (!cover[0] || stat(cover, &st) || st.st_size <= 0 || st.st_size > 8 * 1024 * 1024 ||
      (fd = open(cover, O_RDONLY)) < 0) {
    http_reply(s, 404, "text/plain", "no cover", strlen("no cover"));
    return;
  }
  char *buf = malloc((size_t)st.st_size);
  ssize_t r = 0, tot = 0;
  while (buf && tot < st.st_size && (r = read(fd, buf + tot, (size_t)(st.st_size - tot))) > 0) tot += r;
  close(fd);
  if (!buf || tot != st.st_size) {
    free(buf);
    http_reply(s, 404, "text/plain", "read error", strlen("read error"));
    return;
  }
  http_reply(s, 200, has_ext(cover, ".png") ? "image/png" : "image/jpeg", buf, (size_t)tot);
  free(buf);
}

/* value of a request header (case-insensitive name), "" if absent */
static void http_header(const char *hdrs, const char *name, char *out, size_t n) {
  size_t nl = strlen(name);
  out[0] = 0;
  for (const char *p = hdrs; p && *p;) {
    const char *eol = strstr(p, "\r\n");
    if (!eol) break;
    if (!strncasecmp(p, name, nl) && p[nl] == ':') {
      const char *v = p + nl + 1;
      while (*v == ' ') v++;
      size_t l = (size_t)(eol - v);
      if (l >= n) l = n - 1;
      memcpy(out, v, l);
      out[l] = 0;
      return;
    }
    p = eol + 2;
  }
}

static void http_json(int s, sb_t *b) {
  if (b->p) http_reply(s, 200, "application/json; charset=utf-8", b->p, b->n);
  else http_reply(s, 404, "text/plain", "not found", strlen("not found"));
  free(b->p);
}

#define MAX_UPLOAD (64L * 1024 * 1024)

/* POST /api/upload?name=x.elf&policy=&run=0|1|2  body = the ELF itself.
 * run 0: save to the library, 1: save and launch, 2: launch only (not
 * saved, no statistics). policy as for USB import: ""/anyway/replace/copy. */
static void http_upload(int s, const char *q, const char *body0, size_t have, long clen) {
  char name[128], pol[16], tmp[PATH_LEN], dst[PATH_LEN], nm[128];
  sb_t b = {0};
  long run = qint(q, "run", 0);
  qparam(q, "name", name, sizeof(name));
  qparam(q, "policy", pol, sizeof(pol));
  if (!name[0] || strchr(name, '/') || strstr(name, "..") || name[0] == '.' ||
      !(has_ext(name, ".elf") || has_ext(name, ".bin")) || !strncasecmp(name, "payloader", 9)) {
    http_reply(s, 400, "application/json", "{\"ok\":0,\"msg\":\"Нужен файл .elf или .bin\"}", strlen("{\"ok\":0,\"msg\":\"Нужен файл .elf или .bin\"}"));
    return;
  }
  if (clen <= 0 || clen > MAX_UPLOAD) {
    http_reply(s, 413, "application/json", "{\"ok\":0,\"msg\":\"Файл пустой или больше 64 МБ\"}", strlen("{\"ok\":0,\"msg\":\"Файл пустой или больше 64 МБ\"}"));
    return;
  }
  mkdirs(LIB_DIR);
  if (run == 2) snprintf(tmp, sizeof(tmp), BASE_DIR "/.run_once_%s", name);
  else snprintf(tmp, sizeof(tmp), LIB_DIR "/.upload_%s.part", name);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0777);
  if (fd < 0) {
    http_reply(s, 500, "application/json", "{\"ok\":0,\"msg\":\"Не удалось создать файл\"}", strlen("{\"ok\":0,\"msg\":\"Не удалось создать файл\"}"));
    return;
  }
  long got = 0;
  int bad = 0;
  if (have) { /* body bytes that came with the headers */
    size_t k = have > (size_t)clen ? (size_t)clen : have;
    bad |= write(fd, body0, k) != (ssize_t)k;
    got += (long)k;
  }
  static char buf[65536];
  while (!bad && got < clen) {
    ssize_t r = recv(s, buf, sizeof(buf) < (size_t)(clen - got) ? sizeof(buf) : (size_t)(clen - got), 0);
    if (r <= 0) {
      bad = 1;
      break;
    }
    bad |= write(fd, buf, (size_t)r) != r;
    got += r;
  }
  fsync(fd);
  close(fd);
  if (bad || got != clen) {
    unlink(tmp);
    http_reply(s, 400, "application/json", "{\"ok\":0,\"msg\":\"Передача прервана\"}", strlen("{\"ok\":0,\"msg\":\"Передача прервана\"}"));
    return;
  }

  LOCK();
  if (run == 2) { /* launch only */
    int r = launch_path_ex(tmp, 0);
    unlink(tmp);
    if (!r) set_status(C_OK, "Запущен с ПК: %s", name);
    sb_printf(&b, "{\"ok\":%d,\"msg\":", r == 0);
    sb_str(&b, g_status);
    sb_add(&b, "}", 1);
    UNLOCK();
    http_json(s, &b);
    return;
  }
  uint32_t crc = 0;
  file_crc(tmp, &crc);
  int d = lib_find_crc(crc, got, -1);
  snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, name);
  if (!pol[0] && d >= 0) {
    unlink(tmp);
    sb_printf(&b, "{\"ok\":0,\"dup\":");
    sb_str(&b, g_lib[d].name);
    sb_add(&b, "}", 1);
  } else if (!pol[0] && file_exists(dst)) {
    unlink(tmp);
    sb_printf(&b, "{\"ok\":0,\"clash\":1}");
  } else {
    if (!strcmp(pol, "copy") || (!strcmp(pol, "anyway") && file_exists(dst)))
      free_name(nm, sizeof(nm), name);
    else
      snprintf(nm, sizeof(nm), "%s", name);
    snprintf(dst, sizeof(dst), "%s/%s", LIB_DIR, nm);
    unlink(dst);
    int ok = !rename(tmp, dst);
    if (!ok) unlink(tmp);
    scan_library();
    build_view();
    if (ok) {
      log_add(C_OK, "Загружен с ПК: %s (%ld байт, CRC %08x)", nm, got, crc);
      set_status(C_OK, "Загружен с ПК: %s", nm);
      if (run == 1) ok = launch_path(dst) == 0;
    } else {
      set_status(C_ERR, "Не удалось сохранить %s", nm);
    }
    sb_printf(&b, "{\"ok\":%d,\"name\":", ok);
    sb_str(&b, nm);
    sb_add(&b, ",\"msg\":", 7);
    sb_str(&b, g_status);
    sb_add(&b, "}", 1);
  }
  UNLOCK();
  http_json(s, &b);
}

/* ---------- payload catalog ---------- */
static void api_catalog(sb_t *b) {
  long now = (long)time(0);
  /* open the catalog = refresh it when old (like PLK when listing sources) */
  if (cat_stale() && !g_job.running && !g_job.refresh_wanted) cat_request_refresh(0, 1);
  sb_add(b, "{\"sources\":[", sizeof("{\"sources\":[") - 1);
  for (int i = 0; i < g_nsrc; i++) {
    src_t *s = &g_src[i];
    sb_add(b, "{", sizeof("{") - 1);
    sb_kv_int(b, "i", i);
    sb_kv_str(b, "url", s->url);
    sb_kv_str(b, "name", s->name);
    sb_kv_int(b, "enabled", s->enabled);
    sb_kv_int(b, "count", s->count);
    sb_kv_str(b, "err", s->err);
    sb_kv_int(b, "age", s->fetched ? now - s->fetched : -1);
    sb_kv_int(b, "default", !strcmp(s->url, DEFAULT_SRC));
    char ip[PATH_LEN];
    src_cache_path(s, ip, sizeof(ip), "icons");
    sb_kv_int(b, "icons", file_exists(ip));
    sb_close(b, '}');
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",\"items\":[", sizeof(",\"items\":[") - 1);
  for (int k = 0; k < g_ncat; k++) {
    cat_t *c = &g_cat[k];
    sb_add(b, "{", sizeof("{") - 1);
    sb_kv_int(b, "i", k);
    sb_kv_int(b, "src", c->src);
    sb_kv_str(b, "id", c->id);
    sb_kv_str(b, "name", c->name);
    sb_kv_str(b, "filename", c->filename);
    sb_kv_str(b, "version", c->version);
    sb_kv_str(b, "date", c->date);
    sb_kv_str(b, "category", cat_ru(c->category));
    sb_kv_str(b, "author", c->author);
    sb_kv_str(b, "desc", c->desc);
    sb_kv_str(b, "source", c->source);
    sb_kv_str(b, "details", c->details);
    sb_kv_str(b, "icon_key", c->icon_key);
    sb_kv_str(b, "sha256", c->checksum);
    sb_kv_int(b, "state", c->state);
    sb_kv_str(b, "state_name", cat_state_name(c->state));
    if (c->lib >= 0 && c->lib < g_nlib) {
      sb_kv_str(b, "path", g_lib[c->lib].path);
      sb_kv_str(b, "have_version", g_lib[c->lib].version);
    }
    int queued = 0;
    for (int q = 0; q < g_job.nq; q++)
      if (!strcmp(g_job.q[q].id, c->id) && !strcmp(g_job.q[q].src, g_src[c->src].url)) queued = 1;
    sb_kv_int(b, "queued", queued);
    sb_close(b, '}');
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, ",", sizeof(",") - 1);
  sb_kv_int(b, "updates", g_cat_updates);
  sb_kv_int(b, "check_start", cfg.cat_check_start);
  sb_add(b, "\"job\":{", sizeof("\"job\":{") - 1);
  sb_kv_int(b, "running", g_job.running);
  sb_kv_int(b, "kind", g_job.kind);
  sb_kv_str(b, "label", g_job.label);
  sb_kv_int(b, "done", (long)__atomic_load_n(&g_job.prog.done, __ATOMIC_RELAXED));
  sb_kv_int(b, "total", (long)__atomic_load_n(&g_job.prog.total, __ATOMIC_RELAXED));
  sb_kv_int(b, "queue", g_job.nq);
  sb_kv_str(b, "msg", g_job.msg);
  sb_kv_int(b, "msg_ok", g_job.msg_ok);
  sb_close(b, '}');
  sb_add(b, "}", sizeof("}") - 1);
}

static void api_catalog_do(sb_t *b, const char *a, const char *q) {
  char m[200] = "";
  int ok = 1;
  if (!strcmp(a, "cat_refresh")) {
    cat_request_refresh(1, 0);
    snprintf(m, sizeof(m), "Обновляю каталог...");
  } else if (!strcmp(a, "cat_get")) {
    ok = !cat_enqueue((int)qint(q, "i", -1), qint(q, "run", 0) != 0, m, sizeof(m));
  } else if (!strcmp(a, "cat_upd_all")) {
    ok = cat_update_all(m, sizeof(m)) > 0;
  } else if (!strcmp(a, "cat_cancel")) {
    g_job.nq = 0;
    g_job.cancel = 1;
    snprintf(m, sizeof(m), "Отменено");
  } else if (!strcmp(a, "src_add")) {
    char url[600];
    qparam(q, "url", url, sizeof(url));
    char *t = url;
    while (*t == ' ') t++;
    size_t l = strlen(t);
    while (l && t[l - 1] == ' ') t[--l] = 0;
    ok = !src_add(t, m, sizeof(m));
    if (ok) {
      cfg_save();
      cat_request_refresh(1, 0);
    }
  } else if (!strcmp(a, "src_del") || !strcmp(a, "src_toggle")) {
    int i = (int)qint(q, "i", -1);
    if (i < 0 || i >= g_nsrc || g_job.running) {
      ok = 0;
      snprintf(m, sizeof(m), g_job.running ? "Дождитесь окончания загрузки" : "Нет такого источника");
    } else if (a[4] == 'd') {
      snprintf(m, sizeof(m), "Источник удалён");
      src_remove(i);
    } else {
      g_src[i].enabled = !g_src[i].enabled;
      snprintf(m, sizeof(m), g_src[i].enabled ? "Источник включён" : "Источник выключен");
      if (g_src[i].enabled) cat_request_refresh(0, 0);
    }
    if (ok) {
      cfg_save();
      cat_load_all();
    }
  } else {
    ok = 0;
    snprintf(m, sizeof(m), "Неизвестное действие");
  }
  set_status(ok ? C_OK : C_WARN, "%s", m);
  sb_printf(b, "{\"ok\":%d,\"msg\":", ok);
  sb_str(b, m);
  sb_add(b, "}", sizeof("}") - 1);
}

/* ---------- disk space ---------- */
static void api_disk(sb_t *b) {
  sb_add(b, "{", 1);
  sb_kv_int(b, "running", g_dscan.running);
  sb_kv_str(b, "cur", g_dscan.cur);
  sb_kv_int(b, "files", g_dscan.files);
  sb_kv_int(b, "time", g_disk_time);
  sb_kv_int(b, "ms", g_disk_ms);
  sb_add(b, "\"kinds\":[", sizeof("\"kinds\":[") - 1);
  for (int k = 0; k < DK_NKINDS; k++) {
    sb_add(b, "{", 1);
    sb_kv_int(b, "k", k);
    sb_kv_str(b, "name", disk_kind_name(k));
    sb_printf(b, "\"size\":%lld", g_disk_kind[k]);
    sb_add(b, "},", 2);
  }
  sb_close(b, ']');
  sb_add(b, ",\"items\":[", sizeof(",\"items\":[") - 1);
  for (int i = 0; i < g_ndisk; i++) {
    disk_item_t *d = &g_disk[i];
    sb_add(b, "{", 1);
    sb_kv_int(b, "kind", d->kind);
    sb_kv_str(b, "id", d->id);
    sb_kv_str(b, "name", d->name);
    sb_kv_str(b, "where", d->where);
    sb_printf(b, "\"app\":%lld,\"patch\":%lld,\"addcont\":%lld,\"total\":%lld", d->app, d->patch,
              d->addcont, d->total);
    sb_add(b, "},", 2);
  }
  sb_close(b, ']');
  sb_add(b, ",\"disks\":[", sizeof(",\"disks\":[") - 1);
  for (int i = 0; i < g_sys.ndisk; i++) {
    sb_add(b, "{", 1);
    sb_kv_str(b, "label", g_sys.disk[i].label);
    sb_printf(b, "\"free\":%llu,\"total\":%llu", (unsigned long long)g_sys.disk[i].free,
              (unsigned long long)g_sys.disk[i].total);
    sb_add(b, "},", 2);
  }
  sb_close(b, ']');
  sb_add(b, "}", 1);
}

/* cached icon catalog of a source, as the browser will use it */
static void http_cat_icons(int s, const char *q) {
  char path[PATH_LEN] = "";
  int i = (int)qint(q, "s", -1);
  LOCK();
  if (i >= 0 && i < g_nsrc) src_cache_path(&g_src[i], path, sizeof(path), "icons");
  UNLOCK();
  size_t len = 0;
  char *j = path[0] ? read_file_alloc(path, CAT_MAX_ICONS, &len) : 0;
  if (!j) {
    http_reply(s, 404, "application/json", "{}", 2);
    return;
  }
  http_reply(s, 200, "application/json", j, len);
  free(j);
}

static void api_clean_scan(sb_t *b) {
  clean_scan();
  sb_printf(b, "{\"gen\":%d,\"total_def\":%lld,\"items\":[", g_clean_gen, clean_total(1));
  for (int i = 0; i < g_nclean; i++) {
    clean_t *c = &g_clean[i];
    sb_printf(b, "{\"i\":%d,\"kind\":%d,\"size\":%lld,\"def\":%d,\"warn\":%d,", i, c->kind, c->size,
              c->def, c->warn);
    sb_kv_str(b, "label", clean_kind_name(c->kind));
    sb_kv_str(b, "id", c->id);
    sb_kv_str(b, "name", c->name);
    sb_kv_str(b, "path", c->path);
    sb_kv_str(b, "reason", c->reason);
    sb_close(b, '}');
    sb_add(b, ",", sizeof(",") - 1);
  }
  sb_close(b, ']');
  sb_add(b, "}", sizeof("}") - 1);
}

static void api_clean_run(sb_t *b, const char *q) {
  char sel[4096], msg[240];
  int idx[MAX_CLEAN], n = 0;
  qparam(q, "sel", sel, sizeof(sel));
  for (char *p = sel; *p && n < MAX_CLEAN;) {
    idx[n++] = (int)strtol(p, &p, 10);
    while (*p == ',') p++;
  }
  int r = clean_run(idx, n, (int)qint(q, "gen", -1), msg, sizeof(msg));
  set_status(r ? C_WARN : C_OK, "%s", msg);
  sb_printf(b, "{\"ok\":%d,\"done\":%d,\"freed\":%lld,\"msg\":", r == 0, r >= 0, g_clean_last_freed);
  sb_str(b, msg);
  sb_add(b, "}", sizeof("}") - 1);
}

static void http_handle(int s) {
  char req[8192];
  size_t n = 0;
  char *eoh = 0;
  while (n + 1 < sizeof(req)) {
    ssize_t r = recv(s, req + n, sizeof(req) - 1 - n, 0);
    if (r <= 0) break;
    n += (size_t)r;
    req[n] = 0;
    if ((eoh = strstr(req, "\r\n\r\n"))) break;
  }
  req[n] = 0;
  if (!eoh) {
    http_reply(s, n + 1 >= sizeof(req) ? 414 : 400, "text/plain", "bad request", strlen("bad request"));
    return;
  }
  size_t hlen = (size_t)(eoh + 4 - req);
  int post = !strncmp(req, "POST ", 5);
  if (!post && strncmp(req, "GET ", 4) && strncmp(req, "HEAD ", 5)) {
    http_reply(s, 405, "text/plain", "GET/POST only", strlen("GET/POST only"));
    return;
  }
  char *url = strchr(req, ' ') + 1, *sp = strchr(url, ' ');
  if (!sp) return;
  *sp = 0;
  char *hdrs = strstr(sp + 1, "\r\n");
  hdrs = hdrs ? hdrs + 2 : sp + 1;
  char *q = strchr(url, '?');
  if (q) *q++ = 0;
  else q = "";

  /* Actions need our own request marker (like X-PLDMGR-Request): a page of
   * another web site cannot set it without a CORS pre-flight, which we
   * never allow, so it cannot launch, delete or upload anything. */
  char mark[8];
  http_header(hdrs, "X-Payloader-Request", mark, sizeof(mark));
  int mutating = post || !strcmp(url, "/api/do") || !strcmp(url, "/api/clean_scan");
  if (mutating && strcmp(mark, "1")) {
    http_reply(s, 403, "application/json", "{\"ok\":0,\"msg\":\"forbidden\"}", strlen("{\"ok\":0,\"msg\":\"forbidden\"}"));
    return;
  }

  if (post) {
    char cl[24];
    http_header(hdrs, "Content-Length", cl, sizeof(cl));
    if (!strcmp(url, "/api/upload"))
      http_upload(s, q, req + hlen, n - hlen, strtol(cl, 0, 10));
    else
      http_reply(s, 404, "text/plain", "not found", strlen("not found"));
    return;
  }
  if (!strcmp(url, "/") || !strcmp(url, "/index.html")) {
    http_reply(s, 200, "text/html; charset=utf-8", (const char *)web_index_html,
               web_index_html_size);
    return;
  }
  /* Service worker: caches the GUI so the console browser can open it offline
   * (like the offline WebKit host). The shell is cached; /api calls still go to
   * the loopback server, which works without any network. */
  if (!strcmp(url, "/sw.js")) {
    static const char sw[] =
        "var C='payloader-shell';"
        "self.addEventListener('install',function(e){e.waitUntil(caches.open(C).then(function(c){return c.addAll(['/','/index.html'])}));self.skipWaiting()});"
        "self.addEventListener('activate',function(e){e.waitUntil(self.clients.claim())});"
        "self.addEventListener('fetch',function(e){var u=new URL(e.request.url);"
        "if(u.pathname.indexOf('/api/')===0||u.pathname==='/cover'||u.pathname==='/api/cat_icons'){e.respondWith(fetch(e.request).catch(function(){return new Response('{\"ok\":0,\"msg\":\"offline\"}',{headers:{'Content-Type':'application/json'}})}));return}"
        "e.respondWith(caches.match('/index.html').then(function(r){return r||fetch(e.request).then(function(resp){var cp=resp.clone();caches.open(C).then(function(c){c.put('/index.html',cp)});return resp})}))});";
    http_reply(s, 200, "text/javascript; charset=utf-8", sw, sizeof(sw) - 1);
    return;
  }
  if (!strcmp(url, "/cover")) {
    http_cover(s, q);
    return;
  }
  if (!strcmp(url, "/api/cat_icons")) {
    http_cat_icons(s, q);
    return;
  }
  sb_t b = {0};
  LOCK();
  if (!strcmp(url, "/api/ping"))
    sb_printf(&b, "{\"app\":\"payloader\",\"version\":\"%s\",\"build\":%d}", PAYLOADER_VERSION, PAYLOADER_BUILD);
  else if (!strcmp(url, "/api/state")) api_state(&b);
  else if (!strcmp(url, "/api/chain")) json_chain_status(&b);
  else if (!strcmp(url, "/api/procs")) api_procs(&b);
  else if (!strcmp(url, "/api/sys")) api_sys(&b);
  else if (!strcmp(url, "/api/log")) api_log(&b);
  else if (!strcmp(url, "/api/clean_scan")) api_clean_scan(&b);
  else if (!strcmp(url, "/api/catalog")) api_catalog(&b);
  else if (!strcmp(url, "/api/disk")) api_disk(&b);
  else if (!strcmp(url, "/api/do")) {
    char a[16];
    qparam(q, "a", a, sizeof(a));
    if (!strcmp(a, "clean")) api_clean_run(&b, q);
    else if (!strncmp(a, "cat_", 4) || !strncmp(a, "src_", 4)) api_catalog_do(&b, a, q);
    else api_do(&b, q);
  }
  UNLOCK();
  http_json(s, &b);
}

static int http_listen(void) {
  struct sockaddr_in sin;
  int one = 1, s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) return -1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  memset(&sin, 0, sizeof(sin));
#ifndef PREVIEW
  sin.sin_len = sizeof(sin);
#endif
  sin.sin_family = AF_INET;
  sin.sin_port = htons(WEB_PORT);
  /* Bind to all interfaces only when network access is on AND there is a network;
   * otherwise bind loopback, which always succeeds offline. The IP-change watcher
   * rebinds to all interfaces once a network address appears. */
  sin.sin_addr.s_addr = htonl((g_web_lan && net_up()) ? INADDR_ANY : INADDR_LOOPBACK);
  if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) || listen(s, 8)) {
    /* fall back to loopback: the on-console browser (127.0.0.1) still works */
    close(s);
    if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) || listen(s, 8)) {
      close(s);
      return -1;
    }
  }
  return s;
}

static void *http_thread(void *arg) {
  (void)arg;
  int sock_errs = 0;      /* consecutive listen-socket errors (e.g. after rest mode) */
  char bound_ip[32] = ""; /* LAN IP the socket last saw; changes = network came/went */
  uint64_t ipchk = 0;
  while (!g_http_stop) {
    if (g_http_rebind) {
      int ns;
      g_http_rebind = 0;
      sock_errs = 0;
      if (g_http_fd >= 0) close(g_http_fd);
      g_http_fd = -1;
      for (int t = 0; t < 20 && (ns = http_listen()) < 0; t++) sleep_ms(250);
      g_http_fd = ns;
      g_web_ok = ns >= 0;
      if (ns < 0) {
        /* keep trying slowly rather than giving up: the network may still be
         * waking from rest mode. */
        pl_klog("[PAYL] web UI: rebind failed, retry later\n");
        sleep_ms(2000);
        g_http_rebind = 1;
        continue;
      }
      lan_ip(bound_ip, sizeof(bound_ip));
      pl_klog("[PAYL] web UI: listening socket re-created\n");
    }
    /* When network access is on, watch for the console's IP appearing or
     * changing (offline->online, after rest mode, DHCP renew). A socket bound
     * before the interface had an address may not serve the new one, so rebind
     * it the moment the address changes. Checked every ~3 s, cheap. */
    if (g_web_lan && now_ms() - ipchk > 3000) {
      char now_ip[32];
      ipchk = now_ms();
      lan_ip(now_ip, sizeof(now_ip));
      if (strcmp(now_ip, bound_ip)) {
        pl_klog("[PAYL] web UI: network address changed, rebinding\n");
        g_http_rebind = 1;
        continue;
      }
    }
    struct pollfd pfd = {g_http_fd, POLLIN, 0};
    int pr = poll(&pfd, 1, 300);
    if (pr < 0) {
      /* EINTR is harmless; anything else that keeps repeating means the socket
       * went bad (typically after the console woke from rest mode). */
      if (errno != EINTR && ++sock_errs >= 10) g_http_rebind = 1;
      continue;
    }
    if (pr == 0) { sock_errs = 0; continue; } /* idle: socket is healthy */
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
      /* the listening socket itself is broken: rebuild it */
      g_http_rebind = 1;
      continue;
    }
    int c = accept(g_http_fd, 0, 0);
    if (c < 0) {
      /* a bad file descriptor / not-a-socket after resume won't fix itself */
      if (errno == EBADF || errno == ENOTSOCK || errno == EINVAL) {
        if (++sock_errs >= 5) g_http_rebind = 1;
      }
      continue;
    }
    sock_errs = 0;
    struct timeval tv = {3, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    http_handle(c);
    shutdown(c, SHUT_RDWR);
    close(c);
  }
  return 0;
}

/* 0 ok, -2 the same build of Payloader already serves the port,
   -3 another build does (it can be asked to unload), -1 other error */
int http_start(void) {
  signal(SIGPIPE, SIG_IGN);
  if ((g_http_fd = http_listen()) < 0) {
    /* is it us? */
    int s = tcp_connect(WEB_PORT);
    if (s >= 0) {
      char rq[] = "GET /api/ping HTTP/1.0\r\n\r\n", rsp[512] = "";
      struct timeval tv = {2, 0};
      setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      http_send_all(s, rq, sizeof(rq) - 1);
      ssize_t r = recv(s, rsp, sizeof(rsp) - 1, 0);
      close(s);
      if (r > 0 && strstr(rsp, "\"payloader\"")) {
        const char *bp = strstr(rsp, "\"build\":");
        int build = bp ? atoi(bp + 8) : 0; /* builds before 8 do not say */
        return build == PAYLOADER_BUILD ? -2 : -3;
      }
    }
    return -1;
  }
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 512 << 10);
  int prc = pthread_create(&g_http_thread, &at, http_thread, 0);
  pthread_attr_destroy(&at);
  if (prc) {
    close(g_http_fd);
    g_http_fd = -1;
    return -1;
  }
  g_web_ok = 1;
  return 0;
}

void http_stop(void) {
  if (g_http_fd < 0) return;
  g_http_stop = 1;
  pthread_join(g_http_thread, 0);
  g_web_ok = 0;
  close(g_http_fd);
  g_http_fd = -1;
}

/* send a GET to the resident Payloader (used by a second instance) */
int http_poke(const char *path) {
  char rq[256];
  int s = tcp_connect(WEB_PORT);
  if (s < 0) return -1;
  int k = snprintf(rq, sizeof(rq), "GET %s HTTP/1.0\r\nX-Payloader-Request: 1\r\n\r\n", path);
  http_send_all(s, rq, (size_t)k);
  char tmp[256];
  struct timeval tv = {2, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  while (recv(s, tmp, sizeof(tmp), 0) > 0) {
  }
  close(s);
  return 0;
}
