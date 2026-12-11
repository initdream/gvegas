#define _GNU_SOURCE
#include "patches.h"

#include <SDL2/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "so_util.h"

static pthread_mutex_t g_limit_io_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

static volatile unsigned g_async_posted, g_async_completed, g_async_short;

void stream_guard_report(void) {
  fprintf(stderr,
          "[async] posted=%u completed=%u short=%u\n",
          g_async_posted,
          g_async_completed,
          g_async_short);
}

static void install_splash_case(uintptr_t base) {
  uint8_t *p = (uint8_t *)(base + 0x64e86d);
  static const uint8_t want[6] = {0x8d, 0x83, 0xbd, 0x48, 0xa6, 0xff};
  static const uint8_t repl[6] = {0x8d, 0x83, 0x08, 0x3c, 0xa6, 0xff};
  so_make_text_writable();
  if (!memcmp(p, want, sizeof(want))) {
    memcpy(p, repl, sizeof(repl));
    fprintf(stderr, "[patch] matched splash texture name case\n");
  } else {
    fprintf(stderr, "[patch] splash compare site not found\n");
  }
  so_make_text_executable();
  so_flush_caches();
}

static uint8_t *port_alloc_cave(uintptr_t base) {
  const intptr_t hints[] = {0x04000000,
                            -0x04000000,
                            0x08000000,
                            -0x08000000,
                            0x10000000,
                            -0x10000000,
                            0x0c000000,
                            -0x0c000000,
                            0x18000000,
                            -0x18000000,
                            0x20000000,
                            -0x20000000};
  for (unsigned i = 0; i < sizeof(hints) / sizeof(hints[0]); i++) {
    void *hint = (void *)(((uintptr_t)((intptr_t)base + hints[i])) & ~(uintptr_t)4095);
    void *p = mmap(hint,
                   4096,
                   PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                   -1,
                   0);
    if (p != MAP_FAILED && p == hint) return (uint8_t *)p;
    if (p != MAP_FAILED) munmap(p, 4096);
  }

  return (uint8_t *)mmap(
      NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return MAP_FAILED;
}

static void install_apk_guard(uintptr_t base) {
  uint8_t *site = (uint8_t *)(base + 0x502824);
  static const uint8_t want[8] = {0x8b, 0x95, 0xb0, 0xfb, 0xff, 0xff, 0x89, 0x02};
  if (!memcmp(site, want, sizeof(want))) {
    uint8_t *cave = port_alloc_cave(base);
    int64_t rel = (int64_t)(uintptr_t)cave - (int64_t)(uintptr_t)(site + 5);
    if (cave != MAP_FAILED && rel >= INT32_MIN && rel <= INT32_MAX) {
      uint8_t *p = cave;
      p[0] = 0x85;
      p[1] = 0xc0;
      p[2] = 0x74;
      p[3] = 0x0d;
      p[4] = 0x8b;
      p[5] = 0x95;
      *(uint32_t *)(p + 6) = 0xfffffbb0;
      p[10] = 0x89;
      p[11] = 0x02;
      p[12] = 0xe9;
      *(int32_t *)(p + 13) = (int32_t)((base + 0x50282c) - (uintptr_t)(p + 17));
      p[17] = 0x31;
      p[18] = 0xff;
      p[19] = 0xe9;
      *(int32_t *)(p + 20) = (int32_t)((base + 0x5028b0) - (uintptr_t)(p + 24));
      so_make_text_writable();
      site[0] = 0xe9;
      *(int32_t *)(site + 1) = (int32_t)rel;
      site[5] = 0x90;
      site[6] = 0x90;
      site[7] = 0x90;
      so_make_text_executable();
      so_flush_caches();
      fprintf(stderr, "[patch] guarded APK zip open\n");
    }
  }
}

extern int aa_asset_read_async(
    void *, void *, unsigned, unsigned, void (*)(int, int, void *, void *), void *);
extern int aa_asset_read_async5(
    void *, void *, unsigned, void (*)(int, int, void *, void *), void *);

static void install_asset_async(uintptr_t base) {
  struct {
    uintptr_t slot;
    uint32_t want;
    uint32_t repl;
    const char *what;
  } sites[] = {
      {base + 0x205ebf8,
       (uint32_t)(base + 0x8ad560),
       (uint32_t)(uintptr_t)aa_asset_read_async5,
       "5-arg"},
      {base + 0x205ebfc,
       (uint32_t)(base + 0x8ad570),
       (uint32_t)(uintptr_t)aa_asset_read_async,
       "6-arg"},
  };
  size_t ps = sysconf(_SC_PAGESIZE);
  int n = 0;
  for (unsigned i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
    uint32_t cur = *(uint32_t *)sites[i].slot;
    if (cur != sites[i].want) {
      fprintf(stderr,
              "[patch] asset async %s: slot holds %08x, want %08x\n",
              sites[i].what,
              cur,
              sites[i].want);
      continue;
    }
    uintptr_t page = sites[i].slot & ~(ps - 1);
    if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE) != 0) continue;
    *(uint32_t *)sites[i].slot = sites[i].repl;
    mprotect((void *)page, ps, PROT_READ);
    __builtin___clear_cache((char *)sites[i].slot, (char *)sites[i].slot + 4);
    n++;
  }
  fprintf(stderr, "[patch] AAsset async reads implemented (%d slots)\n", n);
}

typedef struct {
  void (*cb)(int, int, void *, void *);
  void *user;
  int called;
} async_ctx;

static void async_trampoline(int bytes, int err, void *file, void *user) {
  async_ctx *c = (async_ctx *)user;
  if (!c || c->called) return;
  c->called = 1;
  g_async_completed++;
  if (c->cb) c->cb(bytes, err, file, c->user);
}

__attribute__((force_align_arg_pointer)) static int port_limit_read_async(
    void *self,
    void *buf,
    unsigned size,
    uint32_t off,
    void (*cb)(int, int, void *, void *),
    void *user) {
  pthread_mutex_lock(&g_limit_io_lock);
  uint32_t base = *(uint32_t *)((char *)self + 0x14);
  uint32_t limit = *(uint32_t *)((char *)self + 0x18);
  void *under = *(void **)((char *)self + 0x1c);
  uint32_t at = base + off;
  g_async_posted++;
  *(uint32_t *)((char *)self + 0x20) = at;

  if ((int32_t)at >= (int32_t)limit) {
    static unsigned logged;
    logged++;
    g_async_short++;
    if (logged <= 20 || (logged & 0x3FF) == 0)
      fprintf(stderr,
              "[async] short read base=%u limit=%u off=0x%x size=%u "
              "caller=so+0x%lx (n=%u)\n",
              base,
              limit,
              off,
              size,
              (unsigned long)((uintptr_t)__builtin_return_address(0) - (uintptr_t)text_base),
              logged);
    g_async_completed++;
    if (cb) cb(0, 1, under ? under : self, user);
    pthread_mutex_unlock(&g_limit_io_lock);
    return 0;
  }

  unsigned n = size;
  if ((int32_t)limit <= (int32_t)(at + n)) n = limit - at;

  int r = 0;
  if (under && n) {
    void **vt = *(void ***)under;
    int (*rf)(void *, void *, unsigned, uint32_t, void (*)(int, int, void *, void *), void *) =
        vt ? (int (*)(
                 void *, void *, unsigned, uint32_t, void (*)(int, int, void *, void *), void *))
                 vt[5]
           : NULL;
    if (rf) {
      async_ctx ctx = {cb, user, 0};
      r = rf(under, buf, n, at, async_trampoline, &ctx);
      if (!ctx.called) {
        g_async_completed++;
        if (cb) cb(0, 1, under, user);
      }
    } else {
      g_async_completed++;
      if (cb) cb(0, 1, under ? under : self, user);
    }
  } else {
    g_async_completed++;
    if (cb) cb(0, 1, under ? under : self, user);
  }
  *(uint32_t *)((char *)self + 0x20) += n;
  pthread_mutex_unlock(&g_limit_io_lock);
  return r;
}

static void install_limit_async_guard(uintptr_t base) {
  uint8_t *site = (uint8_t *)(base + 0xe9ea10);
  static const uint8_t want[6] = {0x8d, 0x64, 0x24, 0xd4, 0x31, 0xc0};
  if (memcmp(site, want, sizeof(want))) {
    fprintf(stderr,
            "[patch] limit async guard: site mismatch "
            "(%02x %02x %02x %02x %02x %02x)\n",
            site[0],
            site[1],
            site[2],
            site[3],
            site[4],
            site[5]);
    return;
  }
  hook_x86((uintptr_t)site, (uintptr_t)port_limit_read_async);
  fprintf(stderr, "[patch] guaranteed async read completion installed\n");
}

__attribute__((force_align_arg_pointer)) static int port_limit_seek_inner(void *self,
                                                                          int a2,
                                                                          int a3) {
  uint32_t *f = (uint32_t *)self;
  void *under = *(void **)((char *)self + 0x1c);
  if (!under) return 0;
  void **vt = *(void ***)under;
  int (*seekfn)(void *, int, int) = (int (*)(void *, int, int))vt[6];
  if (!seekfn) return 0;
  if (!a3) {
    int64_t target = (int64_t)a2 + (int64_t)f[5];
    if (target < 0 || target > (int64_t)f[6]) return 0;
    f[8] = (uint32_t)target;
    return seekfn(under, (int)target, 0);
  }
  seekfn(under, (int)f[8], 0);
  int64_t np = (int64_t)f[8] + a2;
  if (np > (int64_t)f[6]) np = f[6];
  f[8] = (uint32_t)np;
  return seekfn(under, (int)np, 0);
}

__attribute__((force_align_arg_pointer)) static int port_limit_seek(void *self, int a2, int a3) {
  pthread_mutex_lock(&g_limit_io_lock);
  int r = port_limit_seek_inner(self, a2, a3);
  pthread_mutex_unlock(&g_limit_io_lock);
  return r;
}

static void install_limit_seek_fix(uintptr_t base) {
  uint8_t *site = (uint8_t *)(base + 0xe9ea90);
  static const uint8_t want[8] = {0x8d, 0x64, 0x24, 0xd4, 0x89, 0x74, 0x24, 0x20};
  if (memcmp(site, want, sizeof(want))) {
    fprintf(stderr,
            "[patch] limit seek fix: site mismatch (%02x %02x %02x %02x)\n",
            site[0],
            site[1],
            site[2],
            site[3]);
    return;
  }
  hook_x86((uintptr_t)site, (uintptr_t)port_limit_seek);
  fprintf(stderr, "[patch] drift-free CLimitReadFile::seek installed\n");
}

__attribute__((force_align_arg_pointer)) static int port_limit_read(void *self,
                                                                    void *buf,
                                                                    unsigned int size) {
  uint32_t *f = (uint32_t *)self;
  void *under = *(void **)((char *)self + 0x1c);
  if (!under) return 0;
  void **vt = *(void ***)under;
  int (*getpos)(void *) = (int (*)(void *))vt[9];
  int (*seekfn)(void *, int, int) = (int (*)(void *, int, int))vt[6];
  int (*readfn)(void *, void *, unsigned int) = (int (*)(void *, void *, unsigned int))vt[3];
  if (!getpos || !seekfn || !readfn) return 0;
  pthread_mutex_lock(&g_limit_io_lock);
  int v4 = getpos(under);
  if ((int)f[8] != v4) {
    seekfn(under, (int)f[8], 0);
    v4 = (int)f[8];
  }
  int result = 0;
  if (v4 < (int)f[6]) {
    unsigned int n = size;
    if ((int)f[6] <= v4 + (int)n) n = (unsigned int)((int)f[6] - v4);
    result = readfn(under, buf, n);
    f[8] += (uint32_t)result;
  }
  pthread_mutex_unlock(&g_limit_io_lock);
  return result;
}

static void install_limit_read_fix(uintptr_t base) {
  uint8_t *fn = (uint8_t *)(base + 0xe9e920);
  static const uint8_t want[4] = {0x8d, 0x64, 0x24, 0xe4};
  if (memcmp(fn, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] limit read: unexpected bytes, skipped\n");
    return;
  }
  hook_x86((uintptr_t)fn, (uintptr_t)port_limit_read);
  fprintf(stderr, "[patch] limit read serialized (IO lock)\n");
}

static uintptr_t g_profile_base;
static void (*g_profile_setup_real)(void);
static void *g_profile_fallback;

static void profile_setup_guard(void) {
  if (g_profile_setup_real) g_profile_setup_real();
  int *index = (int *)(g_profile_base + 0x20bad70);
  void **table = (void **)(g_profile_base + 0x20d90f0);
  int *count = (int *)(g_profile_base + 0x20d9100);
  fprintf(stderr, "[patch] device profile: index=%d table=%p count=%d\n", *index, *table, *count);
  if (*index < 0) {
    if (!*table || *count <= 0) {
      if (!g_profile_fallback) g_profile_fallback = calloc(1, 0x21c);
      *table = g_profile_fallback;
      *count = 1;
    }
    *index = 0;
  }
  {
    const char *pi = getenv("GV_PROFILE_INDEX");
    int want = pi ? atoi(pi) : 49;
    if (want >= 0 && *table && want < *count && want != *index) {
      fprintf(stderr, "[patch] device profile index %d -> %d\n", *index, want);
      *index = want;
    }
  }
}

static void install_profile_fallback(uintptr_t base) {
  g_profile_base = base;
  uint8_t *fn = (uint8_t *)(base + 0xbaaf50);
  static const uint8_t want[15] = {
      0x55, 0x57, 0x56, 0x53, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x81, 0xc3, 0x00, 0x00, 0x00, 0x00};

  if (fn[0] != 0x55 || fn[1] != 0x57 || fn[2] != 0x56 || fn[3] != 0x53 || fn[4] != 0xe8 ||
      fn[9] != 0x81 || fn[10] != 0xc3) {
    fprintf(stderr, "[patch] device-profile fallback: site mismatch, skipped\n");
    return;
  }
  (void)want;
  uint8_t *cave = port_alloc_cave(base);
  if (cave == MAP_FAILED) {
    fprintf(stderr, "[patch] device-profile fallback: no cave\n");
    return;
  }
  uint8_t *p = cave;
  memcpy(p, fn, 4);
  p += 4;
  *p++ = 0xbb;
  *(uint32_t *)p = (uint32_t)(uintptr_t)(fn + 9);
  p += 4;
  *p++ = 0x81;
  *p++ = 0xc3;
  *(uint32_t *)p = *(uint32_t *)(fn + 11);
  p += 4;
  *p++ = 0xe9;
  *(int32_t *)p = (int32_t)((uintptr_t)(fn + 15) - (uintptr_t)(p + 4));
  p += 4;
  __builtin___clear_cache((char *)cave, (char *)p);
  g_profile_setup_real = (void (*)(void))cave;
  hook_x86((uintptr_t)fn, (uintptr_t)profile_setup_guard);
  fprintf(stderr, "[patch] installed device-profile fallback (entry long-hook)\n");
}

static void *install_pic_long_hook(uintptr_t base, uintptr_t fn_off, void *repl) {
  uint8_t *fn = (uint8_t *)(base + fn_off);
  if (fn[0] != 0x55 || fn[1] != 0x57 || fn[2] != 0x56 || fn[3] != 0x53 || fn[4] != 0xe8 ||
      fn[9] != 0x81 || fn[10] != 0xc3) {
    fprintf(
        stderr, "[patch] long-hook at so+0x%lx: site mismatch, skipped\n", (unsigned long)fn_off);
    return NULL;
  }
  uint8_t *cave = port_alloc_cave(base);
  if (cave == MAP_FAILED) return NULL;
  uint8_t *p = cave;
  memcpy(p, fn, 4);
  p += 4;
  *p++ = 0xbb;
  *(uint32_t *)p = (uint32_t)(uintptr_t)(fn + 9);
  p += 4;
  *p++ = 0x81;
  *p++ = 0xc3;
  *(uint32_t *)p = *(uint32_t *)(fn + 11);
  p += 4;
  *p++ = 0xe9;
  *(int32_t *)p = (int32_t)((uintptr_t)(fn + 15) - (uintptr_t)(p + 4));
  p += 4;
  __builtin___clear_cache((char *)cave, (char *)p);
  hook_x86((uintptr_t)fn, (uintptr_t)repl);
  return cave;
}

static void (*g_xmldata_load_real)(void *, const char *, int);

static void seed_xml_tables(uintptr_t base) {
  struct {
    uint32_t slot, count_slot, size, n;
  } tabs[] = {
      {0x20d9270, 0x20d9280, 40, 9},
      {0x20d91f0, 0x20d9200, 20, 1},
  };
  for (unsigned i = 0; i < sizeof(tabs) / sizeof(tabs[0]); i++) {
    void **table = (void **)(base + tabs[i].slot);
    int *count = (int *)(base + tabs[i].count_slot);
    if (*table || *count > 0) continue;
    void *mem = calloc(tabs[i].n, tabs[i].size);
    if (mem) *table = mem;
  }
}

static void xmldata_load_guard(void *dm, const char *dir, int flag) {
  if (g_xmldata_load_real) g_xmldata_load_real(dm, dir, flag);
  seed_xml_tables(g_profile_base);
}

static void install_xml_seed(uintptr_t base) {
  g_xmldata_load_real = (void (*)(void *, const char *, int))install_pic_long_hook(
      base, 0xade030, (void *)xmldata_load_guard);
  fprintf(stderr, "[patch] seeded empty xml tables after load (entry long-hook)\n");
}

static void install_streamlog_nop(uintptr_t base) {
  uint8_t *w1 = (uint8_t *)(base + 0x9f7587);
  uint8_t *w2 = (uint8_t *)(base + 0x9f7593);
  if (w1[0] == 0xe8 && w2[0] == 0xe8) {
    so_make_text_writable();
    memset(w1, 0x90, 5);
    memset(w2, 0x90, 5);
    so_make_text_executable();
    so_flush_caches();
    fprintf(stderr, "[patch] NOPped animation-streaming-reset log calls\n");
  } else {
    fprintf(stderr, "[patch] streamlog sites mismatch (%02x %02x), left alone\n", w1[0], w2[0]);
  }
}

static uint8_t *g_page_bitmap;
static unsigned g_anim_invalid_hits;
static int g_anim_debug;
static int range_valid(const void *p, size_t len);

static void anim_debug_log(
    const char *what, void *self, const void *acc, void *extra, uint32_t edx) {
  if (!g_anim_debug) return;
  uint32_t f0 = 0, f1 = 0, f2 = 0;
  if (range_valid(acc, 12)) {
    const uint32_t *a = (const uint32_t *)acc;
    f0 = a[0];
    f1 = a[1];
    f2 = a[2];
  }
  fprintf(stderr,
          "[anim-debug] %s self=%p acc=%p fields=%08x,%08x,%08x extra=%p edx=0x%08x tid=%lu\n",
          what,
          self,
          acc,
          f0,
          f1,
          f2,
          extra,
          edx,
          (unsigned long)pthread_self());
}

static void refresh_page_bitmap(void) {
  if (!g_page_bitmap) {
    g_page_bitmap = calloc(1, (size_t)1 << 17);
    if (!g_page_bitmap) return;
  }
  memset(g_page_bitmap, 0, (size_t)1 << 17);
  FILE *f = fopen("/proc/self/maps", "r");
  if (!f) return;
  char line[512];
  while (fgets(line, sizeof(line), f)) {
    unsigned long start, end;
    char perms[8] = {0};
    if (sscanf(line, "%lx-%lx %7s", &start, &end, perms) != 3) continue;
    if (!strchr(perms, 'r')) continue;
    for (unsigned long pg = start >> 12; pg < (end >> 12) + ((end & 4095) != 0); pg++)
      g_page_bitmap[pg >> 3] |= (uint8_t)(1u << (pg & 7));
  }
  fclose(f);
}

static int range_valid(const void *p, size_t len) {
  if (!p || len == 0) return 0;
  if (!g_page_bitmap) refresh_page_bitmap();
  if (!g_page_bitmap) return 0;
  uintptr_t a = (uintptr_t)p;
  uintptr_t b = a + len - 1;
  if (b < a) return 0;
  unsigned pa = (unsigned)(a >> 12);
  unsigned pb = (unsigned)(b >> 12);
  int ok = (g_page_bitmap[pa >> 3] >> (pa & 7)) & 1 && (g_page_bitmap[pb >> 3] >> (pb & 7)) & 1;
  if (!ok) {
    refresh_page_bitmap();
    ok = (g_page_bitmap[pa >> 3] >> (pa & 7)) & 1 && (g_page_bitmap[pb >> 3] >> (pb & 7)) & 1;
  }
  return ok;
}

static int anim_accessor_valid(const void *acc, uint32_t *out_edx) {
  if (!range_valid(acc, 12)) return 0;
  const uint32_t *a = (const uint32_t *)acc;
  const uint8_t *p0 = (const uint8_t *)(uintptr_t)a[0];
  const uint8_t *p4 = (const uint8_t *)(uintptr_t)a[1];
  const uint8_t *p8 = (const uint8_t *)(uintptr_t)a[2];
  if (!range_valid(p0, 12) || !range_valid(p4, 8) || !range_valid(p8, 16)) return 0;
  uint32_t off0 = *(const uint32_t *)(p0 + 8);
  uint32_t off4 = *(const uint32_t *)(p4 + 4);
  const uint8_t *tagp;
  {
    uint64_t tp = (uint64_t)(uintptr_t)p0 + off0 + 8;
    if (tp > 0xffffffffULL) return 0;
    tagp = (const uint8_t *)(uintptr_t)tp;
  }
  if (!range_valid(tagp, 16)) return 0;
  uint32_t tag = *(const uint32_t *)(tagp + 12);
  uint64_t edx64 = (uint64_t)(uintptr_t)p4 + off4 + 4 + (uint64_t)tag * 8;
  if (edx64 > 0xffffffffULL) return 0;
  const uint8_t *edx = (const uint8_t *)(uintptr_t)edx64;
  if (out_edx) *out_edx = (uint32_t)edx64;
  if (!range_valid(edx, 8)) return 0;
  const uint32_t *h = (const uint32_t *)edx;
  uint32_t keys = (h[0] >> 2) - 1;
  uint32_t off = h[1];
  if (keys > 4000000 || off > (256u << 20)) return 0;
  return range_valid(edx + 4 + off, 4);
}

static int (*g_getvalue_real)(void *, const void *, float, void *, int *, int);

__attribute__((force_align_arg_pointer)) static int port_getvalue(
    void *self, const void *acc, float t, void *out, int *ref, int b) {
  uint32_t edx = 0;
  if (!anim_accessor_valid(acc, &edx)) {
    unsigned n = __sync_add_and_fetch(&g_anim_invalid_hits, 1);
    if (n <= 100 || (n & 0x3FF) == 0) {
      fprintf(stderr,
              "[anim-guard] invalid accessor acc=%p edx=0x%08x tid=%lu (n=%u)\n",
              acc,
              edx,
              (unsigned long)pthread_self(),
              n);
      anim_debug_log("getValue", self, acc, NULL, edx);
    }
    return 0;
  }
  return g_getvalue_real(self, acc, t, out, ref, b);
}

static void *make_prefix_trampoline(uintptr_t base, uintptr_t fn_off) {
  uint8_t *fn = (uint8_t *)(base + fn_off);
  static const uint8_t want[5] = {0x55, 0x89, 0xe5, 0x57, 0x56};
  if (memcmp(fn, want, sizeof(want)) != 0) {
    fprintf(
        stderr, "[patch] long-hook at so+0x%lx: site mismatch, skipped\n", (unsigned long)fn_off);
    return NULL;
  }
  uint8_t *cave = port_alloc_cave(base);
  if (cave == MAP_FAILED) return NULL;
  uint8_t *p = cave;
  memcpy(p, fn, 5);
  p += 5;
  *p++ = 0xe9;
  *(int32_t *)p = (int32_t)((uintptr_t)(fn + 5) - (uintptr_t)(p + 4));
  p += 4;
  __builtin___clear_cache((char *)cave, (char *)p);
  return cave;
}

static int (*g_applyvalue_real)(void *, const void *, float, void *, void *, int *, int);

__attribute__((force_align_arg_pointer)) static int port_applyvalue(
    void *self, const void *acc, float t, void *out, void *applicator, int *ref, int b) {
  uint32_t edx = 0;
  if (!anim_accessor_valid(acc, &edx)) {
    unsigned n = __sync_add_and_fetch(&g_anim_invalid_hits, 1);
    if (n <= 100 || (n & 0x3FF) == 0) {
      fprintf(stderr,
              "[anim-guard] invalid accessor (applyValue) acc=%p edx=0x%08x tid=%lu (n=%u)\n",
              acc,
              edx,
              (unsigned long)pthread_self(),
              n);
      anim_debug_log("applyValue", self, acc, applicator, edx);
    }
    return 0;
  }
  return g_applyvalue_real(self, acc, t, out, applicator, ref, b);
}

static void install_anim_guard(uintptr_t base) {
  {
    const char *e = getenv("GV_ANIM_DEBUG");
    g_anim_debug = e && e[0] && e[0] != '0';
  }
  void *tramp = make_prefix_trampoline(base, 0xd442d0);
  if (tramp) {
    g_getvalue_real = (int (*)(void *, const void *, float, void *, int *, int))tramp;
    hook_x86((uintptr_t)(base + 0xd442d0), (uintptr_t)port_getvalue);
    fprintf(stderr, "[patch] animation accessor guard installed (getValue)\n");
  }
  void *tramp2 = make_prefix_trampoline(base, 0xd44500);
  if (tramp2) {
    g_applyvalue_real = (int (*)(void *, const void *, float, void *, void *, int *, int))tramp2;
    hook_x86((uintptr_t)(base + 0xd44500), (uintptr_t)port_applyvalue);
    fprintf(stderr, "[patch] animation accessor guard installed (applyValue)\n");
  }
}

void install_patches(void) {
  uintptr_t onload = so_find_addr_safe("JNI_OnLoad");
  if (!onload) return;
  uintptr_t base = onload - 0x4df6c0;

  install_anim_guard(base);
  install_profile_fallback(base);
  install_xml_seed(base);
  install_streamlog_nop(base);
  install_splash_case(base);
  install_apk_guard(base);
  install_asset_async(base);
  install_limit_async_guard(base);
  install_limit_seek_fix(base);
  install_limit_read_fix(base);
}
