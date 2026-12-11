#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "so_util.h"

#define valid_ptr port_valid_ptr
#define install_entry_trace port_install_entry_trace
#include "egl_shim.h"
#include "iap_shim.h"
#include "imports.h"
#include "jni_shim.h"
#include "keyboard.h"
#include "mouse.h"
#include "opensles_shim.h"
#include "patches.h"

#ifndef GV_KB_MOUSE
#define GV_KB_MOUSE 0
#endif

extern SDL_Window *g_window;

#define GV_NAME "Gangstar Vegas"
#define GAME_SO "libGangstar4.so"
#define GAME_HEAP_MB 512

int mod_game;

char g_fs_empty_path[2048];

extern DynLibFunction dynlib_functions[];
extern const int dynlib_functions_count;
extern unsigned long g_frame_no;

static void crash_handler(int sig, siginfo_t *info, void *uc) {
  int saved_errno = errno;
  uintptr_t fault = (uintptr_t)(info ? info->si_addr : NULL);
  uintptr_t tb = (uintptr_t)text_base;
  fprintf(stderr, "\n=== CRASH sig=%d addr=%p ===\n", sig, (void *)fault);
  fprintf(stderr, "  text_base=%p text_size=%x\n", text_base, text_size);
  if (tb && fault >= tb && fault < tb + text_size)
    fprintf(stderr, "  fault in %s+0x%lx\n", GAME_SO, (unsigned long)(fault - tb));

#if defined(__i386__)
  ucontext_t *u = (ucontext_t *)uc;
  uintptr_t pc = (uintptr_t)u->uc_mcontext.gregs[REG_EIP];
  uintptr_t sp = (uintptr_t)u->uc_mcontext.gregs[REG_ESP];
  fprintf(stderr, "  EIP=%p", (void *)pc);
  if (tb && pc >= tb && pc < tb + text_size)
    fprintf(stderr, " = so+0x%lx", (unsigned long)(pc - tb));
  fprintf(stderr,
          "\n  regs: EAX=%p EBX=%p ECX=%p EDX=%p ESI=%p EDI=%p EBP=%p ESP=%p EFL=%08x\n",
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_EAX],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_EBX],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_ECX],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_EDX],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_ESI],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_EDI],
          (void *)(uintptr_t)u->uc_mcontext.gregs[REG_EBP],
          (void *)sp,
          (unsigned)u->uc_mcontext.gregs[REG_EFL]);

  if (sp > 0x10000u && sp < 0xffff0000u) {
    const uint32_t *p = (const uint32_t *)sp;
    int shown = 0;
    fprintf(stderr, "  engine frames on stack:");
    for (int i = 0; i < 512 && shown < 24; i++) {
      uint32_t v = p[i];
      if (tb && v >= tb && v < tb + text_size) {
        fprintf(stderr, " so+0x%lx", (unsigned long)(v - tb));
        shown++;
      }
    }
    fprintf(stderr, "%s\n", shown ? "" : " (none)");
  }

  if (sp > 0x10000u && sp < 0xffff0000u) {
    uintptr_t fp = (uintptr_t)u->uc_mcontext.gregs[REG_EBP];
    int shown = 0;
    fprintf(stderr, "  ebp chain:");
    for (int i = 0; i < 40 && fp > sp && fp < 0xffff0000u; i++) {
      uint32_t ret = *(const uint32_t *)(fp + 4);
      uintptr_t next = *(const uint32_t *)fp;
      if (tb && ret >= tb && ret < tb + text_size) {
        fprintf(stderr, " so+0x%lx", (unsigned long)(ret - tb));
        shown++;
      }
      if (next <= fp || next >= 0xffff0000u) break;
      fp = next;
    }
    fprintf(stderr, "%s\n", shown ? "" : " (none)");
  }
#elif defined(__x86_64__)
  ucontext_t *u = (ucontext_t *)uc;
  uintptr_t pc = (uintptr_t)u->uc_mcontext.gregs[REG_RIP];
  fprintf(stderr, "  RIP=%p\n", (void *)pc);
#endif

  stream_guard_report();
  fflush(stderr);
  errno = saved_errno;
  _exit(128 + sig);
}

typedef void *(*app_instance_fn)(void);
typedef void (*app_reserve_fn)(void *);
typedef int (*app_has_ctx_fn)(void *);
typedef void (*set_extra_ctx_fn)(int);

static uintptr_t port_module_base(void) {
  uintptr_t onload = so_find_addr_safe("JNI_OnLoad");
  return onload ? onload - 0x4df6c0 : 0;
}

void port_ensure_engine_context(void) {
  static __thread int registered;
  if (registered) return;
  uintptr_t base = (uintptr_t)text_base;
  if (!base) base = port_module_base();
  if (!base) return;

  static int slots_inited;
  if (!slots_inited) {
    ((set_extra_ctx_fn)(base + 0xc6dfb0))(16);
    slots_inited = 1;
  }
  app_instance_fn inst = (app_instance_fn)(base + 0xc6e650);
  app_reserve_fn reserve = (app_reserve_fn)(base + 0xc6e3a0);
  app_has_ctx_fn has = (app_has_ctx_fn)(base + 0xc6e330);
  void *app = inst();
  if (!app) return;
  reserve(app);
  if (has(app)) {
    registered = 1;
  }
}

void port_engine_allow_contexts(void) {
  port_ensure_engine_context();
}

static char g_sigstack[64 * 1024] __attribute__((aligned(16)));

static void install_crash_handler(void) {
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = g_sigstack;
  ss.ss_size = sizeof(g_sigstack);
  sigaltstack(&ss, NULL);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGFPE, &sa, NULL);
}

static void preload_device_libs(void) {
  static const char *libs[] = {"libSDL2-2.0.so.0",
                               "libGLESv2.so",
                               "libEGL.so",
                               "libopenal.so.1",
                               "libmpg123.so.0",
                               "libm.so.6",
                               "libc.so.6",
                               "libpthread.so.0",
                               NULL};
  for (int i = 0; libs[i]; i++) {
    void *h = dlopen(libs[i], RTLD_NOW | RTLD_GLOBAL);
    fprintf(stderr, "preload: %s %s\n", libs[i], h ? "OK" : dlerror());
  }
}

static void load_module(const char *name, int heap_mb, DynLibFunction *tbl, int n) {
  size_t hs = (size_t)heap_mb * 1024 * 1024;
  void *heap =
      mmap(NULL, hs, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (heap == MAP_FAILED) {
    exit(1);
  }
  fprintf(stderr, "== loading %s (heap %p, %d MB) ==\n", name, heap, heap_mb);
  if (so_load(name, heap, hs) < 0) {
    exit(1);
  }
  if (so_relocate() < 0) {
    exit(1);
  }
  so_resolve(tbl, n, 0);
  so_finalize();
  so_flush_caches();
  so_execute_init_array();
}

static int copy_file(const char *src, const char *dst) {
  FILE *in = fopen(src, "rb");
  if (!in) return 0;
  FILE *out = fopen(dst, "wb");
  if (!out) {
    fclose(in);
    return 0;
  }
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
  fclose(in);
  fclose(out);
  return 1;
}

static void check_data(void) {
  struct stat st;
  if (stat(GAME_SO, &st) < 0) {
    fprintf(stderr, "FATAL: Missing %s (copy it from the APK's lib/x86/)\n", GAME_SO);
    exit(1);
  }
  const char *data = getenv("GV_DATA");
  if (data && stat(data, &st) == 0 && S_ISDIR(st.st_mode)) {
    fprintf(stderr, "== game data: %s ==\n", data);
    snprintf(g_fs_empty_path, sizeof(g_fs_empty_path), "%s/.port_empty", data);

    FILE *fp = fopen(g_fs_empty_path, "wb");
    if (fp) {
      static char zeros[4096];
      for (int i = 0; i < 16; i++) fwrite(zeros, 1, sizeof(zeros), fp);
      fclose(fp);
    }

    {
      static const char *profiles[] = {"Generic.json",
                                       "Keyboard.json",
                                       "Moga_mode_A.json",
                                       "Moga_hid.json",
                                       "Moga_pocket.json",
                                       "Shield.json",
                                       "Nyko.json",
                                       "Samsung_game_pad.json",
                                       "Dummy.json",
                                       NULL};
      char saves[1024];
      snprintf(saves, sizeof(saves), "%s/saves", data);
      if (stat(saves, &st) != 0) mkdir(saves, 0755);
      for (int i = 0; profiles[i]; i++) {
        char src[1024], dst[1024];
        snprintf(src, sizeof(src), "%s/assets/%s", data, profiles[i]);
        snprintf(dst, sizeof(dst), "%s/%s", data, profiles[i]);
        if (stat(dst, &st) != 0 && copy_file(src, dst))
          fprintf(stderr, "[port] copied controller profile %s to data root\n", profiles[i]);
        snprintf(dst, sizeof(dst), "%s/saves/%s", data, profiles[i]);
        if (stat(dst, &st) != 0 && copy_file(src, dst))
          fprintf(stderr, "[port] copied controller profile %s to saves\n", profiles[i]);
      }
    }
  } else {
    fprintf(stderr,
            "WARNING: GV_DATA not set to a valid directory; "
            "assets/OBB files will not be found.\n");
  }
}

#define TOUCH_SLOTS 5
static struct {
  int active;
  int x, y;
  int pending;
  int px, py;
} g_touch[TOUCH_SLOTS];

static struct {
  SDL_FingerID id;
  int used;
} g_fingers[TOUCH_SLOTS];

static void inject_touch(int action, int x, int y, int id) {
  static int (*fn)(int, int, int, int);
  if (!fn) fn = (int (*)(int, int, int, int))so_find_addr_safe("appOnTouch");
  if (fn) fn(action, x, y, id);
}

static void touch_down(int slot, int x, int y) {
  g_touch[slot].active = 1;
  g_touch[slot].x = x;
  g_touch[slot].y = y;
  g_touch[slot].pending = 0;

  inject_touch(1, x, y, slot);
}

static void touch_move_pending(int slot, int x, int y) {
  g_touch[slot].px = x;
  g_touch[slot].py = y;
  g_touch[slot].pending = 1;
}

static void touch_flush_moves(void) {
  for (int s = 0; s < TOUCH_SLOTS; s++) {
    if (!g_touch[s].active || !g_touch[s].pending) continue;
    g_touch[s].pending = 0;
    g_touch[s].x = g_touch[s].px;
    g_touch[s].y = g_touch[s].py;
    inject_touch(2, g_touch[s].x, g_touch[s].y, s);
  }
}

static void touch_up(int slot) {
  if (!g_touch[slot].active) return;
  g_touch[slot].active = 0;
  g_touch[slot].pending = 0;
  inject_touch(0, g_touch[slot].x, g_touch[slot].y, slot);
}

static int finger_find(SDL_FingerID id) {
  for (int s = 1; s < TOUCH_SLOTS; s++)
    if (g_fingers[s].used && g_fingers[s].id == id) return s;
  return -1;
}

static int finger_alloc(SDL_FingerID id) {
  int slot = finger_find(id);
  if (slot >= 0) return slot;
  for (int s = 1; s < TOUCH_SLOTS; s++) {
    if (!g_fingers[s].used) {
      g_fingers[s].used = 1;
      g_fingers[s].id = id;
      return s;
    }
  }
  return -1;
}

static void touch_release_all(void) {
  for (int s = 0; s < TOUCH_SLOTS; s++) touch_up(s);
  for (int s = 1; s < TOUCH_SLOTS; s++) g_fingers[s].used = 0;
}

#if GV_KB_MOUSE
static int kb_capture;
static int kb_relx, kb_rely;
static int kb_look_sent;
static float kb_velx, kb_vely;
static int kb_invert_y;
static int kb_manual_off;
static float kb_sens_x = -1.0f;
static float kb_sens_y = -1.0f;

static void kb_capture_set(int on) {
  if (on == kb_capture) return;
  if (on) {
    if (!g_window || mouse_engine_paused()) return;
    if (kb_sens_x < 0) {
      const char *base = getenv("GV_MOUSE_SENS");
      const char *ex = getenv("GV_MOUSE_SENS_X");
      const char *ey = getenv("GV_MOUSE_SENS_Y");
      float fb = base ? strtof(base, NULL) : 1.0f;
      kb_sens_x = ex ? strtof(ex, NULL) : fb;
      kb_sens_y = ey ? strtof(ey, NULL) : fb;
      if (kb_sens_x < 0.05f) kb_sens_x = 0.05f;
      if (kb_sens_x > 10.0f) kb_sens_x = 10.0f;
      if (kb_sens_y < 0.05f) kb_sens_y = 0.05f;
      if (kb_sens_y > 10.0f) kb_sens_y = 10.0f;
      const char *iy = getenv("GV_MOUSE_INVERT_Y");
      kb_invert_y = iy && iy[0] == '1';
    }
    kb_relx = kb_rely = 0;
    kb_velx = kb_vely = 0;
    kb_look_sent = 0;
    mouse_set_capture_active(1);
    SDL_SetRelativeMouseMode(SDL_TRUE);
    kb_capture = 1;
    fprintf(stderr,
            "[kb] mouse capture ON (sens_x %.2f sens_y %.2f invert_y %d)\n",
            kb_sens_x,
            kb_sens_y,
            kb_invert_y);
  } else {
    kb_capture = 0;
    if (g_window) SDL_SetRelativeMouseMode(SDL_FALSE);
    mouse_set_capture_active(0);
    mouse_clear();
    kb_look_sent = 0;
    keyboard_reset();
    fprintf(stderr, "[kb] mouse capture OFF\n");
  }
}

static void kb_release_capture(void) {
  if (kb_capture) kb_capture_set(0);
}
#endif

static void run_game_loop(void) {
  void *env = NVThreadGetCurrentJNIEnv();
  Uint64 last_time = SDL_GetPerformanceCounter();
  Uint64 perf_freq = SDL_GetPerformanceFrequency();

  SDL_StartTextInput();

  for (unsigned long f = 0;; f++) {
    g_frame_no = f;

    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_QUIT) {
        fprintf(stderr, "[main] SDL_QUIT received, shutting down\n");
        opensles_shim_stop_pump();
        fflush(stderr);
        _exit(0);
      }
      if (e.type == SDL_CONTROLLERDEVICEADDED)
        jni_gamepad_connect(e.cdevice.which);
      else if (e.type == SDL_CONTROLLERDEVICEREMOVED)
        jni_gamepad_disconnect(e.cdevice.which);
      else if (e.type == SDL_CONTROLLERDEVICEREMAPPED) {
        jni_gamepad_disconnect(e.cdevice.which);
        jni_gamepad_connect(e.cdevice.which);
      }
#if GV_KB_MOUSE
      else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_RIGHT) {
        if (kb_capture) {
          kb_capture_set(0);
          kb_manual_off = 1;
        } else {
          kb_manual_off = 0;
          kb_capture_set(1);
        }
      } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_MIDDLE) {
        jni_keyboard_key(97, 1);
      } else if (e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_MIDDLE) {
        jni_keyboard_key(97, 0);
      }
#endif
      else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
#if GV_KB_MOUSE
        if (kb_capture)
          jni_keyboard_key(96, 1);
        else
#endif
          touch_down(0, e.button.x, e.button.y);
      } else if (e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_LEFT) {
#if GV_KB_MOUSE
        if (kb_capture) {
          jni_keyboard_key(96, 0);
        } else
#endif
        {
          g_touch[0].x = e.button.x;
          g_touch[0].y = e.button.y;
          touch_up(0);
        }
      } else if (e.type == SDL_MOUSEMOTION) {
#if GV_KB_MOUSE
        if (kb_capture) {
          kb_relx += e.motion.xrel;
          kb_rely += e.motion.yrel;
        } else
#endif
            if (g_touch[0].active) {
          touch_move_pending(0, e.motion.x, e.motion.y);
        }
      }

      else if (e.type == SDL_FINGERDOWN) {
        int slot = finger_alloc(e.tfinger.fingerId);
        if (slot >= 0)
          touch_down(
              slot, (int)(e.tfinger.x * port_screen_w()), (int)(e.tfinger.y * port_screen_h()));
      } else if (e.type == SDL_FINGERUP) {
        int slot = finger_find(e.tfinger.fingerId);
        if (slot >= 0) {
          g_touch[slot].x = (int)(e.tfinger.x * port_screen_w());
          g_touch[slot].y = (int)(e.tfinger.y * port_screen_h());
          touch_up(slot);
          g_fingers[slot].used = 0;
        }
      } else if (e.type == SDL_FINGERMOTION) {
        int slot = finger_find(e.tfinger.fingerId);
        if (slot >= 0)
          touch_move_pending(
              slot, (int)(e.tfinger.x * port_screen_w()), (int)(e.tfinger.y * port_screen_h()));
      } else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
        touch_release_all();
#if GV_KB_MOUSE
        kb_release_capture();
#endif
      } else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
      } else if (e.type == SDL_TEXTINPUT)
        jni_keyboard_text(e.text.text);
      else if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_BACKSPACE) {
        jni_keyboard_backspace();
#if GV_KB_MOUSE
        jni_keyboard_key(67, 1);
#endif
      }
#if GV_KB_MOUSE
      else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
        int down = e.type == SDL_KEYDOWN;
        if (!down || !e.key.repeat) keyboard_key(e.key.keysym.sym, down);
      }
#endif
    }

#if GV_KB_MOUSE
    if (kb_capture && mouse_engine_paused()) kb_capture_set(0);
    if (!kb_manual_off && !mouse_engine_paused()) {
      int active = (g_frame_no - mouse_animator_frame()) < 30;
      if (active && !kb_capture)
        kb_capture_set(1);
      else if (!active && kb_capture)
        kb_capture_set(0);
    }
    if (kb_capture && (kb_relx || kb_rely)) {
      {
        static int mlog;
        if (++mlog <= 20)
          fprintf(stderr, "[kb] motion frame=%lu relx=%d rely=%d\n", g_frame_no, kb_relx, kb_rely);
      }
      mouse_look(kb_relx * kb_sens_x, kb_rely * kb_sens_y * (kb_invert_y ? 1.0f : -1.0f));
      kb_relx = kb_rely = 0;
    }
#endif
    if (g_touch[0].active && !(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON_LMASK)) {
#if GV_KB_MOUSE
      if (!kb_capture)
#endif
        touch_up(0);
    }
    touch_flush_moves();

    jni_pump_gamepad();
#if GV_KB_MOUSE
    keyboard_pump();
#endif
    jni_mark_can_render();
    jni_update();

    Uint64 current_time = SDL_GetPerformanceCounter();
    float dt = (float)(current_time - last_time) / (float)perf_freq;
    last_time = current_time;
    if (dt <= 0.0f || dt > 0.25f) dt = 1.0f / 60.0f;

    if (!jni_draw_frame(env, dt)) return;
  }
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;

  int devnull = open("/dev/null", O_RDONLY);
  if (devnull >= 0 && devnull != STDIN_FILENO) {
    dup2(devnull, STDIN_FILENO);
    close(devnull);
  }

  install_crash_handler();
  atexit(stream_guard_report);
  fprintf(stderr, "=== %s (Android) so-loader / x86 ===\n", GV_NAME);

  imports_init();
  preload_device_libs();
  check_data();

  int heap_mb = GAME_HEAP_MB;
  const char *hm = getenv("GV_HEAP_MB");
  if (hm && atoi(hm) > 0) heap_mb = atoi(hm);
  load_module(GAME_SO, heap_mb, dynlib_functions, dynlib_functions_count);

  install_patches();

  if (iap_offline_enabled()) {
    uintptr_t onload = so_find_addr_safe("JNI_OnLoad");
    if (onload) {
      iap_install_all(onload - 0x4df6c0);
    }
  }

  fprintf(stderr, "=== running jni_load (driver) ===\n");
  jni_load();
  port_engine_allow_contexts();

  run_game_loop();

  return 0;
}
