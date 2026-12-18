/* HTTPS client tests against tests/net_server.py (local CA). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pl_net.h"

const unsigned char cacert_pem[] = "";
const unsigned long cacert_pem_size = 1;

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char *slurp(const char *p, size_t *n) {
  FILE *f = fopen(p, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long l = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *b = malloc((size_t)l + 1);
  if (fread(b, 1, (size_t)l, f) != (size_t)l) l = 0;
  b[l] = 0;
  fclose(f);
  if (n) *n = (size_t)l;
  return b;
}

static int expect_ok(const char *url, size_t want) {
  char err[256] = "";
  size_t n = 0;
  char *b = net_get_mem(url, 4 << 20, &n, 0, err, sizeof(err));
  if (!b) printf("  %s -> %s\n", url, err);
  int ok = b && n == want;
  if (b && n == 1024000)
    for (size_t i = 0; i < n; i++)
      if ((unsigned char)b[i] != (i & 255)) { ok = 0; break; }
  free(b);
  return ok;
}

static int expect_err(const char *url, const char *substr, long long max) {
  char err[256] = "";
  char *b = net_get_mem(url, max, 0, 0, err, sizeof(err));
  free(b);
  int ok = !b && strstr(err, substr);
  if (!ok) printf("  %s -> %s (wanted '%s')\n", url, b ? "OK?!" : err, substr);
  return ok;
}

int main(int argc, char **argv) {
  char *ca = slurp(argc > 1 ? argv[1] : "ca.pem", 0);
  net_set_ca_override(ca);
  net_set_dns_fallback(0);
  net_set_io_timeout(2000);
  net_url_t u;
  CHECK(!net_parse_url("https://itsplk.github.io/ps5-payloads-mirror/payloads_v2.json", &u) && u.tls &&
        u.port == 443 && !strcmp(u.host, "itsplk.github.io") && !strcmp(u.path, "/ps5-payloads-mirror/payloads_v2.json"));
  CHECK(!net_parse_url("http://h:8080", &u) && !u.tls && u.port == 8080 && !strcmp(u.path, "/"));
  CHECK(!net_parse_url("https://h/a?x=1#frag", &u) && !strcmp(u.path, "/a?x=1"));
  CHECK(net_parse_url("ftp://h/x", &u));
  CHECK(net_parse_url("https://user:pw@h/x", &u));
  CHECK(net_parse_url("https://h:99999/x", &u));
  CHECK(net_parse_url("https://h/a b", &u));
  CHECK(net_parse_url("https:///x", &u));

  CHECK(expect_ok("https://localhost:18443/file", 1024000));
  CHECK(expect_ok("https://localhost:18443/chunked", 1024000));
  CHECK(expect_ok("https://localhost:18443/close", 1024000));
  CHECK(expect_ok("https://localhost:18443/r_rel", 1024000));
  CHECK(expect_ok("https://localhost:18443/r_abs", 1024000));
  CHECK(expect_ok("http://localhost:18080/file", 1024000));
  CHECK(expect_err("https://localhost:18443/r_http", "HTTPS на HTTP", 4 << 20));
  CHECK(expect_err("https://localhost:18443/r_loop", "перенаправлений", 4 << 20));
  CHECK(expect_err("https://localhost:18443/nope", "404", 4 << 20));
  CHECK(expect_err("https://localhost:18443/file", "больше допустимого", 1000));
  CHECK(expect_err("https://localhost:18443/chunked", "больше допустимого", 1000));
  CHECK(expect_err("https://localhost:18444/file", "не прошёл проверку", 4 << 20));
  CHECK(expect_err("https://localhost:18445/file", "не подходит", 4 << 20));
  CHECK(expect_err("https://localhost:18446/file", "дату и время", 4 << 20));
  CHECK(expect_err("https://localhost:18443/stall", "не отвечает", 4 << 20) ||
        expect_err("https://localhost:18443/stall", "перестал отвечать", 4 << 20));
  CHECK(expect_err("https://localhost:18999/file", "Нет соединения", 4 << 20));
  CHECK(expect_err("https://no-such-host.invalid/x", "Не найден адрес", 4 << 20));

  /* file + sha256 */
  {
    char err[256], sha[65];
    long long sz = 0;
    const char *good = "c0f2d1a3"; /* filled below */
    (void)good;
    CHECK(!net_download_file("https://localhost:18443/file", "./dl.bin", 4 << 20, 0, sha, &sz, 0, err,
                             sizeof(err)));
    CHECK(sz == 1024000);
    char sha2[65];
    CHECK(!net_sha256_file("./dl.bin", sha2) && !strcmp(sha, sha2));
    CHECK(!net_download_file("https://localhost:18443/chunked", "./dl2.bin", 4 << 20, sha, 0, 0, 0, err,
                             sizeof(err)));
    char bad[65];
    memcpy(bad, sha, 65);
    bad[0] = bad[0] == 'a' ? 'b' : 'a';
    CHECK(net_download_file("https://localhost:18443/file", "./dl3.bin", 4 << 20, bad, 0, 0, 0, err,
                            sizeof(err)) &&
          strstr(err, "SHA-256"));
    CHECK(access("./dl3.bin", F_OK) != 0); /* removed */
    CHECK(net_download_file("https://localhost:18443/nope", "./dl4.bin", 4 << 20, 0, 0, 0, 0, err,
                            sizeof(err)));
    CHECK(access("./dl4.bin", F_OK) != 0);
    /* cancel */
    volatile int cancel = 1;
    net_progress_t pr = {0, 0, &cancel};
    CHECK(net_download_file("https://localhost:18443/file", "./dl5.bin", 4 << 20, 0, 0, 0, &pr, err,
                            sizeof(err)) &&
          strstr(err, "Отменено"));
    /* progress */
    net_progress_t p2 = {0, 0, 0};
    CHECK(!net_download_file("https://localhost:18443/file", "./dl6.bin", 4 << 20, 0, 0, 0, &p2, err,
                             sizeof(err)) &&
          p2.done == 1024000 && p2.total == 1024000);
  }
  /* DNS packet parser */
  {
    unsigned char r[] = {0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0, 3, 'f', 'o', 'o', 0, 0, 1, 0, 1,
                         0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 1, 2, 3, 4};
    uint32_t a = 0;
    CHECK(!net_dns_parse(r, sizeof(r), 0x1234, &a) && ((unsigned char *)&a)[0] == 1 && ((unsigned char *)&a)[3] == 4);
    CHECK(net_dns_parse(r, sizeof(r), 0x1235, &a));
    CHECK(net_dns_parse(r, 20, 0x1234, &a));
    r[3] = 0x83; /* NXDOMAIN */
    CHECK(net_dns_parse(r, sizeof(r), 0x1234, &a));
  }
  printf(fails ? "NET TESTS FAILED: %d\n" : "ALL NET TESTS PASSED\n", fails);
  return fails != 0;
}
