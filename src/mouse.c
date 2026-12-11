#include "mouse.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "so_util.h"

#ifndef GV_KB_MOUSE
#define GV_KB_MOUSE 0
#endif

#if GV_KB_MOUSE
extern unsigned long g_frame_no;
static volatile int g_engine_paused;
static volatile unsigned long g_animator_frame;
static volatile float g_mouse_dx, g_mouse_dy;
static volatile int g_capture_active;
static volatile int g_cam_mode;
static volatile unsigned long g_cam_mode_frame;

static void cam_stamp_mode(int mode) {
  g_cam_mode = mode;
  g_cam_mode_frame = g_frame_no;
}

static void trace_app_pause(void) {
  g_engine_paused = 1;
}

static void trace_app_resume(void) {
  g_engine_paused = 0;
}

static void trace_animator(void) {
  g_animator_frame = g_frame_no;
}

typedef void (*cam_animate_fn)(int);
static cam_animate_fn g_cam_real[7];
static int (*g_cam_fwd)(int, float, float);
static int (*g_cam_vel_real2)(int, float, float);

__attribute__((force_align_arg_pointer)) static void cam_inject_mouse(int cam) {
  float mdx = g_mouse_dx * 0.324f;
  float mdy = g_mouse_dy * -1.16f;
  g_mouse_dx = g_mouse_dy = 0;
  g_cam_fwd(cam, mdx, mdy);
  {
    uint8_t *tb = (uint8_t *)text_base;
    uint8_t *st = tb + 0x20d49a0;
    void *s28 = *(void **)(st + 40);
    if (s28 && port_valid_ptr((char *)s28 + 148)) {
      char *arr = *(char **)((char *)s28 + 140);
      int mode = *(int *)((char *)s28 + 144);
      int face_ok = mode >= 0 && mode <= 3 && arr && port_valid_ptr(arr + mode * 32 + 2) &&
                    *(uint8_t *)(arr + mode * 32 + 1) != 0;
      if (!face_ok && arr && port_valid_ptr(arr + 4 * 32)) {
        int idx = 0;
        while (idx < 4 && *(uint8_t *)(arr + idx * 32 + 1) == 0) idx++;
        if (idx == 4) {
          idx = 0;
          *(uint8_t *)(arr + 1) = 1;
        }
        *(int *)((char *)s28 + 144) = idx;
      }
    }
  }
}

static void cam_apply_mouse(int cam, int slot) {
  (void)slot;
  if (!g_capture_active || (g_mouse_dx == 0.0f && g_mouse_dy == 0.0f)) return;
  if (!cam || !port_valid_ptr((void *)((uintptr_t)cam + 12)) || !g_cam_fwd) {
    g_mouse_dx = g_mouse_dy = 0;
    return;
  }
  cam_inject_mouse(cam);
}

static void port_cam_animate0(int cam) {
  cam_stamp_mode(MOUSE_CAM_OTHER);
  cam_apply_mouse(cam, 0);
  g_cam_real[0](cam);
}

static void port_cam_animate1(int cam) {
  cam_stamp_mode(MOUSE_CAM_VEHICLE);
  cam_apply_mouse(cam, 1);
  g_cam_real[1](cam);
}

static void port_cam_animate2(int cam) {
  cam_stamp_mode(MOUSE_CAM_OTHER);
  cam_apply_mouse(cam, 2);
  g_cam_real[2](cam);
}

static void port_cam_animate3(int cam) {
  cam_stamp_mode(MOUSE_CAM_OTHER);
  cam_apply_mouse(cam, 3);
  g_cam_real[3](cam);
}

static void port_cam_animate4(int cam) {
  cam_stamp_mode(MOUSE_CAM_FOOT);
  cam_apply_mouse(cam, 4);
  g_cam_real[4](cam);
}

static void port_cam_animate5(int cam) {
  cam_stamp_mode(MOUSE_CAM_OTHER);
  cam_apply_mouse(cam, 5);
  g_cam_real[5](cam);
}

__attribute__((force_align_arg_pointer)) static int port_cam_vel(int cam, float dx, float dy) {
  if (g_capture_active && (g_mouse_dx != 0.0f || g_mouse_dy != 0.0f)) {
    dx += g_mouse_dx * 0.324f;
    dy += g_mouse_dy * -1.16f;
    g_mouse_dx = g_mouse_dy = 0;
  }
  return g_cam_vel_real2(cam, dx, dy);
}

__attribute__((force_align_arg_pointer)) static void port_cam_bf(int cam, float dt) {
  cam_stamp_mode(MOUSE_CAM_FOOT);
  if (g_capture_active && cam && port_valid_ptr((void *)((uintptr_t)cam + 12)) &&
      (g_mouse_dx != 0.0f || g_mouse_dy != 0.0f) && g_cam_fwd)
    cam_inject_mouse(cam);
  ((void (*)(int, float))g_cam_real[6])(cam, dt);
}

static uint8_t *kb_alloc_cave(uintptr_t base) {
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
}

static void install_one_integrator(
    uintptr_t base, uintptr_t off, int stolen, int npushes, void *wrapper, int slot) {
  uint8_t *fn = (uint8_t *)(base + off);
  if (npushes) {
    if (fn[npushes] != 0xe8 || fn[npushes + 5] != 0x81 || fn[npushes + 6] != 0xc3) return;
  }
  uint8_t *cave = kb_alloc_cave(base);
  if (cave == MAP_FAILED) return;
  uint8_t *p = cave;
  if (npushes) {
    memcpy(p, fn, npushes);
    p += npushes;
    *p++ = 0xbb;
    *(uint32_t *)p = (uint32_t)(uintptr_t)(fn + npushes + 5);
    p += 4;
    *p++ = 0x81;
    *p++ = 0xc3;
    *(uint32_t *)p = *(uint32_t *)(fn + npushes + 7);
    p += 4;
  } else {
    memcpy(p, fn, stolen);
    p += stolen;
  }
  *p++ = 0xe9;
  *(int32_t *)p = (int32_t)((uintptr_t)(fn + stolen) - (uintptr_t)(p + 4));
  p += 4;
  __builtin___clear_cache((char *)cave, (char *)p);
  g_cam_real[slot] = (cam_animate_fn)cave;
  hook_x86((uintptr_t)fn, (uintptr_t)wrapper);
}

static void install_camera_hook(uintptr_t base) {
  install_one_integrator(base, 0x975c00, 8, 0, (void *)port_cam_animate0, 0);
  install_one_integrator(base, 0x9cf9e0, 7, 0, (void *)port_cam_animate1, 1);
  install_one_integrator(base, 0x96cc40, 13, 2, (void *)port_cam_animate2, 2);
  install_one_integrator(base, 0x9c9ba0, 14, 3, (void *)port_cam_animate3, 3);
  install_one_integrator(base, 0x9ce8e0, 7, 0, (void *)port_cam_animate4, 4);
  install_one_integrator(base, 0x9c8890, 7, 0, (void *)port_cam_animate5, 5);
  install_one_integrator(base, 0xbfede0, 8, 0, (void *)port_cam_bf, 6);
  g_cam_fwd = (int (*)(int, float, float))(void *)(base + 0x5ad160);
  {
    uint8_t *fn = (uint8_t *)(base + 0x965b70);
    if (fn[0] == 0x56 && fn[1] == 0x53 && fn[2] == 0xe8 && fn[7] == 0x81 && fn[8] == 0xc3 &&
        fn[13] == 0x8d && fn[14] == 0x64 && fn[15] == 0x24 && fn[16] == 0xfc) {
      uint8_t *cave = kb_alloc_cave(base);
      if (cave != MAP_FAILED) {
        uint8_t *p = cave;
        *p++ = 0x56;
        *p++ = 0x53;
        *p++ = 0xbb;
        *(uint32_t *)p = (uint32_t)(uintptr_t)(fn + 7);
        p += 4;
        memcpy(p, fn + 7, 6);
        p += 6;
        memcpy(p, fn + 13, 4);
        p += 4;
        *p++ = 0xe9;
        *(int32_t *)p = (int32_t)((uintptr_t)(fn + 17) - (uintptr_t)(p + 4));
        p += 4;
        __builtin___clear_cache((char *)cave, (char *)p);
        g_cam_vel_real2 = (int (*)(int, float, float))(void *)cave;
        hook_x86((uintptr_t)fn, (uintptr_t)port_cam_vel);
      }
    }
  }
}
#endif

void mouse_install_hooks(void) {
#if GV_KB_MOUSE
  uintptr_t base = (uintptr_t)text_base;
  port_install_entry_trace(base, 0x4df4d0, (void *)trace_app_pause, 0, "appPause");
  port_install_entry_trace(base, 0x4df520, (void *)trace_app_resume, 0, "appResume");
  port_install_entry_trace(base, 0xd5da40, (void *)trace_animator, 0, "animApply");
  port_install_entry_trace(base, 0xd5cb40, (void *)trace_animator, 0, "animApplyEx");
  port_install_entry_trace(base, 0xd5d220, (void *)trace_animator, 0, "animPrep");
  port_install_entry_trace(base, 0xd5d2f0, (void *)trace_animator, 0, "animPrep2");
  install_camera_hook(base);
#endif
}

void mouse_look(float dx, float dy) {
#if GV_KB_MOUSE
  g_mouse_dx += dx;
  g_mouse_dy += dy;
#else
  (void)dx;
  (void)dy;
#endif
}

void mouse_set_capture_active(int on) {
#if GV_KB_MOUSE
  g_capture_active = on;
  if (!on) g_mouse_dx = g_mouse_dy = 0;
#else
  (void)on;
#endif
}

void mouse_clear(void) {
#if GV_KB_MOUSE
  g_mouse_dx = g_mouse_dy = 0;
#endif
}

unsigned long mouse_animator_frame(void) {
#if GV_KB_MOUSE
  return g_animator_frame;
#else
  return 0;
#endif
}

int mouse_camera_mode(void) {
#if GV_KB_MOUSE
  if ((g_frame_no - g_cam_mode_frame) < 30) return g_cam_mode;
  return MOUSE_CAM_OTHER;
#else
  return MOUSE_CAM_OTHER;
#endif
}

int mouse_engine_paused(void) {
#if GV_KB_MOUSE
  return g_engine_paused;
#else
  return 0;
#endif
}
