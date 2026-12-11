#define _GNU_SOURCE
#include "iap_shim.h"

#include <stdint.h>
#include <sys/mman.h>

#include "iap_products.h"
#include "so_util.h"

#ifndef GV_GLOT_TAP
#define GV_GLOT_TAP 0
#endif

const char *iap_products_json(void) {
  return kIapProductsJson;
}

#include <arpa/inet.h>
#include <ctype.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

int iap_offline_enabled(void) {
  static int v = -1;
  if (v < 0) {
    const char *e = getenv("GV_OFFLINE_IAP");
    v = !(e && e[0] && e[0] != '0');
  }
  return v;
}

#define IAP_MAX_SKUS 256
static char g_owned[IAP_MAX_SKUS][128];
static int g_nowned;
static int g_loaded;

static void owned_path(char *out, size_t n) {
  const char *root = getenv("GV_DATA");
  if (!root || !*root) root = "data";
  const char *sf = getenv("GV_SAVEFOLDER");
  if (sf && *sf)
    snprintf(out, n, "%s/iap_owned.txt", sf);
  else
    snprintf(out, n, "%s/saves/iap_owned.txt", root);
}

static void owned_load(void) {
  if (g_loaded) return;
  g_loaded = 1;
  char path[2048];
  owned_path(path, sizeof(path));
  FILE *f = fopen(path, "r");
  if (!f) return;
  char line[256];
  while (fgets(line, sizeof(line), f) && g_nowned < IAP_MAX_SKUS) {
    size_t l = strlen(line);
    while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
    if (l) snprintf(g_owned[g_nowned++], 128, "%s", line);
  }
  fclose(f);
}

static void owned_save(void) {
  char path[2048];
  owned_path(path, sizeof(path));
  FILE *f = fopen(path, "w");
  if (!f) return;
  for (int i = 0; i < g_nowned; i++) fprintf(f, "%s\n", g_owned[i]);
  fclose(f);
}

int iap_was_purchased(const char *sku) {
  if (!iap_offline_enabled() || !sku) return 0;
  owned_load();
  for (int i = 0; i < g_nowned; i++)
    if (!strcmp(g_owned[i], sku)) return 1;
  return 0;
}

void iap_record_purchase(const char *sku) {
  if (!iap_offline_enabled() || !sku) return;
  owned_load();
  for (int i = 0; i < g_nowned; i++)
    if (!strcmp(g_owned[i], sku)) return;
  if (g_nowned < IAP_MAX_SKUS) {
    snprintf(g_owned[g_nowned++], 128, "%s", sku);
    owned_save();
    fprintf(stderr, "[iap] purchase recorded sku=%s (owned=%d)\n", sku, g_nowned);
  }
}

void iap_init(void) {
  if (iap_offline_enabled()) {
    owned_load();
    fprintf(stderr, "[iap] offline mode on (owned=%d)\n", g_nowned);
  }
}

static int is_gameloft_host(const char *name) {
  if (!name) return 0;
  if (!strcasecmp(name, "gameloft.com")) return 1;
  size_t l = strlen(name);
  return l > 13 && !strcasecmp(name + l - 13, ".gameloft.com");
}

struct fake_addrinfo {
  int ai_flags, ai_family, ai_socktype, ai_protocol;
  socklen_t ai_addrlen;
  struct sockaddr *ai_addr;
  char *ai_canonname;
  struct fake_addrinfo *ai_next;
};

static struct fake_addrinfo *make_fake_addrinfo(const char *node, in_addr_t ip, unsigned port) {
  size_t namelen = node ? strlen(node) : 0;
  struct fake_addrinfo *ai = calloc(1, sizeof(*ai) + sizeof(struct sockaddr_in) + namelen + 1);
  if (!ai) return NULL;
  struct sockaddr_in *sin = (struct sockaddr_in *)((char *)ai + sizeof(*ai));
  ai->ai_family = AF_INET;
  ai->ai_socktype = SOCK_STREAM;
  ai->ai_addrlen = sizeof(*sin);
  ai->ai_addr = (struct sockaddr *)sin;
  sin->sin_family = AF_INET;
  sin->sin_port = htons((uint16_t)port);
  sin->sin_addr.s_addr = ip;
  ai->ai_next = NULL;
  if (node) {
    ai->ai_canonname = (char *)sin + sizeof(*sin);
    memcpy(ai->ai_canonname, node, namelen + 1);
  }
  return ai;
}

int iap_glot_redirect_enabled(void) {
#if GV_GLOT_TAP
  const char *e = getenv("GV_GLOT_REDIRECT");
  return e && e[0] && e[0] != '0';
#else
  return 0;
#endif
}

#if GV_GLOT_TAP
static unsigned glot_svc_port(const char *svc) {
  if (!svc) return 0;
  if ((uintptr_t)svc < 0x10000) return (unsigned)(uintptr_t)svc;
  if (!strcasecmp(svc, "http")) return 80;
  if (!strcasecmp(svc, "https")) return 443;
  char *end = NULL;
  long v = strtol(svc, &end, 10);
  return end != svc && v >= 0 && v < 65536 ? (unsigned)v : 0;
}
#endif

int iap_fake_getaddrinfo(const char *node, const char *svc, const void *hints_in, void **res_out) {
  (void)hints_in;
  if (!is_gameloft_host(node)) return 0;
#if GV_GLOT_TAP
  const char *redir = getenv("GV_GLOT_REDIRECT");
  if (redir && redir[0] && redir[0] != '0') {
    unsigned port = glot_svc_port(svc);
    const char *rport = getenv("GV_GLOT_PORT");
    port = rport ? (unsigned)strtoul(rport, NULL, 10) : 20001;
    static int logged;
    if (++logged <= 40)
      fprintf(stderr, "[glot] redirect %s:%u -> %s:%u\n", node ? node : "?", port, redir, port);
    in_addr_t ip = inet_addr(redir);
    if (ip == INADDR_NONE) ip = htonl(0x7f000001u);
    struct fake_addrinfo *ai = make_fake_addrinfo(node, ip, port);
    if (!ai) return 4;
    if (res_out) *res_out = ai;
    return 1;
  }
#endif
  if (!iap_offline_enabled()) return 0;
  static int logged;
  if (++logged <= 40) fprintf(stderr, "[iap] fake-resolve %s -> 127.0.0.1\n", node ? node : "?");
  struct fake_addrinfo *ai = make_fake_addrinfo(node, htonl(0x7f000001u), 0);
  if (!ai) return 4;
  if (res_out) *res_out = ai;
  return 0;
}

struct fake_hostent {
  char *h_name;
  char **h_aliases;
  int h_addrtype;
  int h_length;
  char *h_addr_list[2];
  struct in_addr addr;
  char namebuf[128];
};

int iap_fake_gethostbyname(const char *name, void **hostent_out) {
  return 0;
  if (!is_gameloft_host(name)) return 0;
  const char *redir = getenv("GV_GLOT_REDIRECT");
  int use_redir = redir && redir[0] && redir[0] != '0';
  if (!use_redir && !iap_offline_enabled()) return 0;
  static struct fake_hostent he;
  static char *aliases[1] = {NULL};
  memset(&he, 0, sizeof(he));
  snprintf(he.namebuf, sizeof(he.namebuf), "%s", name);
  he.h_name = he.namebuf;
  he.h_aliases = aliases;
  he.h_addrtype = AF_INET;
  he.h_length = sizeof(struct in_addr);
  he.addr.s_addr = use_redir ? inet_addr(redir) : htonl(0x7f000001u);
  if (he.addr.s_addr == INADDR_NONE) he.addr.s_addr = htonl(0x7f000001u);
  he.h_addr_list[0] = (char *)&he.addr;
  he.h_addr_list[1] = NULL;
  if (hostent_out) *hostent_out = &he;
  static int logged;
  if (++logged <= 40) fprintf(stderr, "[iap] fake-gethostbyname %s -> 127.0.0.1\n", name);
  return 1;
}

void iap_complete_purchase(const char *sku, int success) {
  if (!success || !sku) return;
  iap_record_purchase(sku);
}

static void gt_dns_try(void *self) {
  (void)self;
#if GV_GLOT_TAP
  if (iap_glot_redirect_enabled()) {
    static int logged;
    if (++logged <= 20) {
      const char *hostobj = *(char *const *)self;
      const char *host = (hostobj && port_valid_ptr(hostobj)) ? *(char *const *)hostobj : NULL;
      fprintf(stderr,
              "[glot] TryToResolveDNS hostobj=%p hostptr=%p host=%s\n",
              (void *)hostobj,
              (void *)host,
              host && port_valid_ptr(host) ? host : "?");
    }
  }
#endif
  iap_try_inject_items();
}

static uintptr_t g_iap_base;

#if GV_GLOT_TAP
static void json_escape(FILE *f, const char *s, size_t len) {
  fputc('"', f);
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    switch (c) {
      case '"':
        fputs("\\\"", f);
        break;
      case '\\':
        fputs("\\\\", f);
        break;
      case '\n':
        fputs("\\n", f);
        break;
      case '\r':
        fputs("\\r", f);
        break;
      case '\t':
        fputs("\\t", f);
        break;
      default:
        if (c < 0x20)
          fprintf(f, "\\u%04x", c);
        else
          fputc(c, f);
    }
  }
  fputc('"', f);
}

static void dump_generic_value(FILE *f, const uint32_t *v, int depth) {
  if (!v || !port_valid_ptr(v) || depth > 5) {
    fputs("null", f);
    return;
  }
  uint32_t flags = v[3];
  unsigned type = flags & 31;
  switch (type) {
    case 0:
      fputs("null", f);
      return;
    case 1:
      fputs("false", f);
      return;
    case 2:
      fputs("true", f);
      return;
    case 3: {
      const uint8_t *members = (const uint8_t *)(uintptr_t)v[0];
      uint32_t count = v[1];
      if (count > 64 || !port_valid_ptr(members)) {
        fputs("{}", f);
        return;
      }
      fputc('{', f);
      for (uint32_t i = 0; i < count; i++) {
        const uint32_t *m = (const uint32_t *)(members + i * 32);
        if (!port_valid_ptr(m)) break;
        if (i) fputc(',', f);
        const char *name = (const char *)(uintptr_t)m[0];
        uint32_t nlen = m[1];
        if (name && port_valid_ptr(name) && nlen < 4096)
          json_escape(f, name, nlen);
        else
          fputs("\"\"", f);
        fputc(':', f);
        dump_generic_value(f, m + 4, depth + 1);
      }
      fputc('}', f);
      return;
    }
    case 4: {
      const uint32_t *elems = (const uint32_t *)(uintptr_t)v[0];
      uint32_t count = v[1];
      if (count > 64 || !port_valid_ptr(elems)) {
        fputs("[]", f);
        return;
      }
      fputc('[', f);
      for (uint32_t i = 0; i < count; i++) {
        if (i) fputc(',', f);
        dump_generic_value(f, elems + i * 4, depth + 1);
      }
      fputc(']', f);
      return;
    }
    case 5: {
      const char *s = (const char *)(uintptr_t)v[0];
      uint32_t len = v[1];
      if (!s || !port_valid_ptr(s) || len >= 4096) {
        fputs("null", f);
        return;
      }
      json_escape(f, s, len);
      return;
    }
    case 6: {
      if (flags & 0x1000) {
        uint64_t bits = ((uint64_t)v[1] << 32) | v[0];
        double d;
        memcpy(&d, &bits, 8);
        if (d == (double)(long long)d)
          fprintf(f, "%lld", (long long)d);
        else
          fprintf(f, "%g", d);
      } else if (flags & 0x0400) {
        fprintf(f, "%lld", (long long)(((uint64_t)v[1] << 32) | v[0]));
      } else if (flags & 0x0800) {
        fprintf(f, "%llu", (unsigned long long)(((uint64_t)v[1] << 32) | v[0]));
      } else if (flags & 0x0200) {
        fprintf(f, "%u", v[0]);
      } else {
        fprintf(f, "%d", (int)v[0]);
      }
      return;
    }
    default:
      fputs("null", f);
      return;
  }
}

static void gt_addevent_log(void *self, void *ev_px, void *pb, int flag) {
  (void)self;
  (void)pb;
  (void)flag;
  if (!iap_glot_redirect_enabled()) return;
  {
    static int logged;
    if (++logged <= 20) {
      uint32_t t1 = 9999, t2 = 9999;
      if (self && port_valid_ptr((char *)self + 64)) t1 = *(uint32_t *)((char *)self + 52 + 12);
      if (ev_px && port_valid_ptr((char *)ev_px + 64)) t2 = *(uint32_t *)((char *)ev_px + 52 + 12);
      fprintf(stderr,
              "[glot] AddEvent tap self=%p arg2=%p arg3=%p flag=%d docTypeA=%u docTypeB=%u\n",
              self,
              ev_px,
              pb,
              flag,
              t1,
              t2);
      if (logged == 1) {
        const uint32_t *wa = (const uint32_t *)self;
        const uint32_t *wb = (const uint32_t *)ev_px;
        fprintf(stderr, "[glot] wordsA:");
        if (self && port_valid_ptr(self))
          for (int i = 0; i < 20; i++) fprintf(stderr, " %08x", wa[i]);
        fprintf(stderr, "\n[glot] wordsB:");
        if (ev_px && port_valid_ptr(ev_px))
          for (int i = 0; i < 20; i++) fprintf(stderr, " %08x", wb[i]);
        fprintf(stderr, "\n[glot] docptr=%08x docwords:", wb[13]);
        if (ev_px && port_valid_ptr(ev_px) && port_valid_ptr((void *)(uintptr_t)wb[13])) {
          const uint32_t *dw = (const uint32_t *)(uintptr_t)wb[13];
          for (int i = 0; i < 8; i++) fprintf(stderr, " %08x", dw[i]);
        }
        fprintf(stderr, "\n");
      }
    }
  }
  const char *data = self && port_valid_ptr(self) ? *(char *const *)self : NULL;
  uint32_t len = self && port_valid_ptr((char *)self + 8) ? *(uint32_t *)((char *)self + 4) : 0;
  static int dbg;
  if (dbg < 3 && self && port_valid_ptr(self)) {
    dbg++;
    const uint32_t *w = (const uint32_t *)self;
    fprintf(stderr, "[glot] enc-in obj=%p data=%p len4=%u words:", self, (void *)data, len);
    for (int i = 0; i < 8; i++) fprintf(stderr, " %08x", w[i]);
    fprintf(stderr, "\n");
  }
  if (!data || !port_valid_ptr(data) || len >= 4096) return;
  static FILE *out;
  if (!out) {
    out = fopen("glot-events.jsonl", "a");
    if (!out) return;
  }
  fprintf(out, "{\"param\":");
  json_escape(out, data, len);
  fputs("}\n", out);
  fflush(out);
}

struct ev_value {
  uint32_t w[12];
};

static void dump_ev_value(FILE *out, const struct ev_value *p) {
  if (!p || !port_valid_ptr(p)) {
    fputs("null", out);
    return;
  }
  const char *s = (const char *)(uintptr_t)p->w[0];
  if (p->w[2] == 7 && s && port_valid_ptr(s))
    json_escape(out, s, strnlen(s, 512));
  else
    fprintf(out, "{\"tag\":%u,\"w0\":%u,\"w1\":%d}", p->w[2], p->w[0], (int)p->w[1]);
}

static FILE *glot_events_out(void) {
  static FILE *out;
  if (!out) out = fopen("glot-events-var.jsonl", "a");
  return out;
}

static void gt_addvar_log(void *self,
                          int type,
                          struct ev_value *p1,
                          struct ev_value *p2,
                          struct ev_value *p3,
                          struct ev_value *p4,
                          struct ev_value *p5,
                          struct ev_value *p6,
                          struct ev_value *p7,
                          struct ev_value *p8) {
  (void)self;
  if (!iap_glot_redirect_enabled()) return;
  FILE *out = glot_events_out();
  if (!out) return;
  struct ev_value *ps[8] = {p1, p2, p3, p4, p5, p6, p7, p8};
  fprintf(out, "{\"type\":%d,\"vals\":[", type);
  for (int i = 0; i < 8; i++) {
    if (i) fputc(',', out);
    dump_ev_value(out, ps[i]);
  }
  fputs("]}\n", out);
  fflush(out);
}

#endif

#if GV_GLOT_TAP
static void gt_splash_log(const char *s) {
  if (!iap_glot_redirect_enabled()) return;
  static int logged;
  if (++logged <= 20) fprintf(stderr, "[glot] splashScreenFuncGlot arg=%s\n", s ? s : "(null)");
}
#endif

static void gt_dns_handle(void *self, void *err) {
#if GV_GLOT_TAP
  if (iap_glot_redirect_enabled()) {
    static int logged;
    if (err && port_valid_ptr(err) && ++logged <= 20)
      fprintf(stderr,
              "[glot] HandleResolve err=%d status=%u\n",
              *(int *)err,
              self && port_valid_ptr(self) ? *(uint32_t *)((char *)self + 4) : 9999);
  }
#endif
  (void)self;
  if (iap_offline_enabled() && err && port_valid_ptr(err)) *(int *)err = 0;
}

static void install_dns_hooks(uintptr_t base) {
#if GV_GLOT_TAP
  port_install_entry_trace(base, 0x131c190, (void *)gt_addevent_log, 2, "gEncParam");
  port_install_entry_trace(base, 0x132b2c0, (void *)gt_addvar_log, 10, "gAddVar");
  port_install_entry_trace(base, 0x14e7ac0, (void *)gt_splash_log, 1, "gGlotSplash");
#endif
  port_install_entry_trace(base, 0x133a1c0, (void *)gt_dns_try, 1, "gDnsTry");
  port_install_entry_trace(base, 0x1339a20, (void *)gt_dns_handle, 2, "gDnsHandle");
}

static void iap_copy_str(char *dst, size_t dstsz, const void *p) {
  dst[0] = 0;
  if (!p || !port_valid_ptr(p)) return;
  const char *s = (const char *)p;
  size_t i = 0;
  while (i + 1 < dstsz && s[i] >= 0x20 && s[i] < 0x7f) {
    dst[i] = s[i];
    i++;
  }
  dst[i] = 0;
}
static uintptr_t g_iap_base;

void iap_try_inject_items(void) {
  if (!iap_offline_enabled()) return;
  uint8_t *mgr = (uint8_t *)(g_iap_base + 0x20d2460);
  void *sub = *(void **)(mgr + 160);
  if (!sub || !port_valid_ptr(sub)) return;
  void **arr = (void **)((char *)sub + 40);
  if (arr[1] != arr[2]) return;

  static char allocbuf[64];
  char strhandle[4] = {0};
  typedef void *(*iap_cstr_fn)(void *, const char *, void *);
  typedef void *(*iap_read_fn)(void *, void *);
  ((iap_cstr_fn)(g_iap_base + 0x193a910))(&strhandle, iap_products_json(), allocbuf);
  void *r = ((iap_read_fn)(g_iap_base + 0x150a030))((char *)sub + 40, &strhandle);

  (void)r;
  if (*(int *)((char *)sub + 8) == -1) *(int *)((char *)sub + 8) = 3;
}

static void gt_iap_ready(void) {
  iap_try_inject_items();
  uint8_t *mgr = (uint8_t *)(g_iap_base + 0x20d2460);
  void *sub = *(void **)(mgr + 0xa0);
  if (sub && port_valid_ptr(sub) && *(int *)((char *)sub + 8) == -1) {
    char *b = *(char **)((char *)sub + 44), *e = *(char **)((char *)sub + 48);
    if (b && e && e > b) *(int *)((char *)sub + 8) = 3;
  }
}
static void gt_iap_buyitem(void *self, const char *sku) {
  char buf[128];

  iap_copy_str(buf, sizeof(buf), self);
  if (!strstr(buf, "gameloft") && !strstr(buf, "com.")) {
    char b2[128] = {0};
    iap_copy_str(b2, sizeof(b2), sku);
    if (strstr(b2, "gameloft") || strstr(b2, "com.")) memcpy(buf, b2, sizeof(buf));
  }
  static char last_sku[128];
  if (iap_offline_enabled() && buf[0] && strcmp(buf, last_sku)) {
    strncpy(last_sku, buf, sizeof(last_sku) - 1);

    iap_record_purchase(buf);
    typedef void (*cb_fn)(const char *, int, const char *, const char *);
    ((cb_fn)(g_iap_base + 0x152ed60))(buf, 0, "offline-token", "offline-order");
  }
}
static void *g_ab_instance;
static int iap_fixup_txn_json(const char *src, char *out, size_t outsz);
static void gt_iap_storeupdate(void *self, int mask) {
  (void)self;
  (void)mask;
  if (iap_offline_enabled() && g_ab_instance && port_valid_ptr(g_ab_instance)) {
    char *head = (char *)g_ab_instance + 56;
    char *node = *(char **)head;
    int guard = 0;
    while (node && node != head && guard++ < 32) {
      void *req = *(void **)(node + 8);
      if (req && port_valid_ptr(req)) {
        void **vt = *(void ***)req;
        if (vt && port_valid_ptr(vt) && vt[7] == (void *)(g_iap_base + 0x1519ed0)) {
          typedef void (*upd_fn)(void *);
          ((upd_fn)vt[7])(req);

          *(int *)((char *)req + 20) = 0;

          {
            char *h = *(char **)((char *)req + 12);
            static char rsrc[8192];
            static char rout[12288];
            if (h && port_valid_ptr(h) && h[0]) {
              strncpy(rsrc, h, sizeof(rsrc) - 1);
              rsrc[sizeof(rsrc) - 1] = 0;
              int rl = iap_fixup_txn_json(rsrc, rout, sizeof(rout));
              if (rl > 0) {
                static char allocbuf2[64];
                char tmp[4] = {0};
                typedef void *(*cstr_fn)(void *, const char *, void *);
                typedef void (*copy_fn)(void *, void *);
                ((cstr_fn)(g_iap_base + 0x193a910))(&tmp, rout, allocbuf2);
                ((copy_fn)(g_iap_base + 0x193a2e0))((char *)req + 72, &tmp);
              }
            }
          }
        }
      }
      node = *(char **)node;
    }
  }
}
static void gt_iap_abupdate(void *self) {
  if (!iap_offline_enabled() || !self || !port_valid_ptr(self)) return;
  g_ab_instance = self;
  if (*(uint8_t *)((char *)self + 76) == 0) *(uint8_t *)((char *)self + 76) = 1;
}
static void gt_iap_limitsupdate(void *self) {
  if (!iap_offline_enabled() || !self || !port_valid_ptr(self)) return;
  if (*(int *)((char *)self + 92) != 2) {
    *(int *)((char *)self + 92) = 2;
    *(int *)((char *)self + 20) = 0;

    typedef void (*copy_fn)(void *, void *);
    ((copy_fn)(g_iap_base + 0x193a2e0))((char *)self + 72, (char *)self + 12);
  }
}

static int iap_fixup_txn_json(const char *src, char *out, size_t outsz) {
  if (!src || src[0] != '{') return -1;
  char *p = out;
  const char *s = src;
  struct {
    const char *from, *to;
  } reps[] = {{"-2147483648", "0"},
              {"\"billing_name\":\"\"", "\"billing_name\":\"legacy\""},
              {"\"billing_type\":\"\"", "\"billing_type\":\"android\""},
              {"\"error_message\":\"\"", "\"error_message\":\"ok\""},
              {"\"error_string\":\"\"", "\"error_string\":\"ok\""}};
  while (*s && p < out + (ptrdiff_t)outsz - 32) {
    int done = 0;
    for (unsigned r = 0; r < sizeof(reps) / sizeof(reps[0]); r++) {
      size_t fl = strlen(reps[r].from);
      if (!strncmp(s, reps[r].from, fl)) {
        size_t tl = strlen(reps[r].to);
        memcpy(p, reps[r].to, tl);
        p += tl;
        s += fl;
        done = 1;
        break;
      }
    }
    if (!done) *p++ = *s++;
  }
  *p = 0;
  const struct {
    const char *key, *kv;
  } add[] = {
      {"\"error\"", "\"error\":0,"},
      {"\"error_string\"", "\"error_string\":\"ok\","},
      {"\"error_message\"", "\"error_message\":\"ok\","},
      {"\"billing_type\"", "\"billing_type\":\"android\","},
      {"\"billing_name\"", "\"billing_name\":\"legacy\","},
      {"\"payment_state\"", "\"payment_state\":1,"},
      {"\"transaction_state\"", "\"transaction_state\":1,"},
      {"\"transaction_time\"", "\"transaction_time\":\"1\","},
      {"\"seconds_before_transaction\"", "\"seconds_before_transaction\":0,"},
      {"\"process_count\"", "\"process_count\":1,"},
      {"\"timestamp\"", "\"timestamp\":\"1\","},
      {"\"transaction_id\"", "\"transaction_id\":\"offline-order\","},
      {"\"transaction_notify\"", "\"transaction_notify\":\"offline-token\","},
      {"\"restore\"", "\"restore\":false,"},
      {"\"store_certificate\"", "\"store_certificate\":\"offline\","},
  };
  char *last = strrchr(out, '}');
  if (!last) return -1;

  {
    const char *ip = strstr(out, "\"item\":{");
    char idbuf[128] = {0}, subbuf[64] = {0}, amtbuf[32] = {0};
    if (ip) {
      const char *d = strstr(ip, "\"id\":\"");
      if (d) {
        d += 6;
        size_t i = 0;
        while (d[i] && d[i] != '"' && i < sizeof(idbuf) - 1) {
          idbuf[i] = d[i];
          i++;
        }
      }
      const char *st = strstr(ip, "\"virtual_cash_type\":\"");
      if (st) {
        st += 21;
        size_t i = 0;
        while (st[i] && st[i] != '"' && i < sizeof(subbuf) - 1) {
          subbuf[i] = st[i];
          i++;
        }
      }
      const char *am = strstr(ip, "\"amount\":");
      if (am) {
        am += 9;
        size_t i = 0;
        while (am[i] && strchr("-0123456789", am[i]) && i < sizeof(amtbuf) - 1) {
          amtbuf[i] = am[i];
          i++;
        }
      }
    }
    char kv[256];
    char tail[1024] = {0};
    if (idbuf[0] && !strstr(out, "\"item_id\"")) {
      snprintf(kv, sizeof(kv), "\"item_id\":\"%s\",", idbuf);
      strcat(tail, kv);
    }
    if (idbuf[0] && !strstr(out, "\"content_id\"")) {
      snprintf(kv, sizeof(kv), "\"content_id\":\"%s\",", idbuf);
      strcat(tail, kv);
    }
    if (subbuf[0] && !strstr(out, "\"subtype\"")) {
      snprintf(kv, sizeof(kv), "\"subtype\":\"%s\",", subbuf);
      strcat(tail, kv);
    }
    if (amtbuf[0] && !strstr(out, "\"amount\":")) {
    }
    for (unsigned i = 0; i < sizeof(add) / sizeof(add[0]); i++)
      if (!strstr(out, add[i].key)) strcat(tail, add[i].kv);
    if (tail[0]) {
      size_t tl = strlen(tail);
      if (tl && tail[tl - 1] == ',') tail[tl - 1] = 0;
      char *last2 = strrchr(out, '}');
      if (last2) {
        size_t head = (size_t)(last2 - out);
        if (head + strlen(tail) + 2 <= outsz) {
          memmove(out + head + strlen(tail) + 1, last2, 2);
          memcpy(out + head, tail, strlen(tail));
          out[head + strlen(tail) + 1] = 0;
          return (int)strlen(out);
        }
      }
    }
    return (int)strlen(out);
  }
  char tail[1024] = {0};
  for (unsigned i = 0; i < sizeof(add) / sizeof(add[0]); i++)
    if (!strstr(out, add[i].key)) strcat(tail, add[i].kv);
  if (tail[0]) {
    size_t tl = strlen(tail);
    if (tl && tail[tl - 1] == ',') tail[tl - 1] = 0;
    size_t head = (size_t)(last - out);
    if (head + strlen(tail) + 2 > outsz) return -1;
    memmove(out + head + strlen(tail) + 1, last, 2);
    memcpy(out + head, tail, strlen(tail));
    out[head + strlen(tail) + 1] = 0;
  }
  return (int)strlen(out);
}

static void install_processor_gate_patch(uintptr_t base) {
  static const uint8_t want[] = {0x85, 0xc0, 0x75, 0x9c};
  uint8_t *site = (uint8_t *)(base + 0x587e2c);
  if (memcmp(site, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] processor gate: unexpected bytes, skipped\n");
    return;
  }
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)site & ~(ps - 1);
  if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    fprintf(stderr, "[patch] processor gate: mprotect failed\n");
    return;
  }
  site[2] = 0x90;
  site[3] = 0x90;
  __builtin___clear_cache((char *)site, (char *)(site + 4));
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  fprintf(stderr, "[patch] processor TI-parse gate NOPped (offline)\n");
}

static void install_grant_gate_patch(uintptr_t base) {
  static const uint8_t want[] = {0x85, 0xd2, 0x0f, 0x8e, 0x5e, 0x00, 0x00, 0x00};
  uint8_t *site = (uint8_t *)(base + 0x587f72);
  if (memcmp(site, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] grant gate: unexpected bytes, skipped\n");
    return;
  }
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)site & ~(ps - 1);
  if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    fprintf(stderr, "[patch] grant gate: mprotect failed\n");
    return;
  }
  for (int i = 2; i < 8; i++) site[i] = 0x90;
  __builtin___clear_cache((char *)site, (char *)(site + 8));
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  fprintf(stderr, "[patch] processor grant gate NOPped (offline)\n");
}

static void gt_iap_processbuy(void *self, void *ev) {
  (void)self;

  if (!iap_offline_enabled() || !ev || !port_valid_ptr(ev)) return;
  char *h = *(char **)((char *)ev + 16);
  if (!h || !port_valid_ptr(h) || !h[0]) return;
  static char src[8192];
  strncpy(src, h, sizeof(src) - 1);
  src[sizeof(src) - 1] = 0;
  static char out[12288];
  int olen = iap_fixup_txn_json(src, out, sizeof(out));
  if (olen < 0) return;
  static char allocbuf[64];
  char tmp[4] = {0};
  typedef void *(*cstr_fn)(void *, const char *, void *);
  typedef void (*copy_fn)(void *, void *);
  ((cstr_fn)(g_iap_base + 0x193a910))(&tmp, out, allocbuf);
  ((copy_fn)(g_iap_base + 0x193a2e0))((char *)ev + 16, &tmp);
}
static void gt_iap_reqbuy(void *self) {
  if (iap_offline_enabled() && self && port_valid_ptr(self)) {
    *(int *)((char *)self + 20) = 0;

    char *h = *(char **)((char *)self + 12);
    static char rsrc[8192];
    static char rout[12288];
    if (h && port_valid_ptr(h) && h[0]) {
      strncpy(rsrc, h, sizeof(rsrc) - 1);
      rsrc[sizeof(rsrc) - 1] = 0;
      int rl = iap_fixup_txn_json(rsrc, rout, sizeof(rout));
      if (rl > 0) {
        static char allocbuf3[64];
        char tmp[4] = {0};
        typedef void *(*cstr_fn)(void *, const char *, void *);
        typedef void (*copy_fn)(void *, void *);
        ((cstr_fn)(g_iap_base + 0x193a910))(&tmp, rout, allocbuf3);
        ((copy_fn)(g_iap_base + 0x193a2e0))((char *)self + 72, &tmp);
      }
    }
  }
}

static void install_iap_hooks(uintptr_t base) {
  port_install_entry_trace(base, 0x74b640, (void *)gt_iap_ready, 0, "gIapReady");
  port_install_entry_trace(base, 0x4d29f0, (void *)gt_iap_buyitem, 2, "gBuyItem");
  port_install_entry_trace(base, 0x4d2b30, (void *)gt_iap_buyitem, 2, "gBuyItemW");
  port_install_entry_trace(base, 0x1519ed0, (void *)gt_iap_reqbuy, 1, "gReqBuy");
  port_install_entry_trace(base, 0x14f65b0, (void *)gt_iap_storeupdate, 2, "gStoreUpd");
  port_install_entry_trace(base, 0x1515f50, (void *)gt_iap_abupdate, 1, "gABUpdate");
  port_install_entry_trace(base, 0x151cbd0, (void *)gt_iap_limitsupdate, 1, "gLimits");
  port_install_entry_trace(base, 0x14f4dc0, (void *)gt_iap_processbuy, 2, "gProcBuy");
}

static void install_buyresult_patch(uintptr_t base) {
  static const uint8_t want[] = {0x89, 0x47, 0x14};
  uint8_t *site = (uint8_t *)(base + 0x151a031);
  if (memcmp(site, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] buy-result store: unexpected bytes, skipped\n");
    return;
  }
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)site & ~(ps - 1);
  if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    fprintf(stderr, "[patch] buy-result store: mprotect failed\n");
    return;
  }
  site[0] = 0x90;
  site[1] = 0x90;
  site[2] = 0x90;
  __builtin___clear_cache((char *)site, (char *)(site + 3));
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  fprintf(stderr, "[patch] buy-result store NOPped (offline)\n");
}

static void install_complete_patch(uintptr_t base) {
  static const uint8_t want[] = {0x53, 0xe8, 0x4c, 0x06, 0xf9, 0xfe};
  uint8_t *site = (uint8_t *)(base + 0x152eec0);
  if (memcmp(site, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] CompleteTransaction: unexpected bytes, skipped\n");
    return;
  }
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)site & ~(ps - 1);
  if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    fprintf(stderr, "[patch] CompleteTransaction: mprotect failed\n");
    return;
  }
  site[0] = 0x31;
  site[1] = 0xc0;
  site[2] = 0xc3;
  __builtin___clear_cache((char *)site, (char *)(site + 3));
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  fprintf(stderr, "[patch] CompleteTransaction -> always success (offline)\n");
}

static void install_refresh_gate_patch(uintptr_t base) {
  static const uint8_t want[] = {
      0x80, 0xbf, 0xb1, 0x00, 0x00, 0x00, 0x00, 0x74, 0x41, 0x8b, 0x07, 0x85, 0xc0, 0x74, 0x3b};
  uint8_t *site = (uint8_t *)(base + 0x14f6838);
  if (memcmp(site, want, sizeof(want)) != 0) {
    fprintf(stderr, "[patch] RefreshStore gate: unexpected bytes, skipped\n");
    return;
  }
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)site & ~(ps - 1);
  if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    fprintf(stderr, "[patch] RefreshStore gate: mprotect failed\n");
    return;
  }
  site[7] = 0x90;
  site[8] = 0x90;
  site[13] = 0x90;
  site[14] = 0x90;
  __builtin___clear_cache((char *)site, (char *)(site + sizeof(want)));
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  fprintf(stderr, "[patch] RefreshStore gate NOPped (offline)\n");
}

static void install_internet_latch_patch(uintptr_t base) {
  static const uint8_t want[] = {0x8b, 0x44, 0x24, 0x04, 0x0f, 0xb6, 0x80, 0x19, 0x04, 0x00, 0x00};
  static const uint8_t repl[] = {0xb8, 0x01, 0x00, 0x00, 0x00, 0x90, 0x90};

  static const uintptr_t offs[] = {0xb97f30};
  size_t ps = sysconf(_SC_PAGESIZE);
  for (unsigned i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
    uint8_t *fn = (uint8_t *)(base + offs[i]);
    if (memcmp(fn, want, sizeof(want)) != 0) {
      fprintf(stderr,
              "[patch] internet latch so+0x%lx: unexpected bytes, skipped\n",
              (unsigned long)offs[i]);
      continue;
    }
    uintptr_t page = (uintptr_t)(fn + 4) & ~(ps - 1);
    if (mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
      fprintf(stderr, "[patch] internet latch so+0x%lx: mprotect failed\n", (unsigned long)offs[i]);
      continue;
    }
    memcpy(fn + 4, repl, sizeof(repl));
    __builtin___clear_cache((char *)(fn + 4), (char *)(fn + 4 + sizeof(repl)));
    mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
    fprintf(
        stderr, "[patch] internet latch so+0x%lx -> returns 1 (offline)\n", (unsigned long)offs[i]);
  }
}

void iap_install_all(uintptr_t base) {
  g_iap_base = base;
  install_dns_hooks(base);
  install_internet_latch_patch(base);
  install_refresh_gate_patch(base);
  install_buyresult_patch(base);
  install_complete_patch(base);
  install_processor_gate_patch(base);
  install_grant_gate_patch(base);
  install_iap_hooks(base);
}
