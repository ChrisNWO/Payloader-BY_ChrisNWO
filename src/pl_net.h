/* Payloader BY_ChrisNWO — HTTP/HTTPS client (see pl_net.c) */
#ifndef PL_NET_H
#define PL_NET_H
#include <stddef.h>
#include <stdint.h>

#define NET_URL_MAX 1024
#define NET_PATH_MAX 900

typedef struct {
  int tls, port;
  char host[256];
  char path[NET_PATH_MAX];
} net_url_t;

typedef struct {
  long long done, total;  /* total -1 = unknown; written with atomics */
  volatile int *cancel;   /* set to 1 to stop */
} net_progress_t;

typedef int (*net_sink_fn)(void *ctx, const void *data, size_t n);

int net_parse_url(const char *url, net_url_t *u);
int net_dns_parse(const unsigned char *b, size_t len, uint16_t id, uint32_t *addr);
int net_get(const char *url, net_sink_fn sink, void *ctx, long long max_bytes, net_progress_t *prog,
            char *err, size_t errn);
char *net_get_mem(const char *url, long long max_bytes, size_t *len, net_progress_t *prog, char *err,
                  size_t errn);
int net_download_file(const char *url, const char *path, long long max_bytes, const char *sha256_hex,
                      char *sha_out, long long *size_out, net_progress_t *prog, char *err, size_t errn);
int net_sha256_file(const char *path, char *hex_out);
void net_hex(const unsigned char *b, size_t n, char *out);
void net_set_ca_override(const char *pem);
void net_set_dns_fallback(int on);
void net_set_io_timeout(int ms);
#endif
