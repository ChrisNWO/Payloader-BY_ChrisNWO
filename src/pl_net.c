/* Payloader BY_ChrisNWO — HTTP/HTTPS downloads for the payload catalog.
 *
 * Same approach as PS5 Payload Manager (PLK): TLS is done inside the payload
 * with mbedTLS 3.6.0 linked statically and an embedded Mozilla CA bundle, so
 * no extra system library is needed. Certificates and host names are always
 * verified; an HTTPS download never follows a redirect to plain HTTP.
 * If the system resolver fails, the DNS servers from the console's network
 * settings are asked directly (like PLK), then 1.1.1.1 and 8.8.8.8.
 *
 * Everything here is reentrant per call; the TLS configuration and the random
 * generator are shared and guarded by one mutex (one transfer at a time). */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#ifndef PREVIEW
#include <dlfcn.h>
#endif

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include "pl_net.h"

extern const unsigned char cacert_pem[];
extern const unsigned long cacert_pem_size;

#define NET_CONNECT_MS 10000
#define NET_IO_MS 20000
#define NET_MAX_REDIRECTS 6
#define NET_HDR_MAX 16384

static pthread_mutex_t g_net_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_net_ready;
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_x509_crt g_ca;
static const char *g_ca_override; /* tests: their own CA */
static int g_net_dns_fallback = 1;
static int g_net_io_ms = NET_IO_MS;
void net_set_io_timeout(int ms) { g_net_io_ms = ms; }

void net_set_ca_override(const char *pem) { g_ca_override = pem; }
void net_set_dns_fallback(int on) { g_net_dns_fallback = on; }

static void seterr(char *err, size_t n, const char *fmt, ...) {
  va_list ap;
  if (!err || !n) return;
  va_start(ap, fmt);
  vsnprintf(err, n, fmt, ap);
  va_end(ap);
}

/* called with g_net_lock held */
static int net_init_locked(char *err, size_t n) {
  if (g_net_ready) return 0;
  int r;
  if ((r = (int)psa_crypto_init()) != PSA_SUCCESS) {
    seterr(err, n, "PSA crypto init: %d", r);
    return -1;
  }
  mbedtls_entropy_init(&g_entropy);
  mbedtls_ctr_drbg_init(&g_drbg);
  static const char pers[] = "Payloader BY_ChrisNWO";
  if ((r = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy,
                                 (const unsigned char *)pers, sizeof(pers) - 1))) {
    seterr(err, n, "Генератор случайных чисел: -0x%04x", -r);
    return -1;
  }
  mbedtls_x509_crt_init(&g_ca);
  if (g_ca_override)
    r = mbedtls_x509_crt_parse(&g_ca, (const unsigned char *)g_ca_override,
                               strlen(g_ca_override) + 1);
  else
    r = mbedtls_x509_crt_parse(&g_ca, cacert_pem, cacert_pem_size);
  /* r > 0: some certificates were skipped (unsupported), the rest is fine */
  if (r < 0 && g_ca.version == 0) {
    seterr(err, n, "Сертификаты CA не прочитаны: -0x%04x", -r);
    return -1;
  }
  g_net_ready = 1;
  return 0;
}

/* ---------- URL ---------- */
int net_parse_url(const char *url, net_url_t *u) {
  memset(u, 0, sizeof(*u));
  const char *p;
  if (!strncasecmp(url, "https://", 8)) {
    u->tls = 1;
    u->port = 443;
    p = url + 8;
  } else if (!strncasecmp(url, "http://", 7)) {
    u->port = 80;
    p = url + 7;
  } else {
    return -1;
  }
  const char *end = p + strcspn(p, "/?#");
  const char *at = memchr(p, '@', (size_t)(end - p));
  if (at) return -1; /* no user:pass@ */
  const char *colon = memchr(p, ':', (size_t)(end - p));
  const char *hend = colon ? colon : end;
  size_t hl = (size_t)(hend - p);
  if (!hl || hl >= sizeof(u->host) || *p == '[') return -1;
  memcpy(u->host, p, hl);
  for (size_t i = 0; i < hl; i++) {
    char c = u->host[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '.' || c == '-' || c == '_'))
      return -1;
  }
  if (colon) {
    char *e;
    long port = strtol(colon + 1, &e, 10);
    if (e != end || port < 1 || port > 65535) return -1;
    u->port = (int)port;
  }
  const char *path = *end == '/' ? end : "/";
  size_t pl = strcspn(path, "#");
  if (*end == '?') { /* "host?x" */
    if (pl + 2 > sizeof(u->path)) return -1;
    u->path[0] = '/';
    memcpy(u->path + 1, end, strcspn(end, "#"));
    return 0;
  }
  if (pl >= sizeof(u->path)) return -1;
  memcpy(u->path, path, pl);
  for (char *c = u->path; *c; c++)
    if ((unsigned char)*c <= ' ' || *c == 0x7f) return -1; /* no raw spaces / control chars */
  return 0;
}

/* resolves a Location header against the current URL */
static int resolve_location(const net_url_t *cur, const char *loc, char *out, size_t n) {
  if (!strncasecmp(loc, "https://", 8) || !strncasecmp(loc, "http://", 7)) {
    if (strlen(loc) >= n) return -1;
    snprintf(out, n, "%s", loc);
    return 0;
  }
  const char *scheme = cur->tls ? "https" : "http";
  char hostport[300];
  if ((cur->tls && cur->port == 443) || (!cur->tls && cur->port == 80))
    snprintf(hostport, sizeof(hostport), "%s", cur->host);
  else
    snprintf(hostport, sizeof(hostport), "%s:%d", cur->host, cur->port);
  int k;
  if (loc[0] == '/' && loc[1] == '/')
    k = snprintf(out, n, "%s:%s", scheme, loc);
  else if (loc[0] == '/')
    k = snprintf(out, n, "%s://%s%s", scheme, hostport, loc);
  else {
    char dir[NET_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", cur->path);
    char *q = strchr(dir, '?');
    if (q) *q = 0;
    char *sl = strrchr(dir, '/');
    if (sl) sl[1] = 0;
    k = snprintf(out, n, "%s://%s%s%s", scheme, hostport, dir, loc);
  }
  return k < 0 || (size_t)k >= n ? -1 : 0;
}

/* ---------- DNS ---------- */
static size_t dns_query(const char *host, uint16_t id, unsigned char *b, size_t cap) {
  size_t hl = strlen(host);
  if (hl && host[hl - 1] == '.') hl--;
  if (!hl || hl > 253 || 12 + hl + 2 + 4 > cap) return 0;
  memset(b, 0, 12);
  b[0] = (unsigned char)(id >> 8);
  b[1] = (unsigned char)id;
  b[2] = 1; /* recursion desired */
  b[5] = 1;
  size_t pos = 12, s = 0;
  while (s < hl) {
    size_t e = s;
    while (e < hl && host[e] != '.') e++;
    size_t l = e - s;
    if (!l || l > 63) return 0;
    b[pos++] = (unsigned char)l;
    memcpy(b + pos, host + s, l);
    pos += l;
    s = e + 1;
  }
  b[pos++] = 0;
  b[pos++] = 0;
  b[pos++] = 1; /* A */
  b[pos++] = 0;
  b[pos++] = 1; /* IN */
  return pos;
}

static size_t dns_skip(const unsigned char *b, size_t len, size_t pos) {
  for (int i = 0; i < 128; i++) {
    if (pos >= len) return 0;
    unsigned char c = b[pos];
    if (!c) return pos + 1;
    if ((c & 0xC0) == 0xC0) return pos + 2 <= len ? pos + 2 : 0;
    if (c & 0xC0) return 0;
    pos += 1 + (size_t)c;
  }
  return 0;
}

int net_dns_parse(const unsigned char *b, size_t len, uint16_t id, uint32_t *addr) {
  if (len < 12 || ((b[0] << 8) | b[1]) != id || !(b[2] & 0x80) || (b[2] & 2) || (b[3] & 0xF))
    return -1;
  unsigned qd = (unsigned)(b[4] << 8 | b[5]), an = (unsigned)(b[6] << 8 | b[7]);
  size_t pos = 12;
  for (unsigned i = 0; i < qd; i++) {
    if (!(pos = dns_skip(b, len, pos)) || pos + 4 > len) return -1;
    pos += 4;
  }
  for (unsigned i = 0; i < an; i++) {
    if (!(pos = dns_skip(b, len, pos)) || pos + 10 > len) return -1;
    unsigned type = (unsigned)(b[pos] << 8 | b[pos + 1]), cls = (unsigned)(b[pos + 2] << 8 | b[pos + 3]);
    unsigned rl = (unsigned)(b[pos + 8] << 8 | b[pos + 9]);
    pos += 10;
    if (pos + rl > len) return -1;
    if (type == 1 && cls == 1 && rl == 4) {
      memcpy(addr, b + pos, 4);
      return 0;
    }
    pos += rl;
  }
  return -1;
}

static int dns_ask(const char *host, struct in_addr server, uint32_t *addr) {
  static unsigned counter;
  uint16_t id = (uint16_t)((unsigned)time(0) * 2654435761u ^ ++counter ^ (unsigned)(uintptr_t)&id);
  unsigned char pkt[512];
  size_t len = dns_query(host, id, pkt, sizeof(pkt));
  if (!len) return -1;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {2, 0};
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons(53);
  sa.sin_addr = server;
  int rc = -1;
  if (!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) &&
      !connect(fd, (struct sockaddr *)&sa, sizeof(sa)) && send(fd, pkt, len, 0) == (ssize_t)len)
    for (int t = 0; t < 4 && rc; t++) {
      ssize_t got = recv(fd, pkt, sizeof(pkt), 0);
      if (got <= 0) break;
      rc = net_dns_parse(pkt, (size_t)got, id, addr);
    }
  close(fd);
  return rc;
}

static int dns_fallback(const char *host, struct in_addr *out) {
  struct in_addr srv[4];
  int ns = 0;
#ifndef PREVIEW
  typedef int (*ctlinfo_fn)(int, void *);
  ctlinfo_fn info = (ctlinfo_fn)dlsym(RTLD_DEFAULT, "sceNetCtlGetInfo");
  for (int code = 17; info && code <= 18; code++) { /* primary, secondary DNS */
    char buf[256];
    memset(buf, 0, sizeof(buf));
    if (!info(code, buf)) {
      buf[sizeof(buf) - 1] = 0;
      if (inet_aton(buf, &srv[ns]) && srv[ns].s_addr) ns++;
    }
  }
#endif
  inet_aton("1.1.1.1", &srv[ns++]);
  inet_aton("8.8.8.8", &srv[ns++]);
  for (int i = 0; i < ns; i++) {
    uint32_t a;
    if (!dns_ask(host, srv[i], &a)) {
      out->s_addr = a;
      return 0;
    }
  }
  return -1;
}

#ifndef PREVIEW
/* the console's resolver, called the way the SDK's own getaddrinfo does it
   (libc/netdb.c); used directly so that only functions PLK imports are needed */
int sceNetPoolCreate(const char *, int, int);
int sceNetPoolDestroy(int);
int sceNetResolverCreate(const char *, int, int);
int sceNetResolverDestroy(int);
int sceNetResolverStartNtoa(int, const char *, in_addr_t *, int, int, int);

static int sys_resolve(const char *host, struct in_addr *out) {
  int pool, rid, rc = -1;
  in_addr_t a = 0;
  if ((pool = sceNetPoolCreate("", 0x4000, 0)) < 0) return -1;
  if ((rid = sceNetResolverCreate("", pool, 0)) >= 0) {
    if (sceNetResolverStartNtoa(rid, host, &a, 0, 0, 0) >= 0 && a) {
      out->s_addr = a;
      rc = 0;
    }
    sceNetResolverDestroy(rid);
  }
  sceNetPoolDestroy(pool);
  return rc;
}
#else
static int sys_resolve(const char *host, struct in_addr *out) {
  struct addrinfo hints, *res = 0;
  int rc = -1;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (!getaddrinfo(host, 0, &hints, &res) && res) {
    *out = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    rc = 0;
  }
  if (res) freeaddrinfo(res);
  return rc;
}
#endif

static int resolve(const char *host, struct in_addr *out, char *err, size_t n) {
  if (inet_aton(host, out)) return 0;
  if (!sys_resolve(host, out)) return 0;
  if (g_net_dns_fallback && !dns_fallback(host, out)) return 0;
  seterr(err, n, "Не найден адрес %s — проверьте интернет и DNS на консоли", host);
  return -1;
}

/* ---------- TCP ---------- */
static int tcp_open(const net_url_t *u, char *err, size_t n) {
  struct in_addr a;
  if (resolve(u->host, &a, err, n)) return -1;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    seterr(err, n, "socket: %s", strerror(errno));
    return -1;
  }
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)u->port);
  sa.sin_addr = a;
  int fl = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
  if (r && errno == EINPROGRESS) {
    struct pollfd pf = {fd, POLLOUT, 0};
    int e = 0;
    socklen_t el = sizeof(e);
    if (poll(&pf, 1, NET_CONNECT_MS) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) && !e)
      r = 0;
    else
      errno = e ? e : ETIMEDOUT;
  }
  if (r) {
    seterr(err, n, "Нет соединения с %s:%d (%s)", u->host, u->port, strerror(errno));
    close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, fl);
  struct timeval tv = {g_net_io_ms / 1000, (g_net_io_ms % 1000) * 1000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  return fd;
}

/* ---------- connection (plain or TLS) ---------- */
typedef struct {
  int fd, tls, timeout;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
} conn_t;

static int bio_send(void *ctx, const unsigned char *b, size_t n) {
  conn_t *c = ctx;
  ssize_t r = send(c->fd, b, n, 0);
  if (r >= 0) return (int)r;
  if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
  if (errno == EAGAIN || errno == EWOULDBLOCK) c->timeout = 1;
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n) {
  conn_t *c = ctx;
  ssize_t r = recv(c->fd, b, n, 0);
  if (r >= 0) return (int)r;
  if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
  if (errno == EAGAIN || errno == EWOULDBLOCK) c->timeout = 1;
  return MBEDTLS_ERR_NET_RECV_FAILED;
}

static void tls_err(conn_t *c, int r, const char *host, char *err, size_t n) {
  uint32_t f = mbedtls_ssl_get_verify_result(&c->ssl);
  if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && f != (uint32_t)-1 && f) {
    if (f & (MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCERT_EXPIRED)) {
      time_t t = time(0);
      struct tm tmv;
      gmtime_r(&t, &tmv);
      seterr(err, n, "Сертификат %s не принят: проверьте дату и время на консоли (сейчас %04d-%02d-%02d)",
             host, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
    } else if (f & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
      seterr(err, n, "Сертификат не подходит к адресу %s", host);
    } else {
      seterr(err, n, "Сертификат %s не прошёл проверку (0x%x)", host, f);
    }
    return;
  }
  if (c->timeout) {
    seterr(err, n, "Сервер %s не отвечает", host);
    return;
  }
  char eb[96];
  mbedtls_strerror(r, eb, sizeof(eb));
  seterr(err, n, "TLS %s: %s", host, eb);
}

static int conn_open(conn_t *c, const net_url_t *u, char *err, size_t n) {
  memset(c, 0, sizeof(*c));
  c->tls = u->tls;
  if ((c->fd = tcp_open(u, err, n)) < 0) return -1;
  if (!c->tls) return 0;
  mbedtls_ssl_init(&c->ssl);
  mbedtls_ssl_config_init(&c->conf);
  int r;
  if ((r = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT)) ||
      (mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED),
       mbedtls_ssl_conf_ca_chain(&c->conf, &g_ca, 0),
       mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &g_drbg), 0) ||
      (r = mbedtls_ssl_setup(&c->ssl, &c->conf)) || (r = mbedtls_ssl_set_hostname(&c->ssl, u->host))) {
    tls_err(c, r, u->host, err, n);
    goto fail;
  }
  mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, 0);
  while ((r = mbedtls_ssl_handshake(&c->ssl))) {
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    tls_err(c, r, u->host, err, n);
    goto fail;
  }
  return 0;
fail:
  mbedtls_ssl_free(&c->ssl);
  mbedtls_ssl_config_free(&c->conf);
  close(c->fd);
  c->fd = -1;
  return -1;
}

static void conn_close(conn_t *c) {
  if (c->fd < 0) return;
  if (c->tls) {
    mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
  }
  close(c->fd);
  c->fd = -1;
}

static int conn_write(conn_t *c, const char *b, size_t n) {
  size_t off = 0;
  while (off < n) {
    int r;
    if (c->tls) {
      r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)b + off, n - off);
      if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    } else {
      r = (int)send(c->fd, b + off, n - off, 0);
      if (r < 0 && errno == EINTR) continue;
      if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) c->timeout = 1;
    }
    if (r <= 0) return -1;
    off += (size_t)r;
  }
  return 0;
}

/* >0 bytes, 0 = end of stream, <0 error */
static int conn_read(conn_t *c, char *b, size_t n) {
  for (;;) {
    int r;
    if (c->tls) {
      r = mbedtls_ssl_read(&c->ssl, (unsigned char *)b, n);
      if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
      if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
      if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
      return r;
    }
    r = (int)recv(c->fd, b, n, 0);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) c->timeout = 1;
    return r;
  }
}

/* ---------- one HTTP exchange ---------- */
typedef struct {
  conn_t c;
  char buf[NET_HDR_MAX + 1];
  size_t have, pos; /* buffered body bytes from the header read */
  char chunk[16384];
} http_t;

static int http_byte_read(http_t *h, char *b, size_t n) {
  if (h->pos < h->have) {
    size_t k = h->have - h->pos;
    if (k > n) k = n;
    memcpy(b, h->buf + h->pos, k);
    h->pos += k;
    return (int)k;
  }
  return conn_read(&h->c, b, n);
}

static int hdr_value(const char *hdrs, const char *name, char *out, size_t n) {
  size_t nl = strlen(name);
  for (const char *p = hdrs; (p = strstr(p, "\r\n")); ) {
    p += 2;
    if (!strncasecmp(p, name, nl) && p[nl] == ':') {
      const char *v = p + nl + 1;
      while (*v == ' ' || *v == '\t') v++;
      size_t l = strcspn(v, "\r\n");
      while (l && (v[l - 1] == ' ' || v[l - 1] == '\t')) l--;
      if (l >= n) l = n - 1;
      memcpy(out, v, l);
      out[l] = 0;
      return 1;
    }
  }
  return 0;
}

static int has_token(const char *v, const char *tok) {
  size_t tl = strlen(tok);
  for (const char *p = v; *p; p++)
    if (!strncasecmp(p, tok, tl)) return 1;
  return 0;
}

int net_get(const char *url0, net_sink_fn sink, void *ctx, long long max_bytes, net_progress_t *prog,
            char *err, size_t errn) {
  char url[NET_URL_MAX];
  int ret = -1, started_tls = 0;
  if (strlen(url0) >= sizeof(url)) {
    seterr(err, errn, "Слишком длинная ссылка");
    return -1;
  }
  snprintf(url, sizeof(url), "%s", url0);
  http_t *h = calloc(1, sizeof(*h));
  if (!h) {
    seterr(err, errn, "Нет памяти");
    return -1;
  }
  h->c.fd = -1;
  pthread_mutex_lock(&g_net_lock);
  if (net_init_locked(err, errn)) goto out;

  for (int hop = 0;; hop++) {
    net_url_t u;
    if (net_parse_url(url, &u)) {
      seterr(err, errn, "Неверная ссылка: %.120s", url);
      goto out;
    }
    if (u.tls) started_tls = 1;
    else if (started_tls) {
      seterr(err, errn, "Сервер перенаправил с HTTPS на HTTP — отказано");
      goto out;
    }
    if (prog && prog->cancel && *prog->cancel) {
      seterr(err, errn, "Отменено");
      goto out;
    }
    if (conn_open(&h->c, &u, err, errn)) goto out;
    char req[NET_PATH_MAX + 512];
    int rl;
    if ((u.tls && u.port == 443) || (!u.tls && u.port == 80))
      rl = snprintf(req, sizeof(req),
                    "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Payloader-BY_ChrisNWO/3.0 (PS5)\r\n"
                    "Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
                    u.path, u.host);
    else
      rl = snprintf(req, sizeof(req),
                    "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: Payloader-BY_ChrisNWO/3.0 (PS5)\r\n"
                    "Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
                    u.path, u.host, u.port);
    if (rl < 0 || (size_t)rl >= sizeof(req) || conn_write(&h->c, req, (size_t)rl)) {
      seterr(err, errn, h->c.timeout ? "Сервер %s не отвечает" : "Ошибка отправки запроса на %s", u.host);
      goto out;
    }
    /* headers */
    h->have = h->pos = 0;
    char *eoh = 0;
    while (!eoh) {
      if (h->have >= NET_HDR_MAX) {
        seterr(err, errn, "Слишком большие заголовки ответа");
        goto out;
      }
      int r = conn_read(&h->c, h->buf + h->have, NET_HDR_MAX - h->have);
      if (r <= 0) {
        if (r < 0 && h->c.tls && !h->c.timeout) tls_err(&h->c, r, u.host, err, errn);
        else seterr(err, errn, h->c.timeout ? "Сервер %s не отвечает" : "Сервер %s закрыл соединение", u.host);
        goto out;
      }
      h->have += (size_t)r;
      h->buf[h->have] = 0;
      eoh = strstr(h->buf, "\r\n\r\n");
    }
    *eoh = 0;
    h->pos = (size_t)(eoh + 4 - h->buf);
    int status = 0;
    if (sscanf(h->buf, "HTTP/%*d.%*d %d", &status) != 1) {
      seterr(err, errn, "Неверный ответ сервера %s", u.host);
      goto out;
    }
    if (status >= 300 && status < 400 && status != 304) {
      char loc[NET_URL_MAX], next[NET_URL_MAX];
      if (!hdr_value(h->buf, "Location", loc, sizeof(loc)) || resolve_location(&u, loc, next, sizeof(next))) {
        seterr(err, errn, "HTTP %d без адреса перенаправления", status);
        goto out;
      }
      if (hop >= NET_MAX_REDIRECTS) {
        seterr(err, errn, "Слишком много перенаправлений");
        goto out;
      }
      conn_close(&h->c);
      snprintf(url, sizeof(url), "%s", next);
      continue;
    }
    if (status != 200) {
      seterr(err, errn, status == 404 ? "Файл не найден на сервере (HTTP 404)" : "Сервер ответил HTTP %d", status);
      goto out;
    }
    char v[64];
    long long clen = -1;
    int chunked = 0;
    if (hdr_value(h->buf, "Transfer-Encoding", v, sizeof(v)) && has_token(v, "chunked")) chunked = 1;
    else if (hdr_value(h->buf, "Content-Length", v, sizeof(v))) {
      char *e;
      clen = (long long)strtoull(v, &e, 10);
      if (*e || v[0] == '-' || e == v || clen < 0) {
        seterr(err, errn, "Неверный Content-Length");
        goto out;
      }
    }
    if (clen > max_bytes) {
      seterr(err, errn, "Файл больше допустимого (%lld МБ)", max_bytes >> 20);
      goto out;
    }
    if (prog) {
      __atomic_store_n(&prog->total, clen, __ATOMIC_RELAXED);
      __atomic_store_n(&prog->done, 0, __ATOMIC_RELAXED);
    }
    /* body */
    char *chunk = h->chunk;
    long long got = 0, left_in_chunk = 0;
    for (;;) {
      if (prog && prog->cancel && *prog->cancel) {
        seterr(err, errn, "Отменено");
        goto out;
      }
      if (chunked && left_in_chunk == 0) {
        /* read a chunk-size line */
        char line[64];
        size_t ll = 0;
        for (;;) {
          char ch;
          int r = http_byte_read(h, &ch, 1);
          if (r <= 0) {
            seterr(err, errn, "Обрыв при загрузке");
            goto out;
          }
          if (ch == '\n') break;
          if (ll < sizeof(line) - 1) line[ll++] = ch;
        }
        line[ll] = 0;
        if (ll && line[ll - 1] == '\r') line[--ll] = 0;
        if (!ll) continue; /* CRLF after the previous chunk */
        char *e;
        left_in_chunk = (long long)strtoull(line, &e, 16);
        if (e == line || line[0] == '-' || left_in_chunk < 0 || (*e && *e != ';' && *e != ' ')) {
          seterr(err, errn, "Неверный ответ сервера (chunked)");
          goto out;
        }
        if (left_in_chunk == 0) break; /* trailers ignored */
      }
      size_t want = sizeof(h->chunk);
      if (chunked && (long long)want > left_in_chunk) want = (size_t)left_in_chunk;
      if (clen >= 0 && (long long)want > clen - got) want = (size_t)(clen - got);
      if (clen >= 0 && got >= clen) break;
      int r = http_byte_read(h, chunk, want);
      if (r < 0) {
        if (h->c.tls && !h->c.timeout) tls_err(&h->c, r, u.host, err, errn);
        else seterr(err, errn, h->c.timeout ? "Сервер %s перестал отвечать" : "Обрыв при загрузке", u.host);
        goto out;
      }
      if (r == 0) {
        if (clen >= 0 || chunked) {
          seterr(err, errn, "Обрыв при загрузке (%lld из %lld байт)", got, clen);
          goto out;
        }
        break; /* body ends with the connection */
      }
      got += r;
      if (chunked) left_in_chunk -= r;
      if (got > max_bytes) {
        seterr(err, errn, "Файл больше допустимого (%lld МБ)", max_bytes >> 20);
        goto out;
      }
      if (sink && sink(ctx, chunk, (size_t)r)) {
        seterr(err, errn, "Ошибка записи файла");
        goto out;
      }
      if (prog) __atomic_store_n(&prog->done, got, __ATOMIC_RELAXED);
    }
    ret = 0;
    break;
  }
out:
  conn_close(&h->c);
  pthread_mutex_unlock(&g_net_lock);
  free(h);
  return ret;
}

/* ---------- into memory ---------- */
typedef struct {
  char *p;
  size_t n, cap;
} membuf_t;

static int mem_sink(void *ctx, const void *d, size_t n) {
  membuf_t *m = ctx;
  if (m->n + n + 1 > m->cap) {
    size_t cap = m->cap ? m->cap : 65536;
    while (cap < m->n + n + 1) cap *= 2;
    char *q = realloc(m->p, cap);
    if (!q) return -1;
    m->p = q;
    m->cap = cap;
  }
  memcpy(m->p + m->n, d, n);
  m->n += n;
  m->p[m->n] = 0;
  return 0;
}

char *net_get_mem(const char *url, long long max_bytes, size_t *len, net_progress_t *prog, char *err,
                  size_t errn) {
  membuf_t m = {0, 0, 0};
  if (net_get(url, mem_sink, &m, max_bytes, prog, err, errn)) {
    free(m.p);
    return 0;
  }
  if (!m.p) m.p = calloc(1, 1);
  if (len) *len = m.n;
  return m.p;
}

/* ---------- into a file, with SHA-256 ---------- */
typedef struct {
  FILE *f;
  mbedtls_sha256_context sha;
} filesink_t;

static int file_sink(void *ctx, const void *d, size_t n) {
  filesink_t *s = ctx;
  mbedtls_sha256_update(&s->sha, d, n);
  return fwrite(d, 1, n, s->f) == n ? 0 : -1;
}

void net_hex(const unsigned char *b, size_t n, char *out) {
  static const char hx[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[i * 2] = hx[b[i] >> 4];
    out[i * 2 + 1] = hx[b[i] & 15];
  }
  out[n * 2] = 0;
}

int net_download_file(const char *url, const char *path, long long max_bytes, const char *sha256_hex,
                      char *sha_out, long long *size_out, net_progress_t *prog, char *err, size_t errn) {
  filesink_t s;
  s.f = fopen(path, "wb");
  if (!s.f) {
    seterr(err, errn, "Не удалось создать %s: %s", path, strerror(errno));
    return -1;
  }
  mbedtls_sha256_init(&s.sha);
  mbedtls_sha256_starts(&s.sha, 0);
  int r = net_get(url, file_sink, &s, max_bytes, prog, err, errn);
  unsigned char dg[32];
  mbedtls_sha256_finish(&s.sha, dg);
  mbedtls_sha256_free(&s.sha);
  long long size = ftell(s.f);
  if (fclose(s.f) && !r) {
    seterr(err, errn, "Ошибка записи файла (нет места?)");
    r = -1;
  }
  char hex[65];
  net_hex(dg, 32, hex);
  if (!r && sha256_hex && sha256_hex[0] && strcasecmp(hex, sha256_hex)) {
    seterr(err, errn, "Контрольная сумма SHA-256 не совпала — файл повреждён или подменён");
    r = -1;
  }
  if (r) {
    unlink(path);
    return -1;
  }
  if (sha_out) memcpy(sha_out, hex, 65);
  if (size_out) *size_out = size;
  return 0;
}

int net_sha256_file(const char *path, char *hex_out) {
  FILE *f = fopen(path, "rb");
  if (!f) return -1;
  mbedtls_sha256_context s;
  mbedtls_sha256_init(&s);
  mbedtls_sha256_starts(&s, 0);
  unsigned char *b = malloc(16384);
  size_t n;
  if (!b) {
    fclose(f);
    mbedtls_sha256_free(&s);
    return -1;
  }
  while ((n = fread(b, 1, 16384, f)) > 0) mbedtls_sha256_update(&s, b, n);
  free(b);
  fclose(f);
  unsigned char dg[32];
  mbedtls_sha256_finish(&s, dg);
  mbedtls_sha256_free(&s);
  net_hex(dg, 32, hex_out);
  return 0;
}
