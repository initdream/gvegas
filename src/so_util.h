#ifndef __SO_UTIL_H__
#define __SO_UTIL_H__

#include <stddef.h>
#include <stdint.h>

#define ALIGN_MEM(x, align) (((x) + ((align) - 1)) & ~((align) - 1))

typedef struct {
  char *symbol;
  uintptr_t func;
} DynLibFunction;

typedef struct {
  void *load_base;
  void *phdr;
  int phnum;
  const char *name;
} LoadedModule;

#define MAX_MODULES 8
extern LoadedModule g_modules[MAX_MODULES];
extern int g_num_modules;

extern void *text_base, *data_base;
extern size_t text_size, data_size;
extern void *tls_template;
extern size_t tls_init_size, tls_total_size, tls_align;

void hook_x86(uintptr_t addr, uintptr_t dst);
void hook_x86_call(uintptr_t addr, uintptr_t dst);
void so_patch_nop(uintptr_t addr);
#define hook_x64 hook_x86

void so_make_text_writable(void);
void so_make_text_executable(void);
void so_flush_caches(void);
int so_load(const char *filename, void *base, size_t max_size);
int so_relocate(void);
int so_resolve(DynLibFunction *funcs, int num_funcs, int taint_missing_imports);
void so_execute_init_array(void);
uintptr_t so_find_addr_safe(const char *symbol);
void so_finalize(void);

int port_valid_ptr(const void *p);
void port_install_entry_trace(
    uintptr_t base, uintptr_t fn_off, void *logger, int nargs, const char *what);

#endif
