#include "keyboard.h"

#include <stdint.h>
#include <string.h>

#include "jni_shim.h"
#include "mouse.h"

#ifndef GV_KB_MOUSE
#define GV_KB_MOUSE 0
#endif

#if GV_KB_MOUSE
#include <SDL2/SDL.h>

enum { MODE_FOOT, MODE_VEHICLE, MODE_OTHER };

static int kb_w, kb_a, kb_s, kb_d;
static int kb_shift, kb_ctrl;
static int thr_sent, brk_sent;
static int kb_mode = -1;
static int stick_lx, stick_ly, stick_rx, stick_ry;
static uint8_t pressed[2048];
static int held_codes[64];
static int held_n;

static int kb_android_key(SDL_Keycode sym) {
  switch (sym) {
    case SDLK_w:
    case SDLK_s:
    case SDLK_a:
    case SDLK_d:
      return -1;
    case SDLK_UP:
      return 19;
    case SDLK_DOWN:
      return 20;
    case SDLK_LEFT:
      return 21;
    case SDLK_RIGHT:
      return 22;
    case SDLK_SPACE:
      return 99;
    case SDLK_RETURN:
      return 96;
    case SDLK_KP_ENTER:
      return 96;
    case SDLK_LSHIFT:
      return 103;
    case SDLK_RSHIFT:
      return 103;
    case SDLK_f:
      return 100;
    case SDLK_e:
      return 22;
    case SDLK_q:
      return 21;
    case SDLK_TAB:
      return 109;
    case SDLK_m:
      return 109;
    case SDLK_ESCAPE:
      return 108;
    case SDLK_BACKSPACE:
      return 67;
    case SDLK_c:
      return 99;
    case SDLK_g:
      return 97;
    case SDLK_r:
      return 97;
    case SDLK_1:
      return 8;
    case SDLK_2:
      return 9;
    case SDLK_3:
      return 10;
    case SDLK_4:
      return 11;
    case SDLK_5:
      return 12;
    case SDLK_6:
      return 13;
    case SDLK_7:
      return 14;
    case SDLK_8:
      return 15;
    case SDLK_9:
      return 16;
    default:
      return -1;
  }
}

static int kb_code_for(int sym) {
  if (kb_mode == MODE_VEHICLE && (sym == SDLK_LSHIFT || sym == SDLK_RSHIFT)) return -1;
  return kb_android_key((SDL_Keycode)sym);
}

static int kb_detect_mode(void) {
  int m = mouse_camera_mode();
  if (m == MOUSE_CAM_VEHICLE) return MODE_VEHICLE;
  if (m == MOUSE_CAM_FOOT) return MODE_FOOT;
  return MODE_OTHER;
}

static void held_add(int code) {
  for (int i = 0; i < held_n; i++)
    if (held_codes[i] == code) return;
  if (held_n < (int)(sizeof(held_codes) / sizeof(held_codes[0]))) held_codes[held_n++] = code;
}

static void held_remove(int code) {
  for (int i = 0; i < held_n; i++) {
    if (held_codes[i] == code) {
      held_codes[i] = held_codes[--held_n];
      return;
    }
  }
}

static void release_all_keys(void) {
  for (int i = 0; i < held_n; i++) jni_keyboard_key(held_codes[i], 0);
  held_n = 0;
}

static void send_sticks(int lx, int ly, int rx, int ry, int force) {
  if (force || lx != stick_lx || ly != stick_ly) {
    jni_left_stick(lx, ly);
    stick_lx = lx;
    stick_ly = ly;
  }
  if (rx != stick_rx || ry != stick_ry) {
    jni_right_stick(rx, ry);
    stick_rx = rx;
    stick_ry = ry;
  }
}

static void apply_sticks(int force) {
  int sx = (kb_d ? 255 : 0) - (kb_a ? 255 : 0);
  int sy = (kb_w ? 255 : 0) - (kb_s ? 255 : 0);
  if (sx && sy) {
    sx = sx * 180 / 255;
    sy = sy * 180 / 255;
  }
  if (kb_mode == MODE_VEHICLE) {
    if (kb_w != thr_sent) {
      jni_keyboard_key(103, kb_w);
      thr_sent = kb_w;
      if (kb_w)
        held_add(103);
      else
        held_remove(103);
    }
    if (kb_s != brk_sent) {
      jni_keyboard_key(102, kb_s);
      brk_sent = kb_s;
      if (kb_s)
        held_add(102);
      else
        held_remove(102);
    }
    int sly = (kb_shift ? 255 : 0) - (kb_ctrl ? 255 : 0);
    send_sticks(sx, sly, 0, 0, force);
  } else {
    send_sticks(sx, sy, 0, 0, force);
  }
}

void keyboard_key(int sym, int down) {
  if (sym >= 0 && sym < (int)sizeof(pressed)) pressed[sym] = down ? 1 : 0;
  if (sym == SDLK_w)
    kb_w = down;
  else if (sym == SDLK_a)
    kb_a = down;
  else if (sym == SDLK_s)
    kb_s = down;
  else if (sym == SDLK_d)
    kb_d = down;
  else if (sym == SDLK_LSHIFT || sym == SDLK_RSHIFT)
    kb_shift = down;
  else if (sym == SDLK_LCTRL || sym == SDLK_RCTRL)
    kb_ctrl = down;
  int code = kb_code_for(sym);
  if (code < 0) return;
  jni_keyboard_key(code, down);
  if (down)
    held_add(code);
  else
    held_remove(code);
}

void keyboard_pump(void) {
  static int candidate = -1;
  static int stable = 0;
  int detected = kb_detect_mode();
  if (detected == kb_mode) {
    candidate = detected;
    stable = 0;
  } else if (detected == candidate) {
    if (++stable < 3) {
      apply_sticks(0);
      return;
    }
    stable = 0;
  } else {
    candidate = detected;
    stable = 1;
    apply_sticks(0);
    return;
  }
  int mode = detected;
  if (mode != kb_mode) {
    release_all_keys();
    thr_sent = brk_sent = 0;
    for (int sym = 0; sym < (int)sizeof(pressed); sym++) {
      if (!pressed[sym]) continue;
      int code = kb_code_for(sym);
      if (code >= 0) {
        jni_keyboard_key(code, 1);
        held_add(code);
      }
    }
    kb_mode = mode;
    apply_sticks(1);
    return;
  }
  apply_sticks(0);
}

void keyboard_reset(void) {
  release_all_keys();
  memset(pressed, 0, sizeof(pressed));
  kb_w = kb_a = kb_s = kb_d = 0;
  kb_shift = kb_ctrl = 0;
  thr_sent = brk_sent = 0;
  send_sticks(0, 0, 0, 0, 1);
}
#else
void keyboard_key(int sym, int down) {
  (void)sym;
  (void)down;
}
void keyboard_pump(void) {}
void keyboard_reset(void) {}
#endif
