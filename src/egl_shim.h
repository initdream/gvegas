#ifndef EGL_SHIM_H
#define EGL_SHIM_H

#include <stdint.h>

int port_init_gl(void);
void port_swap_buffers(void);
int port_make_current(void);
void port_release_current(void);
void port_egl_objects(uintptr_t *display, uintptr_t *surface, uintptr_t *context);
int port_screen_w(void);
int port_screen_h(void);
int port_opengles_version(void);

void port_ensure_engine_context(void);
void port_engine_allow_contexts(void);

void *eglGetCurrentDisplay_shim(void);
void *eglGetCurrentSurface_shim(int which);
void *eglGetProcAddress_shim(const char *name);

#endif
