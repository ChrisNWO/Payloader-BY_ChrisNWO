/* Payloader BY_ChrisNWO — cover decoder (PNG/JPEG via stb_image, public domain).
 * Decodes a cover and box-filters it down to fit maxw x maxh (ARGB). */
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#include "stb_image.h"

#define MAX_COVER_FILE (8 * 1024 * 1024)

int img_thumb(const char *path, int maxw, int maxh, uint32_t **px, int *w, int *h) {
  struct stat st;
  unsigned char *file, *img;
  int iw, ih, n, fd;
  ssize_t r, tot = 0;

  if (stat(path, &st) || st.st_size <= 0 || st.st_size > MAX_COVER_FILE) return -1;
  if ((fd = open(path, O_RDONLY)) < 0) return -1;
  if (!(file = malloc((size_t)st.st_size))) {
    close(fd);
    return -1;
  }
  while (tot < st.st_size && (r = read(fd, file + tot, (size_t)(st.st_size - tot))) > 0) tot += r;
  close(fd);
  img = stbi_load_from_memory(file, (int)tot, &iw, &ih, &n, 4);
  free(file);
  if (!img || iw <= 0 || ih <= 0) return -1;

  /* fit into maxw x maxh, never upscale more than 2x */
  long sw = (long)maxw * 1000 / iw, sh = (long)maxh * 1000 / ih, s = sw < sh ? sw : sh;
  if (s > 2000) s = 2000;
  int tw = (int)(iw * s / 1000), th = (int)(ih * s / 1000);
  if (tw < 1) tw = 1;
  if (th < 1) th = 1;
  uint32_t *out = malloc((size_t)tw * th * 4);
  if (!out) {
    stbi_image_free(img);
    return -1;
  }
  for (int y = 0; y < th; y++) {
    int y0 = y * ih / th, y1 = (y + 1) * ih / th;
    if (y1 <= y0) y1 = y0 + 1;
    for (int x = 0; x < tw; x++) {
      int x0 = x * iw / tw, x1 = (x + 1) * iw / tw;
      if (x1 <= x0) x1 = x0 + 1;
      unsigned rr = 0, gg = 0, bb = 0, aa = 0, cnt = 0;
      for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) {
          const unsigned char *p = img + ((size_t)yy * iw + xx) * 4;
          rr += p[0] * p[3];
          gg += p[1] * p[3];
          bb += p[2] * p[3];
          aa += p[3];
          cnt++;
        }
      /* transparent areas blend over black */
      unsigned d = cnt * 255;
      out[y * tw + x] = 0xff000000u | (rr / d) << 16 | (gg / d) << 8 | (bb / d);
      (void)aa;
    }
  }
  stbi_image_free(img);
  *px = out;
  *w = tw;
  *h = th;
  return 0;
}
