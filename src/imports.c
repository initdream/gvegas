#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "imports.h"

#include <GLES2/gl2.h>
#include <SDL2/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "egl_shim.h"
#include "iap_shim.h"
#include "jni_shim.h"
#include "opensles_shim.h"
#include "pthread_bridge.h"
#include "so_util.h"

unsigned long g_frame_no = 0;

static void *gl_real(const char *name) {
  static void *h;
  if (!h) h = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
  void *sym = h ? dlsym(h, name) : NULL;
  return sym ? sym : dlsym(RTLD_DEFAULT, name);
}

static int *bionic___errno(void) {
  extern int *__errno_location(void);
  return __errno_location();
}

static void b_assert2(const char *f, int l, const char *fn, const char *e) {
  if (f && e && strstr(f, "rapidjson") &&
      (strstr(e, "IsObject") || strstr(e, "GetUint") || strstr(e, "GetInt") ||
       strstr(e, "GetUint64") || strstr(e, "GetInt64") || strstr(e, "GetDouble") ||
       strstr(e, "GetFloat") || strstr(e, "GetBool"))) {
    static unsigned n;
    if (n < 16) fprintf(stderr, "assert ignored (rapidjson): %s:%d %s\n", f, l, e);
    n++;
    return;
  }
  fprintf(stderr, "assert: %s:%d %s: %s\n", f, l, fn, e);
  abort();
}

static int b_android_log(int prio, const char *tag, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "[ALOG:%d %s] ", prio, tag ? tag : "?");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  return 0;
}
static int b_android_log_v(int prio, const char *tag, const char *fmt, va_list ap) {
  fprintf(stderr, "[ALOG:%d %s] ", prio, tag ? tag : "?");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  return 0;
}

static void *b_swbuf(void *fp, int c, void *buf) {
  (void)fp;
  (void)c;
  (void)buf;
  return NULL;
}
static int b_fpclassify(double d) {
  if (d != d) return 3;
  if (d == 0.0) return 0;
  return 1;
}

static char bionic_sF[3][84];

static FILE *map_sF(void *fp) {
  if (!fp) return NULL;
  uintptr_t base = (uintptr_t)bionic_sF;
  uintptr_t ptr = (uintptr_t)fp;
  if (ptr >= base && ptr < base + sizeof(bionic_sF)) {
    uintptr_t off = ptr - base;
    if (off < 84) return stdin;
    if (off < 168) return stdout;
    return stderr;
  }
  return (FILE *)fp;
}

static int w_fprintf(void *fp, const char *fmt, ...) {
  FILE *f = map_sF(fp);
  if (!f) return 0;
  va_list ap;
  va_start(ap, fmt);
  int r = vfprintf(f, fmt, ap);
  va_end(ap);
  return r;
}
static int w_vfprintf(void *fp, const char *fmt, va_list ap) {
  FILE *f = map_sF(fp);
  return f ? vfprintf(f, fmt, ap) : 0;
}
static size_t w_fwrite(const void *p, size_t s, size_t n, void *fp) {
  FILE *f = map_sF(fp);
  if (!f) return 0;
  size_t res = fwrite(p, s, n, f);
  if (f == stderr || f == stdout) fflush(f);
  return res;
}
static int w_fputs(const char *str, void *fp) {
  FILE *f = map_sF(fp);
  return f ? fputs(str, f) : EOF;
}
static int w_fputc(int c, void *fp) {
  FILE *f = map_sF(fp);
  return f ? fputc(c, f) : EOF;
}
static int w_fflush(void *fp) {
  FILE *f = map_sF(fp);
  return f ? fflush(f) : EOF;
}

static FILE *obb_fopen_path(const char *path);

static FILE *w_fopen(const char *path, const char *mode) {
  static FILE *(*real)(const char *, const char *) = NULL;
  if (!real) real = dlsym(RTLD_DEFAULT, "fopen");
  if (!real || !path) return NULL;
  int rd = mode && mode[0] == 'r';
  FILE *f = real(path, mode);
  if (f) {
    struct stat st;
    if (fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) {
      fclose(f);
      f = NULL;
    }
    if (f) return f;
  }
  if (!rd) return NULL;
  if (strncmp(path, "assets/", 7) != 0) {
    char alt[1024];
    snprintf(alt, sizeof(alt), "assets/%s", path);
    f = real(alt, mode);
    if (f) {
      struct stat st;
      if (fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) {
        fclose(f);
        f = NULL;
      }
      if (f) return f;
    }
  }
  if (path[0] != '/') return obb_fopen_path(path);
  return NULL;
}

static unsigned char ctype_tab[1 + 256];
#define _CT_U 0x01
#define _CT_L 0x02
#define _CT_N 0x04
#define _CT_S 0x08
#define _CT_P 0x10
#define _CT_C 0x20
#define _CT_X 0x40
#define _CT_B 0x80
static void ctype_init(void) {
  for (int c = 0; c < 256; c++) {
    unsigned char f = 0;
    if (isupper(c)) f |= _CT_U;
    if (islower(c)) f |= _CT_L;
    if (isdigit(c)) f |= _CT_N;
    if (isspace(c)) f |= _CT_S;
    if (ispunct(c)) f |= _CT_P;
    if (iscntrl(c)) f |= _CT_C;
    if (isxdigit(c)) f |= _CT_X;
    if (c == ' ') f |= _CT_B;
    ctype_tab[1 + c] = f;
  }
}

#ifndef ASSET_DIR
#define ASSET_DIR "assets"
#endif
typedef struct {
  int fd;
  int own_fd;
  int64_t off;
  int64_t len;
  int64_t pos;
  char name[256];
  pthread_mutex_t lock;
} AAsset;

static void aa_init_lock(AAsset *a) {
  pthread_mutexattr_t at;
  pthread_mutexattr_init(&at);
  pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&a->lock, &at);
  pthread_mutexattr_destroy(&at);
}

static const char *asset_root(void) {
  const char *p = getenv("GV_DATA");
  return (p && *p) ? p : ASSET_DIR;
}

typedef struct {
  char *name;
  int64_t data_off;
  int64_t size;
  int fd;
} ObbEntry;
static ObbEntry *g_obbs;
static int g_nobbs, g_obbs_tried;

static uint32_t rd32(const unsigned char *p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const unsigned char *p) {
  return p[0] | (p[1] << 8);
}

static void obb_index(const char *obb_path) {
  int fd = open(obb_path, O_RDONLY);
  if (fd < 0) return;
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 22) {
    close(fd);
    return;
  }

  int64_t fsize = st.st_size;
  int64_t tail = fsize < 65557 ? fsize : 65557;
  unsigned char *buf = malloc((size_t)tail);
  if (!buf || pread(fd, buf, (size_t)tail, fsize - tail) != tail) {
    free(buf);
    close(fd);
    return;
  }
  int64_t eocd = -1;
  for (int64_t i = tail - 22; i >= 0; i--) {
    if (rd32(buf + i) == 0x06054b50u) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0) {
    free(buf);
    close(fd);
    return;
  }
  uint32_t cd_size = rd32(buf + eocd + 12);
  uint32_t cd_off = rd32(buf + eocd + 16);
  uint16_t count = rd16(buf + eocd + 10);
  free(buf);
  if (cd_size == 0 || (int64_t)cd_off + cd_size > fsize) {
    close(fd);
    return;
  }
  unsigned char *cd = malloc(cd_size);
  if (!cd || pread(fd, cd, cd_size, cd_off) != (ssize_t)cd_size) {
    free(cd);
    close(fd);
    return;
  }
  int cap = g_nobbs + count + 16;
  ObbEntry *arr = realloc(g_obbs, sizeof(ObbEntry) * (size_t)cap);
  if (!arr) {
    free(cd);
    close(fd);
    return;
  }
  g_obbs = arr;
  size_t p = 0;
  while (p + 46 <= cd_size && rd32(cd + p) == 0x02014b50u) {
    uint16_t method = rd16(cd + p + 10);
    uint32_t csize = rd32(cd + p + 20);
    uint32_t usize = rd32(cd + p + 24);
    uint16_t nlen = rd16(cd + p + 28);
    uint16_t elen = rd16(cd + p + 30);
    uint16_t clen = rd16(cd + p + 32);
    uint32_t lho = rd32(cd + p + 42);
    if (p + 46 + nlen > cd_size) break;
    p += 46;
    if (method == 0 && usize == csize && p + nlen <= cd_size) {
      unsigned char lh[30];
      if (pread(fd, lh, sizeof(lh), lho) == (ssize_t)sizeof(lh) && rd32(lh) == 0x04034b50u) {
        uint16_t ln = rd16(lh + 26), le = rd16(lh + 28);
        ObbEntry *e = &g_obbs[g_nobbs];
        e->name = strndup((const char *)(cd + p), nlen);
        e->data_off = (int64_t)lho + 30 + ln + le;
        e->size = (int64_t)usize;
        e->fd = fd;
        if (e->name && e->name[0]) g_nobbs++;
      }
    }
    p += nlen + elen + clen;
  }
  free(cd);
}

static void obb_index_all(void) {
  if (g_obbs_tried) return;
  g_obbs_tried = 1;
  const char *root = asset_root();
  const char *main_name = "main.obb";
  const char *patch_name = "patch.obb";
  char path[2048];
  snprintf(path, sizeof(path), "%s/%s", root, main_name);
  obb_index(path);
  snprintf(path, sizeof(path), "%s/%s", root, patch_name);
  obb_index(path);
  fprintf(stderr, "[obb] indexed %d STORED members\n", g_nobbs);
}

static ObbEntry *obb_find(const char *rel) {
  obb_index_all();
  for (int i = 0; i < g_nobbs; i++)
    if (!strcmp(g_obbs[i].name, rel)) return &g_obbs[i];
  return NULL;
}

static ObbEntry *obb_find_norm(const char *path) {
  char cand[2048];
  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;
  const char *names[3];
  int n = 0;
  names[n++] = path;
  if (strcmp(base, path) && n < 3) names[n++] = base;
  if (!strncmp(path, "assets/", 7)) {
    if (n < 3) names[n++] = path + 7;
  } else if (n < 3) {
    snprintf(cand, sizeof(cand), "assets/%s", path);
    names[n++] = cand;
  }
  for (int i = 0; i < n; i++) {
    ObbEntry *e = obb_find(names[i]);
    if (e) return e;
  }
  for (int i = 0; i < n; i++)
    for (int j = 0; j < g_nobbs; j++)
      if (!strcasecmp(g_obbs[j].name, names[i])) return &g_obbs[j];
  char shifted[2048];
  snprintf(shifted, sizeof(shifted), "%s", path);
  for (char *p = shifted; *p; p++)
    if (*p > 1) (*p)--;
  ObbEntry *e = obb_find(shifted);
  if (e) return e;
  const char *sb = strrchr(shifted, '/');
  sb = sb ? sb + 1 : shifted;
  if (strcmp(sb, shifted)) {
    e = obb_find(sb);
    if (e) return e;
  }
  return NULL;
}

static int loose_open_root(const char *rel) {
  char full[2048];
  snprintf(full, sizeof(full), "%s/%s", asset_root(), rel);
  int fd = open(full, O_RDONLY);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return -1;
  }
  return fd;
}

static int loose_open_exact(const char *rel) {
  char full[2048];
  snprintf(full, sizeof(full), "%s/assets/%s", asset_root(), rel);
  int fd = open(full, O_RDONLY);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return -1;
  }
  return fd;
}

static int loose_open_ci(const char *rel) {
  char cur[2048];
  snprintf(cur, sizeof(cur), "%s/assets", asset_root());
  const char *p = rel;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    const char *e = strchr(p, '/');
    size_t cn = e ? (size_t)(e - p) : strlen(p);
    char comp[512];
    if (cn >= sizeof(comp)) return -1;
    memcpy(comp, p, cn);
    comp[cn] = 0;
    char next[2048];
    snprintf(next, sizeof(next), "%s/%s", cur, comp);
    struct stat st;
    if (stat(next, &st) != 0) {
      DIR *d = opendir(cur);
      if (!d) return -1;
      struct dirent *de;
      int found = 0;
      while ((de = readdir(d)) != NULL) {
        if (strcasecmp(de->d_name, comp) == 0) {
          snprintf(next, sizeof(next), "%s/%s", cur, de->d_name);
          found = 1;
          break;
        }
      }
      closedir(d);
      if (!found) return -1;
    }
    snprintf(cur, sizeof(cur), "%s", next);
    p += cn;
  }
  int fd = open(cur, O_RDONLY);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return -1;
  }
  return fd;
}

typedef struct {
  int fd;
  int64_t off, pos, len;
} obb_cookie_t;

static ssize_t obb_cookie_read(void *c, char *buf, size_t n) {
  obb_cookie_t *ck = c;
  if (ck->pos >= ck->len) return 0;
  if ((int64_t)n > ck->len - ck->pos) n = (size_t)(ck->len - ck->pos);
  ssize_t r = pread(ck->fd, buf, n, ck->off + ck->pos);
  if (r > 0) ck->pos += r;
  return r;
}
static int obb_cookie_seek(void *c, off64_t *pos, int whence) {
  obb_cookie_t *ck = c;
  int64_t np = whence == SEEK_SET ? *pos : whence == SEEK_CUR ? ck->pos + *pos : ck->len + *pos;
  if (np < 0) return -1;
  ck->pos = np;
  *pos = np;
  return 0;
}
static int obb_cookie_close(void *c) {
  free(c);
  return 0;
}

static FILE *obb_fopen_path(const char *path) {
  ObbEntry *e = obb_find_norm(path);
  if (!e) {
    const char *bn = strrchr(path, '/');
    bn = bn ? bn + 1 : path;
    size_t bl = strlen(bn);
    if (bl > 4 && !strcmp(bn + bl - 4, ".obb")) {
      char full[2048];
      snprintf(full, sizeof(full), "%s/%s", asset_root(), bn);
      return fopen(full, "rb");
    }
    return NULL;
  }
  obb_cookie_t *ck = malloc(sizeof(*ck));
  if (!ck) return NULL;
  ck->fd = e->fd;
  ck->off = e->data_off;
  ck->pos = 0;
  ck->len = e->size;
  cookie_io_functions_t io = {
      .read = obb_cookie_read,
      .write = NULL,
      .seek = obb_cookie_seek,
      .close = obb_cookie_close,
  };
  FILE *f = fopencookie(ck, "r", io);
  if (!f) free(ck);
  return f;
}

static void *am_fromJava(void *env, void *obj) {
  (void)env;
  (void)obj;
  return (void *)0xA55E7;
}

static void *aa_open(void *mgr, const char *path, int mode) {
  (void)mgr;
  (void)mode;
  if (!path || !*path) return NULL;
  char rel[2048];
  snprintf(rel, sizeof(rel), "%s", path);

  {
    char *slash = strrchr(rel, '/');
    char *base = slash ? slash + 1 : rel;
    size_t bl = strlen(base);
    if (!strncmp(base, "shaders", 7) && bl > 4 && !strcmp(base + bl - 4, ".pak"))
      snprintf(base, sizeof(rel) - (size_t)(base - rel), "shaders.pak");
  }
  AAsset *a = calloc(1, sizeof(AAsset));
  if (!a) return NULL;
  aa_init_lock(a);
  a->fd = -1;
  snprintf(a->name, sizeof(a->name), "%s", path);
  ObbEntry *e = obb_find_norm(rel);
  if (e) {
    a->fd = e->fd;
    a->off = e->data_off;
    a->len = e->size;
    a->pos = 0;
    return a;
  }
  int fd = -1;
  {
    const char *bn = strrchr(rel, '/');
    bn = bn ? bn + 1 : rel;
    size_t bl2 = strlen(bn);
    if (bl2 > 4 && !strcmp(bn + bl2 - 4, ".obb")) fd = loose_open_root(bn);
  }
  const char *sub = !strncmp(rel, "assets/", 7) ? rel + 7 : rel;
  if (fd < 0) fd = loose_open_exact(sub);
  if (fd < 0) fd = loose_open_ci(sub);
  if (fd < 0) {
    char glsl[2048];
    const char *b = strrchr(sub, '/');
    b = b ? b + 1 : sub;
    snprintf(glsl, sizeof(glsl), "GLSL/%s", b);
    fd = loose_open_ci(glsl);
  }
  if (fd >= 0) {
    struct stat st;
    a->fd = fd;
    a->own_fd = 1;
    a->off = 0;
    a->pos = 0;
    a->len = fstat(fd, &st) == 0 ? st.st_size : 0;
    return a;
  }
  pthread_mutex_destroy(&a->lock);
  free(a);
  return NULL;
}
static int64_t aa_seek64(void *h, int64_t off, int wh);

#define FILL_SLOTS 256
#define FILL_MIN_REQ 65536u
typedef struct {
  void *buf;
  const void *file;
  uint32_t pos, req, filled, seq;
  char name[64];
} fill_slot_t;
static fill_slot_t g_fills[FILL_SLOTS];
static uint32_t g_fill_seq;
static pthread_mutex_t g_fill_lock = PTHREAD_MUTEX_INITIALIZER;

void port_fill_note(
    void *buf, const void *file, const char *name, uint32_t pos, unsigned req, unsigned filled) {
  if (!buf) return;
  if (req < FILL_MIN_REQ && filled < FILL_MIN_REQ) return;
  pthread_mutex_lock(&g_fill_lock);
  fill_slot_t *s = NULL;
  for (int i = 0; i < FILL_SLOTS; i++)
    if (g_fills[i].buf == buf) {
      s = &g_fills[i];
      break;
    }
  if (!s) {
    uint32_t best = 0xFFFFFFFFu;
    for (int i = 0; i < FILL_SLOTS; i++)
      if (!g_fills[i].buf) {
        s = &g_fills[i];
        break;
      }
    if (!s) {
      for (int i = 0; i < FILL_SLOTS; i++)
        if (g_fills[i].seq < best) {
          best = g_fills[i].seq;
          s = &g_fills[i];
        }
    }
  }
  s->buf = buf;
  s->file = file;
  s->pos = pos;
  s->req = req;
  s->filled = filled;
  s->seq = ++g_fill_seq;
  if (name)
    snprintf(s->name, sizeof(s->name), "%s", name);
  else
    s->name[0] = 0;
  pthread_mutex_unlock(&g_fill_lock);
}

int port_fill_lookup(const void *buf,
                     void **file,
                     uint32_t *pos,
                     unsigned *req,
                     unsigned *filled,
                     char *name,
                     size_t namelen,
                     uint32_t *seq) {
  int rc = 0;
  pthread_mutex_lock(&g_fill_lock);
  for (int i = 0; i < FILL_SLOTS; i++) {
    fill_slot_t *s = &g_fills[i];
    if (s->buf != buf) continue;
    if (file) *file = (void *)s->file;
    if (pos) *pos = s->pos;
    if (req) *req = s->req;
    if (filled) *filled = s->filled;
    if (name && namelen) snprintf(name, namelen, "%s", s->name);
    if (seq) *seq = s->seq;
    rc = 1;
    break;
  }
  pthread_mutex_unlock(&g_fill_lock);
  return rc;
}

void port_fill_invalidate(void *buf) {
  if (!buf) return;
  pthread_mutex_lock(&g_fill_lock);
  for (int i = 0; i < FILL_SLOTS; i++)
    if (g_fills[i].buf == buf) memset(&g_fills[i], 0, sizeof(g_fills[i]));
  pthread_mutex_unlock(&g_fill_lock);
}

void port_fill_reset(void) {
  pthread_mutex_lock(&g_fill_lock);
  memset(g_fills, 0, sizeof(g_fills));
  pthread_mutex_unlock(&g_fill_lock);
}

static int aa_read(void *h, void *buf, size_t n) {
  AAsset *a = h;
  if (!a) return -1;
  pthread_mutex_lock(&a->lock);
  int64_t avail = a->len - a->pos;
  if (avail <= 0)
    n = 0;
  else if ((int64_t)n > avail)
    n = (size_t)avail;
  size_t done = 0;
  while (done < n) {
    ssize_t r = pread(a->fd, (char *)buf + done, n - done, a->off + a->pos + (int64_t)done);
    if (r <= 0) break;
    done += (size_t)r;
  }
  int64_t at = a->pos;
  a->pos += (int64_t)done;
  pthread_mutex_unlock(&a->lock);

  port_fill_note(buf, a, a->name, (uint32_t)at, (unsigned)n, (unsigned)done);
  return (int)done;
}
static int64_t aa_seek64(void *h, int64_t off, int wh) {
  AAsset *a = h;
  if (!a) return -1;
  pthread_mutex_lock(&a->lock);
  int64_t np = wh == SEEK_SET ? off : wh == SEEK_CUR ? a->pos + off : a->len + off;
  if (np < 0) {
    pthread_mutex_unlock(&a->lock);
    return -1;
  }

  a->pos = np;
  pthread_mutex_unlock(&a->lock);
  return np;
}
static int64_t aa_getLength64(void *h) {
  AAsset *a = h;
  return a ? a->len : 0;
}
static int64_t aa_getRemainingLength64(void *h) {
  AAsset *a = h;
  if (!a) return 0;
  pthread_mutex_lock(&a->lock);
  int64_t r = a->len - a->pos;
  pthread_mutex_unlock(&a->lock);
  return r > 0 ? r : 0;
}
static void aa_close(void *h) {
  AAsset *a = h;
  if (a) {
    pthread_mutex_lock(&a->lock);
    if (a->own_fd && a->fd >= 0) close(a->fd);
    pthread_mutex_unlock(&a->lock);
    pthread_mutex_destroy(&a->lock);
    free(a);
  }
}

static int aa_seek32(void *h, int off, int wh) {
  int64_t pos = aa_seek64(h, off, wh);

  if (pos == 0 && (uintptr_t)__builtin_return_address(0) == (uintptr_t)text_base + 0x8af7a6)
    return 1;
  return (int)pos;
}
static int aa_getLength32(void *h) {
  return (int)aa_getLength64(h);
}
static int aa_getRemainingLength32(void *h) {
  return (int)aa_getRemainingLength64(h);
}

int aa_asset_read_async(void *self,
                        void *buf,
                        unsigned size,
                        unsigned offset,
                        void (*cb)(int, int, void *, void *),
                        void *user) {
  void *h = *(void **)((char *)self + 0xc);
  if (!h) {
    if (cb) cb(0, 1, self, user);
    return 0;
  }
  pthread_mutex_lock(&((AAsset *)h)->lock);
  aa_seek64(h, (int64_t)offset, SEEK_SET);
  int r = aa_read(h, buf, size);
  pthread_mutex_unlock(&((AAsset *)h)->lock);
  if (cb) cb(r, r == 0, self, user);
  return 1;
}

int aa_asset_read_async5(
    void *self, void *buf, unsigned size, void (*cb)(int, int, void *, void *), void *user) {
  void *h = *(void **)((char *)self + 0xc);
  if (!h) {
    if (cb) cb(0, 1, self, user);
    return 0;
  }
  pthread_mutex_lock(&((AAsset *)h)->lock);
  int r = aa_read(h, buf, size);
  pthread_mutex_unlock(&((AAsset *)h)->lock);
  if (cb) cb(r, r == 0, self, user);
  return 1;
}

typedef struct {
  char **names;
  int n_names, idx;
  DIR *dir;
  char next[512];
} AAssetDir;

static void aad_add_name(AAssetDir *d, const char *name, size_t len) {
  if (!len) return;
  for (int i = 0; i < d->n_names; i++)
    if (strlen(d->names[i]) == len && !strncmp(d->names[i], name, len)) return;
  char *s = strndup(name, len);
  if (!s) return;
  char **nn = realloc(d->names, sizeof(char *) * (size_t)(d->n_names + 1));
  if (!nn) {
    free(s);
    return;
  }
  d->names = nn;
  d->names[d->n_names++] = s;
}

static void *aad_open(void *mgr, const char *dirname) {
  (void)mgr;
  AAssetDir *d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  obb_index_all();
  char alt[1096], pfx[1104];
  const char *slash = strrchr(dirname, '/');
  const char *dirs[3] = {dirname, alt, slash ? slash + 1 : dirname};
  snprintf(alt, sizeof(alt), "assets/%s", dirname);
  for (int t2 = 0; t2 < 3 && !d->n_names; t2++) {
    snprintf(pfx, sizeof(pfx), "%s/", dirs[t2]);
    size_t pl = strlen(pfx);
    for (int i = 0; i < g_nobbs; i++) {
      const char *nm = g_obbs[i].name;
      if (!strncmp(nm, pfx, pl)) {
        const char *rest = nm + pl;
        const char *s2 = strchr(rest, '/');
        aad_add_name(d, rest, s2 ? (size_t)(s2 - rest) : strlen(rest));
      }
    }
  }
  if (!d->n_names) {
    char full[2048];
    snprintf(full, sizeof(full), "%s/%s", asset_root(), dirname);
    d->dir = opendir(full);
    if (!d->dir) {
      free(d);
      return NULL;
    }
  }
  return d;
}
static void aad_close(void *h) {
  AAssetDir *d = h;
  if (!d) return;
  for (int i = 0; i < d->n_names; i++) free(d->names[i]);
  free(d->names);
  if (d->dir) closedir(d->dir);
  free(d);
}
static const char *aad_next(void *h) {
  AAssetDir *d = h;
  if (!d) return NULL;
  if (d->idx < d->n_names) {
    snprintf(d->next, sizeof(d->next), "%s", d->names[d->idx++]);
    return d->next;
  }
  if (!d->dir) return NULL;
  struct dirent *e;
  while ((e = readdir(d->dir))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    snprintf(d->next, sizeof(d->next), "%s", e->d_name);
    return d->next;
  }
  return NULL;
}

static int b_page_size = 4096;

static int16_t b_tolower_tab[1 + 256], b_toupper_tab[1 + 256];

static unsigned char *b_ctype_tab = ctype_tab;
static int16_t *b_tolower_tab_ptr = b_tolower_tab;
static int16_t *b_toupper_tab_ptr = b_toupper_tab;

static void (*real_glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
static void (*real_glCompileShader)(GLuint);
static void (*real_glLinkProgram)(GLuint);

#define MAX_SHADER_CACHE 4096
typedef struct {
  GLuint id;
  char *src;
  size_t len;
} shader_cache_t;
static shader_cache_t g_shader_cache[MAX_SHADER_CACHE];
static shader_cache_t *shader_cache_slot(GLuint sh) {
  for (int i = 0; i < MAX_SHADER_CACHE; i++)
    if (g_shader_cache[i].id == sh) return &g_shader_cache[i];
  for (int i = 0; i < MAX_SHADER_CACHE; i++)
    if (!g_shader_cache[i].id) {
      g_shader_cache[i].id = sh;
      return &g_shader_cache[i];
    }
  return NULL;
}

static char *join_shader_parts(GLsizei count,
                               const GLchar *const *str,
                               const GLint *len,
                               size_t *out_len) {
  size_t total = 0;
  for (GLsizei i = 0; i < count; i++) {
    if (!str || !str[i]) continue;
    total += (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
  }
  char *buf = malloc(total + (size_t)count + 2);
  if (!buf) return NULL;
  size_t o = 0;
  for (GLsizei i = 0; i < count; i++) {
    if (!str || !str[i]) continue;
    size_t n = (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
    memcpy(buf + o, str[i], n);
    o += n;
    if (n == 0 || str[i][n - 1] != '\n') buf[o++] = '\n';
  }
  if (o == 0 || buf[o - 1] != '\n') buf[o++] = '\n';
  buf[o] = 0;
  *out_len = o;
  return buf;
}

static int shader_directive(const char *p, size_t n) {
  static const char *kw[] = {"define",
                             "undef",
                             "if",
                             "ifdef",
                             "ifndef",
                             "elif",
                             "else",
                             "endif",
                             "extension",
                             "pragma",
                             "version",
                             "line",
                             "error",
                             "include",
                             NULL};
  for (int i = 0; kw[i]; i++) {
    size_t l = strlen(kw[i]);
    if (n >= l && strncmp(p, kw[i], l) == 0 && (n == l || isspace((unsigned char)p[l]))) return 1;
  }
  return 0;
}

static void split_shader_directives(char *buf, size_t *lenp) {
  size_t len = *lenp;
  char *out = malloc(len * 2 + 1);
  if (!out) return;
  size_t o = 0;
  int line_has_code = 0, line_comment = 0;
  for (size_t i = 0; i < len; i++) {
    char c = buf[i];
    if (c == '/' && i + 1 < len && buf[i + 1] == '/') line_comment = 1;
    if (c == '#' && !line_comment && line_has_code) {
      const char *tok = buf + i + 1;
      size_t rem = len - i - 1;
      while (rem && isspace((unsigned char)*tok)) {
        tok++;
        rem--;
      }
      if (shader_directive(tok, rem)) {
        out[o++] = '\n';
        line_has_code = 0;
      }
    }
    out[o++] = c;
    if (c == '\n') {
      line_has_code = 0;
      line_comment = 0;
    } else if (!isspace((unsigned char)c))
      line_has_code = 1;
  }
  out[o] = 0;
  memcpy(buf, out, o + 1);
  free(out);
  *lenp = o;
}

static char *shader_define_digits(char *buf, const char *name) {
  char *p = buf;
  while ((p = strstr(p, name)) != NULL) {
    char *q = p + strlen(name);
    while (*q == ' ' || *q == '\t') q++;
    if (*q >= '0' && *q <= '9') return q;
    p++;
  }
  return NULL;
}

static void force_texture_type_2d(char *buf) {
  char *d2 = shader_define_digits(buf, "TEXTURE_2D");
  char *ty = shader_define_digits(buf, "TEXTURE_TYPE");
  if (!d2 || !ty) return;
  int v2 = atoi(d2);
  char *end = ty;
  while (*end >= '0' && *end <= '9') end++;
  if (end == ty) return;
  *ty = (char)('0' + (v2 % 10));
  for (char *q = ty + 1; q < end; q++) *q = ' ';
}

static void strip_shader_extensions(char *buf, size_t *lenp) {
  size_t len = *lenp, o = 0;
  char *p = buf;
  while (p < buf + len) {
    char *e = memchr(p, '\n', (size_t)(buf + len - p));
    size_t l = e ? (size_t)(e - p) : (size_t)(buf + len - p);
    const char *q = p;
    while (q < p + l && isspace((unsigned char)*q)) q++;
    if (q < p + l && *q == '#') {
      q++;
      while (q < p + l && isspace((unsigned char)*q)) q++;
    }
    size_t qlen = (size_t)(p + l - q);
    int is_ext = qlen >= 9 && strncmp(q, "extension", 9) == 0;
    if (!is_ext) {
      if (o != (size_t)(p - buf)) memmove(buf + o, p, l);
      o += l;
      if (e) buf[o++] = '\n';
    }
    p = e ? e + 1 : buf + len;
  }
  buf[o] = 0;
  *lenp = o;
}

void hook_glShaderSource(GLuint sh, GLsizei count, const GLchar *const *str, const GLint *len) {
  if (!real_glShaderSource) real_glShaderSource = gl_real("glShaderSource");
  size_t src_len = 0;
  char *src = join_shader_parts(count, str, len, &src_len);
  if (src) {
    split_shader_directives(src, &src_len);
    strip_shader_extensions(src, &src_len);
    force_texture_type_2d(src);
    shader_cache_t *sc = shader_cache_slot(sh);
    if (sc) {
      free(sc->src);
      sc->src = malloc(src_len + 1);
      if (sc->src) {
        memcpy(sc->src, src, src_len + 1);
        sc->len = src_len;
      }
    }
    const GLchar *parts[1] = {src};
    GLint lengths[1] = {(GLint)src_len};
    real_glShaderSource(sh, 1, parts, lengths);
    free(src);
  } else {
    real_glShaderSource(sh, count, str, len);
  }
}

static void (*real_glDrawElements)(GLenum, GLsizei, GLenum, const void *);
static void (*real_glDrawArrays)(GLenum, GLint, GLsizei);

#define UNI_TEXMAT 1u
#define UNI_DIFFUSE 2u
#define UNI_ADDITIVE 4u

static void apply_uniform_defaults(void);
static void uni_note_write(GLint loc, unsigned bit);
static void uni_forget(GLuint prog);
static void uni_reset(GLuint prog);

static GLuint g_uni_cur;

static void (*real_glBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
static void (*real_glBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *);
void hook_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
  port_ensure_engine_context();
  if (!real_glBufferData)
    real_glBufferData = (void (*)(GLenum, GLsizeiptr, const void *, GLenum))gl_real("glBufferData");
  if (real_glBufferData) real_glBufferData(target, size, data, usage);
}
void hook_glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void *data) {
  port_ensure_engine_context();
  if (!real_glBufferSubData)
    real_glBufferSubData =
        (void (*)(GLenum, GLintptr, GLsizeiptr, const void *))gl_real("glBufferSubData");
  if (real_glBufferSubData) real_glBufferSubData(target, off, size, data);
}

static void *(*real_glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
void *hook_glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access) {
  port_ensure_engine_context();
  if (!real_glMapBufferRange)
    real_glMapBufferRange =
        (void *(*)(GLenum, GLintptr, GLsizeiptr, GLbitfield))gl_real("glMapBufferRange");
  return real_glMapBufferRange ? real_glMapBufferRange(target, off, len, access) : NULL;
}

void hook_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
  if (!real_glDrawElements) real_glDrawElements = gl_real("glDrawElements");
  port_ensure_engine_context();
  apply_uniform_defaults();
  real_glDrawElements(mode, count, type, indices);
}

void hook_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
  if (!real_glDrawArrays) real_glDrawArrays = gl_real("glDrawArrays");
  port_ensure_engine_context();
  apply_uniform_defaults();
  real_glDrawArrays(mode, first, count);
}

static void (*real_glCompressedTexImage2D)(
    GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
void hook_glCompressedTexImage2D(GLenum target,
                                 GLint level,
                                 GLenum ifmt,
                                 GLsizei w,
                                 GLsizei h,
                                 GLint border,
                                 GLsizei size,
                                 const void *data) {
  port_ensure_engine_context();
  if (!real_glCompressedTexImage2D) real_glCompressedTexImage2D = gl_real("glCompressedTexImage2D");
  real_glCompressedTexImage2D(target, level, ifmt, w, h, border, size, data);
}

static void (*real_glTexSubImage2D)(
    GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
void hook_glTexSubImage2D(GLenum target,
                          GLint level,
                          GLint x,
                          GLint y,
                          GLsizei w,
                          GLsizei h,
                          GLenum fmt,
                          GLenum type,
                          const void *data) {
  port_ensure_engine_context();
  if (!real_glTexSubImage2D) real_glTexSubImage2D = gl_real("glTexSubImage2D");
  real_glTexSubImage2D(target, level, x, y, w, h, fmt, type, data);
}

static void (*real_glTexImage2D)(
    GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
void hook_glTexImage2D(GLenum target,
                       GLint level,
                       GLint ifmt,
                       GLsizei w,
                       GLsizei h,
                       GLint border,
                       GLenum fmt,
                       GLenum type,
                       const void *data) {
  port_ensure_engine_context();
  if (!real_glTexImage2D) real_glTexImage2D = gl_real("glTexImage2D");
  real_glTexImage2D(target, level, ifmt, w, h, border, fmt, type, data);
}

typedef struct {
  GLuint prog;
  GLint texmat, diffuse, additive;
  unsigned written;
  unsigned seeded;
  unsigned resolved;
} uni_prog_t;

static uni_prog_t *g_uni_progs;
static int g_uni_n, g_uni_cap;

static int g_uni_last = -1;

static GLint uni_locate(GLuint prog, const char *name) {
  static GLint (*real)(GLuint, const char *) = NULL;
  if (!real) real = gl_real("glGetUniformLocation");
  return real ? real(prog, name) : -1;
}

static uni_prog_t *uni_slot(GLuint prog) {
  if (!prog) return NULL;

  if (g_uni_last >= 0 && g_uni_last < g_uni_n && g_uni_progs[g_uni_last].prog == prog)
    return &g_uni_progs[g_uni_last];
  for (int i = 0; i < g_uni_n; i++)
    if (g_uni_progs[i].prog == prog) {
      g_uni_last = i;
      return &g_uni_progs[i];
    }
  if (g_uni_n == g_uni_cap) {
    int cap = g_uni_cap ? g_uni_cap * 2 : 64;
    if (cap > 4096) return NULL;
    uni_prog_t *n = realloc(g_uni_progs, (size_t)cap * sizeof(*n));
    if (!n) return NULL;
    g_uni_progs = n;
    g_uni_cap = cap;
  }
  uni_prog_t *r = &g_uni_progs[g_uni_n++];
  memset(r, 0, sizeof(*r));
  r->prog = prog;
  r->texmat = uni_locate(prog, "TexMat");
  r->diffuse = uni_locate(prog, "DiffuseColor");
  r->additive = uni_locate(prog, "AdditiveColor");
  g_uni_last = g_uni_n - 1;
  return r;
}

static void uni_note_write(GLint loc, unsigned bit) {
  if (loc < 0 || !g_uni_cur) return;
  uni_prog_t *r = uni_slot(g_uni_cur);
  if (!r) return;
  if ((bit & UNI_TEXMAT) && loc == r->texmat) r->written |= UNI_TEXMAT;
  if ((bit & UNI_DIFFUSE) && loc == r->diffuse) r->written |= UNI_DIFFUSE;
  if ((bit & UNI_ADDITIVE) && loc == r->additive) r->written |= UNI_ADDITIVE;
}

static void uni_reset(GLuint prog) {
  for (int i = 0; i < g_uni_n; i++)
    if (g_uni_progs[i].prog == prog) {
      uni_prog_t *r = &g_uni_progs[i];
      r->written = r->seeded = r->resolved = 0;
      r->texmat = uni_locate(prog, "TexMat");
      r->diffuse = uni_locate(prog, "DiffuseColor");
      r->additive = uni_locate(prog, "AdditiveColor");
    }
}

static void uni_forget(GLuint prog) {
  for (int i = 0; i < g_uni_n; i++)
    if (g_uni_progs[i].prog == prog) {
      uni_prog_t *r = &g_uni_progs[i];
      r->texmat = r->diffuse = r->additive = -1;
      r->resolved = UNI_TEXMAT | UNI_DIFFUSE | UNI_ADDITIVE;
    }
}

static void apply_uniform_defaults(void) {
  GLint cur = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &cur);
  if (!cur) return;
  g_uni_cur = (GLuint)cur;
  uni_prog_t *r = uni_slot(g_uni_cur);
  if (!r) return;

  unsigned todo = (UNI_TEXMAT | UNI_DIFFUSE | UNI_ADDITIVE) & ~r->resolved;
  if (!todo) return;

  struct {
    unsigned bit;
    GLint loc;
  } slots[3] = {
      {UNI_TEXMAT, r->texmat},
      {UNI_DIFFUSE, r->diffuse},
      {UNI_ADDITIVE, r->additive},
  };
  for (int i = 0; i < 3; i++) {
    unsigned bit = slots[i].bit;
    GLint loc = slots[i].loc;
    if (!(todo & bit)) continue;
    if (loc < 0) {
      r->resolved |= bit;
      continue;
    }
    if (r->written & bit) {
      r->resolved |= bit;
      continue;
    }
    if (bit == UNI_TEXMAT) {
      const GLfloat id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      glUniformMatrix4fv(loc, 1, GL_FALSE, id);
    } else if (bit == UNI_DIFFUSE) {
      r->resolved |= bit;
      continue;
    } else {
      glUniform4f(loc, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    r->seeded |= bit;
    r->resolved |= bit;
  }
}

static void (*real_glUniform4fv)(GLint, GLsizei, const GLfloat *);
void hook_glUniform4fv(GLint loc, GLsizei count, const GLfloat *v) {
  if (!real_glUniform4fv) real_glUniform4fv = gl_real("glUniform4fv");
  uni_note_write(loc, UNI_DIFFUSE | UNI_ADDITIVE);
  real_glUniform4fv(loc, count, v);
}

static void (*real_glUniform3fv)(GLint, GLsizei, const GLfloat *);
void hook_glUniform3fv(GLint loc, GLsizei count, const GLfloat *v) {
  if (!real_glUniform3fv) real_glUniform3fv = gl_real("glUniform3fv");

  uni_note_write(loc, UNI_DIFFUSE | UNI_ADDITIVE);
  real_glUniform3fv(loc, count, v);
}

static void (*real_glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *);
void hook_glUniformMatrix4fv(GLint loc, GLsizei count, GLboolean transpose, const GLfloat *v) {
  if (!real_glUniformMatrix4fv) real_glUniformMatrix4fv = gl_real("glUniformMatrix4fv");
  uni_note_write(loc, UNI_TEXMAT);
  real_glUniformMatrix4fv(loc, count, transpose, v);
}

static void (*real_glUseProgram)(GLuint);
void hook_glUseProgram(GLuint prog) {
  if (!real_glUseProgram) real_glUseProgram = gl_real("glUseProgram");
  g_uni_cur = prog;
  if (real_glUseProgram) real_glUseProgram(prog);
}

static void (*real_glDeleteProgram)(GLuint);
void hook_glDeleteProgram(GLuint prog) {
  if (!real_glDeleteProgram) real_glDeleteProgram = gl_real("glDeleteProgram");
  uni_forget(prog);
  if (g_uni_cur == prog) g_uni_cur = 0;
  if (real_glDeleteProgram) real_glDeleteProgram(prog);
}

#define MAX_PROGRAM_TRACK 1024
#define MAX_PROG_SHADERS 8
typedef struct {
  GLuint prog;
  GLuint sh[MAX_PROG_SHADERS];
  int n;
} program_track_t;
static program_track_t g_program_track[MAX_PROGRAM_TRACK];

static program_track_t *program_track_slot(GLuint p) {
  for (int i = 0; i < MAX_PROGRAM_TRACK; i++)
    if (g_program_track[i].prog == p) return &g_program_track[i];
  for (int i = 0; i < MAX_PROGRAM_TRACK; i++)
    if (!g_program_track[i].prog) {
      g_program_track[i].prog = p;
      return &g_program_track[i];
    }
  return NULL;
}

static void (*real_glAttachShader)(GLuint, GLuint);
void hook_glAttachShader(GLuint prog, GLuint sh) {
  if (!real_glAttachShader) real_glAttachShader = gl_real("glAttachShader");
  program_track_t *p = program_track_slot(prog);
  if (p && p->n < MAX_PROG_SHADERS) p->sh[p->n++] = sh;
  real_glAttachShader(prog, sh);
}

static int ident_char(char c) {
  return isalnum((unsigned char)c) || c == '_';
}

static size_t append_replaced(
    char *out, size_t o, const char *line, size_t l, const char *name, const char *repl) {
  size_t nl = strlen(name), rl = strlen(repl);
  for (size_t i = 0; i < l;) {
    if ((i == 0 || !ident_char(line[i - 1])) && i + nl <= l && !strncmp(line + i, name, nl) &&
        (i + nl == l || !ident_char(line[i + nl]))) {
      memcpy(out + o, repl, rl);
      o += rl;
      i += nl;
    } else {
      out[o++] = line[i++];
    }
  }
  return o;
}

static char *patch_fragment_varying(const char *src, const char *name, size_t *out_len) {
  const char *repl = "1.0";
  const char *p = src;
  while ((p = strstr(p, "varying")) != NULL) {
    const char *e = strchr(p, '\n');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    char line[512];
    if (l < sizeof(line)) {
      memcpy(line, p, l);
      line[l] = 0;
      char *q = line, *found = NULL;
      while ((q = strstr(q, name)) != NULL) {
        if ((q == line || !ident_char(q[-1])) && !ident_char(q[strlen(name)])) {
          found = q;
          break;
        }
        q += strlen(name);
      }
      if (found) {
        if (strstr(line, "vec4"))
          repl = "vec4(1.0)";
        else if (strstr(line, "vec3"))
          repl = "vec3(1.0)";
        else if (strstr(line, "vec2"))
          repl = "vec2(1.0)";
        break;
      }
    }
    p += 7;
  }

  size_t cap = strlen(src) + strlen(repl) * 16 + 64;
  char *out = malloc(cap);
  if (!out) return NULL;
  size_t o = 0;
  p = src;
  while (*p) {
    const char *e = strchr(p, '\n');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    int drop = 0;
    char line[1024];
    if (l < sizeof(line)) {
      memcpy(line, p, l);
      line[l] = 0;
      if (strstr(line, "varying")) {
        char *q = line;
        while ((q = strstr(q, name)) != NULL) {
          if ((q == line || !ident_char(q[-1])) && !ident_char(q[strlen(name)])) {
            drop = 1;
            break;
          }
          q += strlen(name);
        }
      }
    }
    if (drop) {
      out[o++] = '\n';
    } else {
      o = append_replaced(out, o, p, l, name, repl);
      if (e) out[o++] = '\n';
    }
    p = e ? e + 1 : p + l;
  }
  out[o] = 0;
  *out_len = o;
  return out;
}

static int link_error_varying(const char *log, char *name, size_t n) {
  const char *p = strstr(log, "fragment shader input `");
  if (!p) return 0;
  p += strlen("fragment shader input `");
  const char *e = strchr(p, '\'');
  if (!e || (size_t)(e - p) >= n) return 0;
  memcpy(name, p, (size_t)(e - p));
  name[e - p] = 0;
  return 1;
}

void hook_glLinkProgram(GLuint prog) {
  if (!real_glLinkProgram) real_glLinkProgram = gl_real("glLinkProgram");
  real_glLinkProgram(prog);

  GLint ok = 0;
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  char log[4096] = {0};
  if (!ok) glGetProgramInfoLog(prog, sizeof(log), NULL, log);

  for (int attempt = 0; !ok && attempt < 4; attempt++) {
    char name[128];
    if (!link_error_varying(log, name, sizeof(name))) break;
    program_track_t *pt = program_track_slot(prog);
    if (!pt) break;
    GLuint fs = 0;
    for (int i = 0; i < pt->n; i++) {
      GLint type = 0;
      glGetShaderiv(pt->sh[i], GL_SHADER_TYPE, &type);
      if (type == GL_FRAGMENT_SHADER) {
        fs = pt->sh[i];
        break;
      }
    }
    if (!fs) break;
    shader_cache_t *sc = shader_cache_slot(fs);
    if (!sc || !sc->src) break;

    size_t plen = 0;
    char *patched = patch_fragment_varying(sc->src, name, &plen);
    if (!patched) break;

    static GLuint (*real_create)(GLenum);
    static void (*real_delete)(GLuint);
    static void (*real_detach)(GLuint, GLuint);
    if (!real_create) real_create = gl_real("glCreateShader");
    if (!real_delete) real_delete = gl_real("glDeleteShader");
    if (!real_detach) real_detach = gl_real("glDetachShader");
    if (!real_glAttachShader) real_glAttachShader = gl_real("glAttachShader");
    if (!real_glShaderSource) real_glShaderSource = gl_real("glShaderSource");
    if (!real_glLinkProgram) real_glLinkProgram = gl_real("glLinkProgram");
    GLuint ns = real_create(GL_FRAGMENT_SHADER);
    const GLchar *parts[1] = {patched};
    GLint lengths[1] = {(GLint)plen};
    real_glShaderSource(ns, 1, parts, lengths);
    if (!real_glCompileShader) real_glCompileShader = gl_real("glCompileShader");
    real_glCompileShader(ns);
    free(patched);

    GLint cok = 0;
    glGetShaderiv(ns, GL_COMPILE_STATUS, &cok);
    if (!cok) {
      char clog[2048];
      glGetShaderInfoLog(ns, sizeof(clog), NULL, clog);
      fprintf(
          stderr, "[link] patched fragment shader for `%s` failed to compile: %s\n", name, clog);
      real_delete(ns);
      break;
    }
    real_detach(prog, fs);
    real_glAttachShader(prog, ns);
    real_glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
      glGetProgramInfoLog(prog, sizeof(log), NULL, log);
      real_detach(prog, ns);
      real_glAttachShader(prog, fs);
      real_delete(ns);
    } else {
      for (int i = 0; i < pt->n; i++)
        if (pt->sh[i] == fs) pt->sh[i] = ns;
    }
  }

  uni_reset(prog);
}

static double (*real_strtod)(const char *, char **);
static double b_strtod(const char *s, char **end) {
  if (!real_strtod) real_strtod = dlsym(RTLD_DEFAULT, "strtod");
  if (!s || (uintptr_t)s < 0x10000) {
    if (end) *end = (char *)s;
    return 0.0;
  }
  return real_strtod(s, end);
}

static int b_getaddrinfo(const char *node, const char *svc, const void *hints, void **res) {
  (void)svc;
  (void)hints;
  if ((iap_offline_enabled() || iap_glot_redirect_enabled()) &&
      iap_fake_getaddrinfo(node, svc, hints, res))
    return 0;
  if (res) *res = NULL;
  return 4;
}
static void b_freeaddrinfo(void *res) {
  free(res);
}
static void *b_gethostbyname(const char *name) {
  void *he = NULL;
  if ((iap_offline_enabled() || iap_glot_redirect_enabled()) && iap_fake_gethostbyname(name, &he))
    return he;
  return NULL;
}

static void b_free(void *p) {
  port_fill_invalidate(p);
  free(p);
}

static const unsigned char *w_glGetString(unsigned name) {
  static const unsigned char *(*real)(unsigned) = NULL;
  if (!real) real = gl_real("glGetString");

  if (name == 0x1F00 && getenv("GV_GL_VENDOR"))
    return (const unsigned char *)getenv("GV_GL_VENDOR");
  if (name == 0x1F01 && getenv("GV_GL_RENDERER"))
    return (const unsigned char *)getenv("GV_GL_RENDERER");

  const unsigned char *r = NULL;
  if (!(name == 0x1F03 && port_opengles_version() >= 0x30000)) r = real ? real(name) : NULL;

  if (name == 0x1F03 && (!r || !*r)) {
    static char *buf;
    if (!buf) {
      GLint n = 0;
      glGetIntegerv(0x821D, &n);
      const unsigned char *(*geti)(unsigned, unsigned) = gl_real("glGetStringi");
      size_t cap = 256, len = 0;
      buf = calloc(1, cap);
      for (GLint i = 0; geti && buf && i < n; i++) {
        const char *e = (const char *)geti(0x1F03, (unsigned)i);
        if (!e) continue;
        size_t el = strlen(e);
        if (len + el + 2 > cap) {
          cap = (len + el + 2) * 2;
          buf = realloc(buf, cap);
          if (!buf) break;
        }
        memcpy(buf + len, e, el);
        len += el;
        buf[len++] = ' ';
        buf[len] = 0;
      }
    }
    if (buf && *buf) r = (const unsigned char *)buf;
  }
  return r ? r : (const unsigned char *)"";
}

void imports_init(void) {
  ctype_init();
  b_tolower_tab[0] = b_toupper_tab[0] = 0;
  for (int c = 0; c < 256; c++) {
    b_tolower_tab[1 + c] = (int16_t)(c < 128 ? tolower(c) : c);
    b_toupper_tab[1 + c] = (int16_t)(c < 128 ? toupper(c) : c);
  }
}

static unsigned my_eglSwapBuffers(void *dpy, void *surf) {
  (void)dpy;
  (void)surf;
  port_swap_buffers();
  return 1;
}

DynLibFunction dynlib_functions[] = {
    {"__sF", (uintptr_t)bionic_sF},
    {"fprintf", (uintptr_t)w_fprintf},
    {"vfprintf", (uintptr_t)w_vfprintf},
    {"fwrite", (uintptr_t)w_fwrite},
    {"fputs", (uintptr_t)w_fputs},
    {"fputc", (uintptr_t)w_fputc},
    {"fflush", (uintptr_t)w_fflush},
    {"fopen", (uintptr_t)w_fopen},
    {"eglSwapBuffers", (uintptr_t)my_eglSwapBuffers},
    {"__errno", (uintptr_t)bionic___errno},
    {"__assert2", (uintptr_t)b_assert2},
    {"__android_log_print", (uintptr_t)b_android_log},
    {"__android_log_vprint", (uintptr_t)b_android_log_v},
    {"__swbuf", (uintptr_t)b_swbuf},
    {"__fpclassifyd", (uintptr_t)b_fpclassify},
    {"free", (uintptr_t)b_free},
    {"getaddrinfo", (uintptr_t)b_getaddrinfo},
    {"freeaddrinfo", (uintptr_t)b_freeaddrinfo},
    {"gethostbyname", (uintptr_t)b_gethostbyname},
    {"strtod", (uintptr_t)b_strtod},
    {"glDrawElements", (uintptr_t)hook_glDrawElements},
    {"glDrawArrays", (uintptr_t)hook_glDrawArrays},
    {"glUniform4fv", (uintptr_t)hook_glUniform4fv},
    {"glActiveTexture", (uintptr_t)&glActiveTexture},
    {"glUseProgram", (uintptr_t)hook_glUseProgram},
    {"glDeleteProgram", (uintptr_t)hook_glDeleteProgram},
    {"glGenTextures", (uintptr_t)&glGenTextures},
    {"glDeleteTextures", (uintptr_t)&glDeleteTextures},
    {"glUniformMatrix4fv", (uintptr_t)hook_glUniformMatrix4fv},
    {"glUniform3fv", (uintptr_t)hook_glUniform3fv},
    {"glUniform4iv", (uintptr_t)&glUniform4iv},
    {"glUniform1i", (uintptr_t)&glUniform1i},
    {"glCompressedTexImage2D", (uintptr_t)hook_glCompressedTexImage2D},
    {"glTexImage2D", (uintptr_t)hook_glTexImage2D},
    {"glTexSubImage2D", (uintptr_t)hook_glTexSubImage2D},
    {"glShaderSource", (uintptr_t)hook_glShaderSource},
    {"glLinkProgram", (uintptr_t)hook_glLinkProgram},
    {"glAttachShader", (uintptr_t)hook_glAttachShader},
    {"glGetIntegerv", (uintptr_t)&glGetIntegerv},

    {"glBindBuffer", (uintptr_t)&glBindBuffer},
    {"glBindFramebuffer", (uintptr_t)&glBindFramebuffer},
    {"glBindRenderbuffer", (uintptr_t)&glBindRenderbuffer},
    {"glBlendColor", (uintptr_t)&glBlendColor},
    {"glBlendEquation", (uintptr_t)&glBlendEquation},
    {"glBlendFunc", (uintptr_t)&glBlendFunc},
    {"glBufferData", (uintptr_t)hook_glBufferData},
    {"glBufferSubData", (uintptr_t)hook_glBufferSubData},
    {"glCheckFramebufferStatus", (uintptr_t)&glCheckFramebufferStatus},
    {"glClearColor", (uintptr_t)&glClearColor},
    {"glClearDepthf", (uintptr_t)&glClearDepthf},
    {"glClearStencil", (uintptr_t)&glClearStencil},
    {"glColorMask", (uintptr_t)&glColorMask},
    {"glCompressedTexSubImage2D", (uintptr_t)&glCompressedTexSubImage2D},
    {"glCopyTexSubImage2D", (uintptr_t)&glCopyTexSubImage2D},
    {"glCreateProgram", (uintptr_t)&glCreateProgram},
    {"glCreateShader", (uintptr_t)&glCreateShader},
    {"glDeleteShader", (uintptr_t)&glDeleteShader},
    {"glCullFace", (uintptr_t)&glCullFace},
    {"glDeleteBuffers", (uintptr_t)&glDeleteBuffers},
    {"glDeleteFramebuffers", (uintptr_t)&glDeleteFramebuffers},
    {"glDeleteRenderbuffers", (uintptr_t)&glDeleteRenderbuffers},
    {"glDepthFunc", (uintptr_t)&glDepthFunc},
    {"glDepthMask", (uintptr_t)&glDepthMask},
    {"glDepthRangef", (uintptr_t)&glDepthRangef},
    {"glDisable", (uintptr_t)&glDisable},
    {"glDisableVertexAttribArray", (uintptr_t)&glDisableVertexAttribArray},
    {"glEnable", (uintptr_t)&glEnable},
    {"glEnableVertexAttribArray", (uintptr_t)&glEnableVertexAttribArray},
    {"glFinish", (uintptr_t)&glFinish},
    {"glFlush", (uintptr_t)&glFlush},
    {"glFramebufferRenderbuffer", (uintptr_t)&glFramebufferRenderbuffer},
    {"glFramebufferTexture2D", (uintptr_t)&glFramebufferTexture2D},
    {"glFrontFace", (uintptr_t)&glFrontFace},
    {"glGenBuffers", (uintptr_t)&glGenBuffers},
    {"glGenFramebuffers", (uintptr_t)&glGenFramebuffers},
    {"glGenRenderbuffers", (uintptr_t)&glGenRenderbuffers},
    {"glGenerateMipmap", (uintptr_t)&glGenerateMipmap},
    {"glGetActiveAttrib", (uintptr_t)&glGetActiveAttrib},
    {"glGetActiveUniform", (uintptr_t)&glGetActiveUniform},
    {"glGetAttribLocation", (uintptr_t)&glGetAttribLocation},
    {"glGetError", (uintptr_t)&glGetError},
    {"glGetFloatv", (uintptr_t)&glGetFloatv},
    {"glGetProgramInfoLog", (uintptr_t)&glGetProgramInfoLog},
    {"glGetProgramiv", (uintptr_t)&glGetProgramiv},
    {"glGetShaderInfoLog", (uintptr_t)&glGetShaderInfoLog},
    {"glGetShaderSource", (uintptr_t)&glGetShaderSource},
    {"glGetShaderiv", (uintptr_t)&glGetShaderiv},
    {"glLineWidth", (uintptr_t)&glLineWidth},
    {"glPixelStorei", (uintptr_t)&glPixelStorei},
    {"glPolygonOffset", (uintptr_t)&glPolygonOffset},
    {"glReadPixels", (uintptr_t)&glReadPixels},
    {"glRenderbufferStorage", (uintptr_t)&glRenderbufferStorage},
    {"glSampleCoverage", (uintptr_t)&glSampleCoverage},
    {"glScissor", (uintptr_t)&glScissor},
    {"glStencilFunc", (uintptr_t)&glStencilFunc},
    {"glStencilMask", (uintptr_t)&glStencilMask},
    {"glStencilOp", (uintptr_t)&glStencilOp},
    {"glTexParameterf", (uintptr_t)&glTexParameterf},
    {"glTexParameteri", (uintptr_t)&glTexParameteri},
    {"glUniform1f", (uintptr_t)&glUniform1f},
    {"glUniform1iv", (uintptr_t)&glUniform1iv},
    {"glUniform2fv", (uintptr_t)&glUniform2fv},
    {"glUniform2iv", (uintptr_t)&glUniform2iv},
    {"glUniform3iv", (uintptr_t)&glUniform3iv},
    {"glUniformMatrix2fv", (uintptr_t)&glUniformMatrix2fv},
    {"glUniformMatrix3fv", (uintptr_t)&glUniformMatrix3fv},
    {"glVertexAttrib4f", (uintptr_t)&glVertexAttrib4f},
    {"glVertexAttribPointer", (uintptr_t)&glVertexAttribPointer},
    {"glViewport", (uintptr_t)&glViewport},
    {"_ctype_", (uintptr_t)&b_ctype_tab},
    {"AAssetManager_fromJava", (uintptr_t)am_fromJava},
    {"AAssetManager_open", (uintptr_t)aa_open},
    {"AAsset_read", (uintptr_t)aa_read},
    {"AAsset_close", (uintptr_t)aa_close},
    {"glGetString", (uintptr_t)w_glGetString},

    {"AAsset_read", (uintptr_t)aa_read},
    {"AAsset_seek", (uintptr_t)aa_seek32},
    {"AAsset_getLength", (uintptr_t)aa_getLength32},
    {"AAsset_getRemainingLength", (uintptr_t)aa_getRemainingLength32},
    {"AAssetManager_openDir", (uintptr_t)aad_open},
    {"AAssetDir_close", (uintptr_t)aad_close},
    {"AAssetDir_getNextFileName", (uintptr_t)aad_next},
    {"__page_size", (uintptr_t)&b_page_size},
    {"_tolower_tab_", (uintptr_t)&b_tolower_tab_ptr},
    {"_toupper_tab_", (uintptr_t)&b_toupper_tab_ptr},
    {"eglGetCurrentDisplay", (uintptr_t)eglGetCurrentDisplay_shim},
    {"eglGetCurrentSurface", (uintptr_t)eglGetCurrentSurface_shim},
    {"eglGetProcAddress", (uintptr_t)eglGetProcAddress_shim},
    {"slCreateEngine", (uintptr_t)slCreateEngine_shim},

    {"SL_IID_ENGINE", (uintptr_t)&sl_IID_ENGINE},
    {"SL_IID_PLAY", (uintptr_t)&sl_IID_PLAY},
    {"SL_IID_BUFFERQUEUE", (uintptr_t)&sl_IID_BUFFERQUEUE},
    {"pthread_equal", (uintptr_t)pthread_equal_fake},
    {"pthread_getschedparam", (uintptr_t)pthread_getschedparam_fake},
    {"pthread_setschedparam", (uintptr_t)pthread_setschedparam_fake},
    {"pthread_getspecific", (uintptr_t)pthread_getspecific_fake},
    {"pthread_setspecific", (uintptr_t)pthread_setspecific_fake},
    {"pthread_key_create", (uintptr_t)pthread_key_create_fake},
    {"pthread_key_delete", (uintptr_t)pthread_key_delete_fake},
    {"pthread_setname_np", (uintptr_t)pthread_setname_np_fake},
    {"pthread_mutexattr_init", (uintptr_t)&b_mutexattr_init},
    {"pthread_mutexattr_destroy", (uintptr_t)&b_mutexattr_destroy},
    {"pthread_mutexattr_settype", (uintptr_t)&b_mutexattr_settype},
    {"pthread_mutex_init", (uintptr_t)&b_mutex_init},
    {"pthread_mutex_lock", (uintptr_t)&b_mutex_lock},
    {"pthread_mutex_unlock", (uintptr_t)&b_mutex_unlock},
    {"pthread_mutex_trylock", (uintptr_t)&b_mutex_trylock},
    {"pthread_mutex_destroy", (uintptr_t)&b_mutex_destroy},
    {"pthread_cond_init", (uintptr_t)&b_cond_init},
    {"pthread_cond_wait", (uintptr_t)&b_cond_wait},
    {"pthread_cond_timedwait", (uintptr_t)&b_cond_timedwait},
    {"pthread_cond_signal", (uintptr_t)&b_cond_signal},
    {"pthread_cond_broadcast", (uintptr_t)&b_cond_broadcast},
    {"pthread_cond_destroy", (uintptr_t)&b_cond_destroy},
    {"pthread_once", (uintptr_t)&b_once},
    {"pthread_attr_init", (uintptr_t)&b_pthread_attr_init},
    {"pthread_attr_destroy", (uintptr_t)&b_pthread_attr_destroy},
    {"pthread_attr_setstacksize", (uintptr_t)&b_pthread_attr_setstacksize},
    {"pthread_attr_setdetachstate", (uintptr_t)&b_pthread_attr_setdetachstate},
    {"pthread_create", (uintptr_t)&b_pthread_create},
};
const int dynlib_functions_count = sizeof(dynlib_functions) / sizeof(dynlib_functions[0]);
