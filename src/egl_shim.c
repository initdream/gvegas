#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "so_util.h"

SDL_Window *g_window = NULL;
SDL_GLContext g_gl_context = NULL;

static int g_w = 0, g_h = 0;
static int g_opengles_version = 0;

static void *gl_real(const char *name) {
  static void *h;
  if (!h) h = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_GLOBAL);
  void *sym = h ? dlsym(h, name) : NULL;
  return sym ? sym : dlsym(RTLD_DEFAULT, name);
}

static const char *window_title(void) {
  const char *t = getenv("GV_TITLE");
  return t && *t ? t : "Port";
}

int port_screen_w(void) {
  return g_w;
}
int port_screen_h(void) {
  return g_h;
}
int port_opengles_version(void) {
  return g_opengles_version ? g_opengles_version : 196608;
}

int port_init_gl(void) {
  if (g_gl_context) return 1;

  if (SDL_WasInit(SDL_INIT_VIDEO) == 0 && SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
    fprintf(stderr, "[sdl] InitVideo: %s\n", SDL_GetError());
    if (getenv("SDL_VIDEODRIVER")) {
      unsetenv("SDL_VIDEODRIVER");
      if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
        fprintf(stderr, "[sdl] InitVideo (auto): %s\n", SDL_GetError());
      else
        fprintf(stderr, "[sdl] InitVideo OK driver auto='%s'\n", SDL_GetCurrentVideoDriver());
    }
  }

  SDL_DisplayMode dm;
  if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
    g_w = dm.w;
    g_h = dm.h;
  }
  const char *wenv = getenv("GV_W");
  const char *henv = getenv("GV_H");
  int windowed = (wenv && henv) ? 1 : 0;
  if (wenv && atoi(wenv) > 0) g_w = atoi(wenv);
  if (henv && atoi(henv) > 0) g_h = atoi(henv);

  if (g_w <= 0 || g_h <= 0) {
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
      g_w = dm.w;
      g_h = dm.h;
    }
  }

  int msaa = 0;
  {
    const char *e = getenv("GV_MSAA");
    if (e) msaa = atoi(e);
  }
  int gles_maj = 3, gles_min = 0;

  static const int alpha_try[] = {8, 0};
  int msaa_try[2] = {0, 0}, nmsaa = 1;
  if (msaa > 0) {
    msaa_try[0] = msaa;
    msaa_try[1] = 0;
    nmsaa = 2;
  }

  const char *win_style = "windowed";

  int win_x = SDL_WINDOWPOS_UNDEFINED, win_y = SDL_WINDOWPOS_UNDEFINED;
  int win_w = g_w, win_h = g_h;
  if (!windowed) {
    SDL_Rect db = {0, 0, g_w, g_h};
    SDL_GetDisplayBounds(0, &db);
    win_w = db.w < 1280 ? db.w : 1280;
    win_h = db.h < 720 ? db.h : 720;
    win_x = db.x + (db.w - win_w) / 2;
    win_y = db.y + (db.h - win_h) / 2;
  }
  fprintf(stderr, "[gl] creating window %dx%d style=%s\n", win_w, win_h, win_style);
  fflush(stderr);
  for (int j = 0; j < nmsaa && !g_window; j++)
    for (int i = 0; i < 2 && !g_window; i++) {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, gles_maj);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, gles_min);
      SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
      SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
      SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
      SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, alpha_try[i]);
      SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
      SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
      SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
      SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, msaa_try[j] ? 1 : 0);
      SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, msaa_try[j]);
      g_window = SDL_CreateWindow(
          window_title(), win_x, win_y, win_w, win_h, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
      if (!g_window)
        fprintf(stderr,
                "[sdl] CreateWindow alpha=%d msaa=%d: %s\n",
                alpha_try[i],
                msaa_try[j],
                SDL_GetError());
    }
  if (!g_window) return 0;

  const char *drv = SDL_GetCurrentVideoDriver();
  fprintf(stderr, "[gl] backend %s %dx%d video='%s'\n", win_style, g_w, g_h, drv ? drv : "?");

  int ctx_maj = gles_maj, ctx_min = gles_min;
  for (int attempt = 0; attempt < 2 && !g_gl_context; attempt++) {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, ctx_maj);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, ctx_min);
    g_gl_context = SDL_GL_CreateContext(g_window);
    if (!g_gl_context) {
      fprintf(stderr, "[sdl] GL_CreateContext (ES %d.%d): %s\n", ctx_maj, ctx_min, SDL_GetError());
      ctx_maj = 2;
      ctx_min = 0;
    }
  }
  if (!g_gl_context) return 0;
  SDL_GL_MakeCurrent(g_window, g_gl_context);

  SDL_GL_SetSwapInterval(1);

  if (!windowed) {
    fprintf(stderr, "[gl] requesting fullscreen-desktop\n");
    fflush(stderr);
    if (SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0)
      fprintf(stderr, "[sdl] SetWindowFullscreen: %s\n", SDL_GetError());
    else
      fprintf(stderr, "[gl] fullscreen-desktop active\n");
  }

  const GLubyte *r = glGetString(GL_RENDERER), *v = glGetString(GL_VERSION);
  fprintf(stderr,
          "[gl] SDL2 GLES2 %dx%d | EGL dpy=%p surf=%p ctx=%p | %s / %s\n",
          g_w,
          g_h,
          (void *)eglGetCurrentDisplay(),
          (void *)eglGetCurrentSurface(EGL_DRAW),
          (void *)eglGetCurrentContext(),
          r ? (const char *)r : "?",
          v ? (const char *)v : "?");
  if (v) {
    int vm = 0, vn = 0;
    g_opengles_version = sscanf((const char *)v, "OpenGL ES %d.%d", &vm, &vn) == 2
                             ? ((vm << 16) | (vn & 0xFFFF))
                             : 196608;
    if (g_opengles_version < 0x20000) g_opengles_version = 0x20000;
    if (g_opengles_version > 0x30002) g_opengles_version = 0x30002;
  } else {
    g_opengles_version = 196608;
  }
  return 1;
}

void port_egl_objects(uintptr_t *d, uintptr_t *s, uintptr_t *c) {
  uintptr_t real_d = (uintptr_t)eglGetCurrentDisplay();
  uintptr_t real_s = (uintptr_t)eglGetCurrentSurface(EGL_DRAW);
  uintptr_t real_c = (uintptr_t)eglGetCurrentContext();

  if (d) *d = (real_d != 0 && real_d != (uintptr_t)EGL_NO_DISPLAY) ? real_d : 0x1001;
  if (s) *s = (real_s != 0 && real_s != (uintptr_t)EGL_NO_SURFACE) ? real_s : 0x2002;
  if (c) *c = (real_c != 0 && real_c != (uintptr_t)EGL_NO_CONTEXT) ? real_c : 0x3003;
}

int port_make_current(void) {
  return SDL_GL_MakeCurrent(g_window, g_gl_context) == 0 ? 1 : 0;
}

void port_release_current(void) {
  SDL_GL_MakeCurrent(g_window, NULL);
}

void port_swap_buffers(void) {
  if (!g_window) return;
  SDL_GL_SwapWindow(g_window);

  glActiveTexture(GL_TEXTURE0);
}

void *eglGetCurrentDisplay_shim(void) {
  uintptr_t d, s, c;
  port_egl_objects(&d, &s, &c);
  return (void *)d;
}

void *eglGetCurrentSurface_shim(int which) {
  (void)which;
  uintptr_t d, s, c;
  port_egl_objects(&d, &s, &c);
  return (void *)s;
}

extern void hook_glShaderSource(GLuint, GLsizei, const GLchar *const *, const GLint *);
extern void hook_glLinkProgram(GLuint);
extern void hook_glAttachShader(GLuint, GLuint);
extern void hook_glUniform4fv(GLint, GLsizei, const GLfloat *);
extern void hook_glUniformMatrix4fv(GLint, GLsizei, GLboolean, const GLfloat *);
extern void hook_glUseProgram(GLuint);
extern void hook_glDeleteProgram(GLuint);
extern void *hook_glMapBufferRange(GLenum, GLintptr, GLsizeiptr, GLbitfield);
extern void hook_glBufferData(GLenum, GLsizeiptr, const void *, GLenum);
extern void hook_glBufferSubData(GLenum, GLintptr, GLsizeiptr, const void *);

static void (*real_glBindAttribLocation)(unsigned, unsigned, const char *);
static void hook_glBindAttribLocation(unsigned prog, unsigned idx, const char *name) {
  if (!real_glBindAttribLocation) real_glBindAttribLocation = gl_real("glBindAttribLocation");
  real_glBindAttribLocation(prog, idx, name);
}
static int (*real_glGetAttribLocation)(unsigned, const char *);
static int hook_glGetAttribLocation(unsigned prog, const char *name) {
  if (!real_glGetAttribLocation) real_glGetAttribLocation = gl_real("glGetAttribLocation");
  int r = real_glGetAttribLocation(prog, name);
  return r;
}

#define GV_GL_BUFFER_SIZE 0x8763
#define GV_GL_READ_ONLY_OES 0x88B8
#define GV_GL_READ_WRITE_OES 0x88BA
#define GV_GL_MAP_READ_BIT 0x0001
#define GV_GL_MAP_WRITE_BIT 0x0002
#define GV_GL_MAP_INVALIDATE_BUFFER_BIT 0x0004

typedef void *(*port_pfn_maprange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);

static void *port_glMapBufferOES(GLenum target, GLenum access) {
  static port_pfn_maprange map_range;
  if (!map_range) map_range = (port_pfn_maprange)hook_glMapBufferRange;
  GLint size = 0;
  glGetBufferParameteriv(target, GV_GL_BUFFER_SIZE, &size);
  if (size <= 0) return NULL;
  GLbitfield bits;
  if (access == GV_GL_READ_ONLY_OES)
    bits = GV_GL_MAP_READ_BIT;
  else if (access == GV_GL_READ_WRITE_OES)
    bits = GV_GL_MAP_READ_BIT | GV_GL_MAP_WRITE_BIT;
  else
    bits = GV_GL_MAP_WRITE_BIT | GV_GL_MAP_INVALIDATE_BUFFER_BIT;
  return map_range(target, 0, (GLsizeiptr)size, bits);
}

static void port_glResolveMultisampleFramebufferAPPLE(void) {}

static void *gl_ext_core(const char *name) {
  if (!strcmp(name, "glRenderbufferStorageMultisampleEXT") ||
      !strcmp(name, "glRenderbufferStorageMultisampleANGLE") ||
      !strcmp(name, "glRenderbufferStorageMultisampleIMG") ||
      !strcmp(name, "glRenderbufferStorageMultisampleAPPLE"))
    return gl_real("glRenderbufferStorageMultisample");
  if (!strcmp(name, "glBlitFramebufferEXT") || !strcmp(name, "glBlitFramebufferANGLE"))
    return gl_real("glBlitFramebuffer");
  if (!strcmp(name, "glDiscardFramebufferEXT")) return gl_real("glInvalidateFramebuffer");
  if (!strcmp(name, "glTexImage3DOES")) return gl_real("glTexImage3D");
  if (!strcmp(name, "glTexSubImage3DOES")) return gl_real("glTexSubImage3D");
  if (!strcmp(name, "glCompressedTexImage3DOES")) return gl_real("glCompressedTexImage3D");
  if (!strcmp(name, "glCompressedTexSubImage3DOES")) return gl_real("glCompressedTexSubImage3D");
  if (!strcmp(name, "glTexStorage2DEXT")) return gl_real("glTexStorage2D");
  if (!strcmp(name, "glTexStorage3DEXT")) return gl_real("glTexStorage3D");
  if (!strcmp(name, "glDrawBuffersNV") || !strcmp(name, "glDrawBuffersARB"))
    return gl_real("glDrawBuffers");
  if (!strcmp(name, "glReadBufferNV")) return gl_real("glReadBuffer");
  if (!strcmp(name, "glGenQueriesEXT")) return gl_real("glGenQueries");
  if (!strcmp(name, "glDeleteQueriesEXT")) return gl_real("glDeleteQueries");
  if (!strcmp(name, "glBeginQueryEXT")) return gl_real("glBeginQuery");
  if (!strcmp(name, "glEndQueryEXT")) return gl_real("glEndQuery");
  if (!strcmp(name, "glGetQueryObjectuivEXT")) return gl_real("glGetQueryObjectuiv");
  if (!strcmp(name, "glUnmapBufferOES")) return gl_real("glUnmapBuffer");
  if (!strcmp(name, "glGetBufferPointervOES")) return gl_real("glGetBufferPointerv");
  if (!strcmp(name, "glMapBufferRangeEXT")) return gl_real("glMapBufferRange");
  if (!strcmp(name, "glMapBufferOES")) return (void *)port_glMapBufferOES;
  if (!strcmp(name, "glResolveMultisampleFramebufferAPPLE"))
    return (void *)port_glResolveMultisampleFramebufferAPPLE;
  return NULL;
}

void *eglGetProcAddress_shim(const char *name) {
  if (!name) return NULL;
  if (!strcmp(name, "glShaderSource")) return (void *)hook_glShaderSource;
  if (!strcmp(name, "glCompileShader")) return gl_real("glCompileShader");
  if (!strcmp(name, "glLinkProgram")) return (void *)hook_glLinkProgram;
  if (!strcmp(name, "glAttachShader")) return (void *)hook_glAttachShader;
  if (!strcmp(name, "glUniform4fv")) return (void *)hook_glUniform4fv;
  if (!strcmp(name, "glUniformMatrix4fv")) return (void *)hook_glUniformMatrix4fv;
  if (!strcmp(name, "glUseProgram")) return (void *)hook_glUseProgram;
  if (!strcmp(name, "glDeleteProgram")) return (void *)hook_glDeleteProgram;
  if (!strcmp(name, "glBindAttribLocation")) return (void *)hook_glBindAttribLocation;
  if (!strcmp(name, "glGetAttribLocation")) return (void *)hook_glGetAttribLocation;
  if (!strcmp(name, "glMapBufferRange") || !strcmp(name, "glMapBufferRangeEXT") ||
      !strcmp(name, "glMapBufferRangeOES"))
    return (void *)hook_glMapBufferRange;
  if (!strcmp(name, "glBufferData")) return (void *)hook_glBufferData;
  if (!strcmp(name, "glBufferSubData")) return (void *)hook_glBufferSubData;
  {
    void *mapped = gl_ext_core(name);
    if (mapped) return mapped;
  }

  static void *(*real_eglGetProcAddress)(const char *) = NULL;
  static int tried;
  if (!tried) {
    tried = 1;
    void *cand = dlsym(RTLD_DEFAULT, "eglGetProcAddress");
    if (cand && cand != (void *)eglGetProcAddress_shim) real_eglGetProcAddress = cand;
  }
  void *p = real_eglGetProcAddress ? real_eglGetProcAddress(name) : NULL;
  if (!p) p = (name[0] == 'g' && name[1] == 'l') ? gl_real(name) : dlsym(RTLD_DEFAULT, name);
  return p;
}
