#define _GNU_SOURCE
#include "so_util.h"

#include <dlfcn.h>
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef EM_386
#define EM_386 3
#endif
#ifndef R_386_NONE
#define R_386_NONE 0
#endif
#ifndef R_386_32
#define R_386_32 1
#endif
#ifndef R_386_PC32
#define R_386_PC32 2
#endif
#ifndef R_386_GLOB_DAT
#define R_386_GLOB_DAT 6
#endif
#ifndef R_386_JMP_SLOT
#define R_386_JMP_SLOT 7
#endif
#ifndef R_386_RELATIVE
#define R_386_RELATIVE 8
#endif
#ifndef R_386_TLS_TPOFF
#define R_386_TLS_TPOFF 14
#endif
#ifndef R_386_TLS_DTPMOD32
#define R_386_TLS_DTPMOD32 35
#endif
#ifndef R_386_TLS_DTPOFF32
#define R_386_TLS_DTPOFF32 36
#endif
#ifndef R_386_TLS_TPOFF32
#define R_386_TLS_TPOFF32 37
#endif
#ifndef R_386_IRELATIVE
#define R_386_IRELATIVE 42
#endif

void *text_base, *data_base;
size_t text_size, data_size;
void *tls_template = NULL;
size_t tls_init_size = 0;
size_t tls_total_size = 0;
size_t tls_align = 1;

LoadedModule g_modules[MAX_MODULES];
int g_num_modules = 0;

static void *load_base;
static size_t load_size;
static void *so_base;
static Elf32_Ehdr *elf_hdr;
static Elf32_Phdr *prog_hdr;
static Elf32_Shdr *sec_hdr;
static Elf32_Sym *syms;
static int num_syms;
static char *shstrtab, *dynstrtab;

static void *g_libc_handle = NULL;
static void *g_libpthread_handle = NULL;

void so_flush_caches(void) {
  __builtin___clear_cache((char *)load_base, (char *)load_base + load_size);
}

static void hook_x86_op(uintptr_t addr, uintptr_t dst, uint8_t op) {
  uint8_t *hook = (uint8_t *)addr;
  size_t page_size = sysconf(_SC_PAGESIZE);
  uintptr_t page_start = addr & ~(page_size - 1);
  size_t len = ((addr + 5) - page_start + page_size - 1) & ~(page_size - 1);

  if (mprotect((void *)page_start, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    perror("[so_util] mprotect RWX (hook)");
    return;
  }
  hook[0] = op;
  *(int32_t *)(hook + 1) = (int32_t)(uint32_t)(dst - (addr + 5));
  if (mprotect((void *)page_start, len, PROT_READ | PROT_EXEC) != 0)
    perror("[so_util] mprotect RX (hook)");
  __builtin___clear_cache((char *)hook, (char *)hook + 5);
}

void hook_x86(uintptr_t addr, uintptr_t dst) {
  hook_x86_op(addr, dst, 0xE9);
}
void hook_x86_call(uintptr_t addr, uintptr_t dst) {
  hook_x86_op(addr, dst, 0xE8);
}

void so_patch_nop(uintptr_t addr) {
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t page = addr & ~(ps - 1);
  mprotect((void *)page, ps, PROT_READ | PROT_WRITE | PROT_EXEC);
  *(uint8_t *)addr = 0x90;
  mprotect((void *)page, ps, PROT_READ | PROT_EXEC);
  __builtin___clear_cache((char *)addr, (char *)addr + 1);
}

void so_finalize(void) {
  if (!text_base || !text_size) return;
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t align_text = (uintptr_t)text_base & ~(ps - 1);
  size_t align_size = ((uintptr_t)text_base + text_size - align_text + ps - 1) & ~(ps - 1);
  mprotect((void *)align_text, align_size, PROT_READ | PROT_EXEC);
}

extern void __register_frame(const void *begin);

int so_load(const char *filename, void *base, size_t max_size) {
  FILE *fd = fopen(filename, "rb");
  if (!fd) return -1;
  fseek(fd, 0, SEEK_END);
  size_t so_size = ftell(fd);
  fseek(fd, 0, SEEK_SET);

  so_base = malloc(so_size);
  if (!so_base) {
    fclose(fd);
    return -1;
  }
  if (fread(so_base, so_size, 1, fd) != 1) {
    free(so_base);
    fclose(fd);
    return -1;
  }
  fclose(fd);

  elf_hdr = (Elf32_Ehdr *)so_base;
  if (memcmp(elf_hdr->e_ident, ELFMAG, SELFMAG) != 0 || elf_hdr->e_ident[EI_CLASS] != ELFCLASS32 ||
      elf_hdr->e_machine != EM_386) {
    fprintf(stderr, "[so_util] %s is not a 32-bit x86 (ELF32/EM_386) module\n", filename);
    free(so_base);
    return -1;
  }

  prog_hdr = (Elf32_Phdr *)((uintptr_t)so_base + elf_hdr->e_phoff);
  sec_hdr = (Elf32_Shdr *)((uintptr_t)so_base + elf_hdr->e_shoff);
  shstrtab = (char *)((uintptr_t)so_base + sec_hdr[elf_hdr->e_shstrndx].sh_offset);

  size_t max_end = 0;
  int exec_seg = -1;
  for (int i = 0; i < elf_hdr->e_phnum; i++) {
    if (prog_hdr[i].p_type == PT_LOAD) {
      size_t end = prog_hdr[i].p_vaddr + prog_hdr[i].p_memsz;
      if (end > max_end) max_end = end;
      if ((prog_hdr[i].p_flags & PF_X) == PF_X) exec_seg = i;
    } else if (prog_hdr[i].p_type == PT_TLS) {
      tls_template = (void *)((uintptr_t)so_base + prog_hdr[i].p_offset);
      tls_init_size = prog_hdr[i].p_filesz;
      tls_total_size = prog_hdr[i].p_memsz;
      tls_align = prog_hdr[i].p_align ? prog_hdr[i].p_align : 1;
    }
  }

  load_size = ALIGN_MEM(max_end, 0x1000);
  if (load_size > max_size) {
    fprintf(
        stderr, "[so_util] %s needs %zu bytes, heap is %zu bytes\n", filename, load_size, max_size);
    free(so_base);
    return -1;
  }

  load_base = base;
  memset(load_base, 0, load_size);

  for (int i = 0; i < elf_hdr->e_phnum; i++) {
    if (prog_hdr[i].p_type != PT_LOAD) continue;
    memcpy((void *)((uintptr_t)load_base + prog_hdr[i].p_vaddr),
           (void *)((uintptr_t)so_base + prog_hdr[i].p_offset),
           prog_hdr[i].p_filesz);
  }

  if (exec_seg >= 0) {
    text_size = prog_hdr[exec_seg].p_memsz;
    text_base = (void *)((uintptr_t)load_base + prog_hdr[exec_seg].p_vaddr);
  } else {
    text_size = 0;
    text_base = NULL;
  }
  data_base = load_base;
  data_size = load_size;

  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".dynsym") == 0) {
      syms = (Elf32_Sym *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                              : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      num_syms = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Sym));
    } else if (strcmp(sh_name, ".dynstr") == 0) {
      dynstrtab = (char *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                              : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
    } else if (strcmp(sh_name, ".eh_frame") == 0) {
    }
  }

  if (g_num_modules < MAX_MODULES) {
    g_modules[g_num_modules].load_base = load_base;
    g_modules[g_num_modules].phdr = prog_hdr;
    g_modules[g_num_modules].phnum = elf_hdr->e_phnum;
    g_modules[g_num_modules].name = strdup(filename);
    g_num_modules++;
  }

  return 0;
}

int so_relocate(void) {
  int total_relocs = 0;
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    if (sec_hdr[i].sh_type == SHT_REL) {
      Elf32_Rel *rels =
          (Elf32_Rel *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                           : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rel));

      for (int j = 0; j < count; j++) {
        uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
        Elf32_Sym *sym = &syms[ELF32_R_SYM(rels[j].r_info)];
        int type = ELF32_R_TYPE(rels[j].r_info);

        if (type == R_386_RELATIVE) {
          *ptr += (uint32_t)(uintptr_t)load_base;
          total_relocs++;
        } else if (type == R_386_32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr += (uint32_t)(uintptr_t)load_base + sym->st_value;
            total_relocs++;
          }
        } else if (type == R_386_PC32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr += (uint32_t)(uintptr_t)load_base + sym->st_value - (uint32_t)(uintptr_t)ptr;
            total_relocs++;
          }
        } else if (type == R_386_GLOB_DAT || type == R_386_JMP_SLOT) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = (uint32_t)(uintptr_t)load_base + sym->st_value;
            total_relocs++;
          }
        } else if (type == R_386_TLS_TPOFF) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr += sym->st_value - (uint32_t)tls_total_size;
            total_relocs++;
          }
        } else if (type == R_386_TLS_TPOFF32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr += (uint32_t)tls_total_size - sym->st_value;
            total_relocs++;
          }
        } else if (type == R_386_TLS_DTPOFF32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr += sym->st_value;
            total_relocs++;
          }
        } else if (type == R_386_TLS_DTPMOD32) {
          *ptr = 1;
          total_relocs++;
        }
      }
    } else if (sec_hdr[i].sh_type == SHT_RELA) {
      Elf32_Rela *rels =
          (Elf32_Rela *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                            : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rela));

      for (int j = 0; j < count; j++) {
        uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
        Elf32_Sym *sym = &syms[ELF32_R_SYM(rels[j].r_info)];
        int type = ELF32_R_TYPE(rels[j].r_info);

        if (type == R_386_RELATIVE) {
          *ptr = (uint32_t)(uintptr_t)load_base + rels[j].r_addend;
          total_relocs++;
        } else if (type == R_386_32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = (uint32_t)(uintptr_t)load_base + sym->st_value + rels[j].r_addend;
            total_relocs++;
          }
        } else if (type == R_386_PC32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = (uint32_t)(uintptr_t)load_base + sym->st_value + rels[j].r_addend -
                   (uint32_t)(uintptr_t)ptr;
            total_relocs++;
          }
        } else if (type == R_386_GLOB_DAT || type == R_386_JMP_SLOT) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = (uint32_t)(uintptr_t)load_base + sym->st_value + rels[j].r_addend;
            total_relocs++;
          }
        } else if (type == R_386_TLS_TPOFF) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = sym->st_value + rels[j].r_addend - (uint32_t)tls_total_size;
            total_relocs++;
          }
        } else if (type == R_386_TLS_TPOFF32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = (uint32_t)tls_total_size - (sym->st_value + rels[j].r_addend);
            total_relocs++;
          }
        } else if (type == R_386_TLS_DTPOFF32) {
          if (sym->st_shndx != SHN_UNDEF) {
            *ptr = sym->st_value + rels[j].r_addend;
            total_relocs++;
          }
        } else if (type == R_386_TLS_DTPMOD32) {
          *ptr = 1;
          total_relocs++;
        }
      }
    }
  }
  printf("[so_util] Relocated %d internal pointers.\n", total_relocs);
  return 0;
}

static uintptr_t resolve_import_symbol(const char *name, DynLibFunction *funcs, int num_funcs) {
  uintptr_t resolved = 0;

  for (int k = 0; k < num_funcs; k++) {
    if (strcmp(name, funcs[k].symbol) == 0) {
      resolved = funcs[k].func;
      break;
    }
  }

  if (!resolved) resolved = (uintptr_t)dlsym(RTLD_DEFAULT, name);
  if (!resolved && g_libc_handle) resolved = (uintptr_t)dlsym(g_libc_handle, name);
  if (!resolved && g_libpthread_handle) resolved = (uintptr_t)dlsym(g_libpthread_handle, name);
  return resolved;
}

int so_resolve(DynLibFunction *funcs, int num_funcs, int taint_missing_imports) {
  int resolved_count = 0;

  if (!g_libc_handle) g_libc_handle = dlopen("libc.so.6", RTLD_LAZY | RTLD_GLOBAL);
  if (!g_libpthread_handle)
    g_libpthread_handle = dlopen("libpthread.so.0", RTLD_LAZY | RTLD_GLOBAL);

  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    if (sec_hdr[i].sh_type == SHT_REL) {
      Elf32_Rel *rels =
          (Elf32_Rel *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                           : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rel));

      for (int j = 0; j < count; j++) {
        uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
        Elf32_Sym *sym = &syms[ELF32_R_SYM(rels[j].r_info)];
        int type = ELF32_R_TYPE(rels[j].r_info);

        if (sym->st_shndx != SHN_UNDEF) continue;

        if (type == R_386_GLOB_DAT || type == R_386_JMP_SLOT || type == R_386_32 ||
            type == R_386_PC32) {
          char *name = dynstrtab + sym->st_name;
          uintptr_t resolved = resolve_import_symbol(name, funcs, num_funcs);

          if (resolved) {
            if (type == R_386_32)
              *ptr += (uint32_t)resolved;
            else if (type == R_386_PC32)
              *ptr += (uint32_t)resolved - (uint32_t)(uintptr_t)ptr;
            else
              *ptr = (uint32_t)resolved;
            resolved_count++;
          } else {
            *ptr = taint_missing_imports ? rels[j].r_offset : 0;
            char *error = dlerror();
            fprintf(stderr,
                    "*** UNRESOLVED import: \"%s\" (dlerror: %s) ***\n",
                    name,
                    error ? error : "none");
          }
        } else if (type == R_386_TLS_TPOFF) {
          *ptr += sym->st_value - (uint32_t)tls_total_size;
          resolved_count++;
        } else if (type == R_386_TLS_TPOFF32) {
          *ptr += (uint32_t)tls_total_size - sym->st_value;
          resolved_count++;
        }
      }
    } else if (sec_hdr[i].sh_type == SHT_RELA) {
      Elf32_Rela *rels =
          (Elf32_Rela *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                            : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rela));

      for (int j = 0; j < count; j++) {
        uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
        Elf32_Sym *sym = &syms[ELF32_R_SYM(rels[j].r_info)];
        int type = ELF32_R_TYPE(rels[j].r_info);

        if (sym->st_shndx != SHN_UNDEF) continue;

        if (type == R_386_GLOB_DAT || type == R_386_JMP_SLOT || type == R_386_32 ||
            type == R_386_PC32) {
          char *name = dynstrtab + sym->st_name;
          uintptr_t resolved = resolve_import_symbol(name, funcs, num_funcs);

          if (resolved) {
            if (type == R_386_PC32)
              *ptr = (uint32_t)resolved + rels[j].r_addend - (uint32_t)(uintptr_t)ptr;
            else
              *ptr = (uint32_t)resolved + rels[j].r_addend;
            resolved_count++;
          } else {
            *ptr = taint_missing_imports ? rels[j].r_offset : 0;
            char *error = dlerror();
            fprintf(stderr,
                    "*** UNRESOLVED import: \"%s\" (dlerror: %s) ***\n",
                    name,
                    error ? error : "none");
          }
        } else if (type == R_386_TLS_TPOFF) {
          *ptr = sym->st_value + rels[j].r_addend - (uint32_t)tls_total_size;
          resolved_count++;
        } else if (type == R_386_TLS_TPOFF32) {
          *ptr = (uint32_t)tls_total_size - (sym->st_value + rels[j].r_addend);
          resolved_count++;
        }
      }
    }
  }

  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    if (sec_hdr[i].sh_type == SHT_REL) {
      Elf32_Rel *rels =
          (Elf32_Rel *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                           : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rel));
      for (int j = 0; j < count; j++) {
        if (ELF32_R_TYPE(rels[j].r_info) == R_386_IRELATIVE) {
          uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
          uint32_t (*resolver)(void) = (uint32_t (*)(void))((uintptr_t)load_base + *ptr);
          *ptr = resolver();
          resolved_count++;
        }
      }
    } else if (sec_hdr[i].sh_type == SHT_RELA) {
      Elf32_Rela *rels =
          (Elf32_Rela *)(sec_hdr[i].sh_addr ? ((uintptr_t)load_base + sec_hdr[i].sh_addr)
                                            : ((uintptr_t)so_base + sec_hdr[i].sh_offset));
      int count = (int)(sec_hdr[i].sh_size / sizeof(Elf32_Rela));
      for (int j = 0; j < count; j++) {
        if (ELF32_R_TYPE(rels[j].r_info) == R_386_IRELATIVE) {
          uint32_t *ptr = (uint32_t *)((uintptr_t)load_base + rels[j].r_offset);
          uint32_t (*resolver)(void) =
              (uint32_t (*)(void))((uintptr_t)load_base + rels[j].r_addend);
          *ptr = resolver();
          resolved_count++;
        }
      }
    }
  }

  printf("[so_util] Resolved %d import symbols.\n", resolved_count);
  return 0;
}

void so_execute_init_array(void) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".init_array") == 0) {
      int n = (int)(sec_hdr[i].sh_size / sizeof(void *));
      int (**init_array)(void) = (void *)((uintptr_t)load_base + sec_hdr[i].sh_addr);
      printf("so_execute_init_array: Executing %d constructors...\n", n);
      for (int j = 0; j < n; j++) {
        if (init_array[j] != NULL && (uintptr_t)init_array[j] != (uintptr_t)-1) {
          init_array[j]();
        }
      }
    }
  }
}

uintptr_t so_find_addr_safe(const char *symbol) {
  for (int i = 0; i < num_syms; i++) {
    char *name = dynstrtab + syms[i].st_name;
    if (strcmp(name, symbol) == 0) return (uintptr_t)load_base + syms[i].st_value;
  }
  return 0;
}

void so_make_text_writable(void) {
  if (!text_base || !text_size) return;
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t start = (uintptr_t)text_base & ~(ps - 1);
  size_t len = ((uintptr_t)text_base + text_size - start + ps - 1) & ~(ps - 1);
  if (mprotect((void *)start, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    perror("so_make_text_writable");
}

void so_make_text_executable(void) {
  if (!text_base || !text_size) return;
  size_t ps = sysconf(_SC_PAGESIZE);
  uintptr_t start = (uintptr_t)text_base & ~(ps - 1);
  size_t len = ((uintptr_t)text_base + text_size - start + ps - 1) & ~(ps - 1);
  if (mprotect((void *)start, len, PROT_READ | PROT_EXEC) != 0) perror("so_make_text_executable");
}

int port_valid_ptr(const void *p) {
  uintptr_t v = (uintptr_t)p;
  if (!(v > 0x10000 && v < 0xfffff000u)) return 0;

  unsigned char vec = 0;
  return mincore((void *)(v & ~(uintptr_t)4095), 4096, &vec) == 0 && (vec & 1);
}

static uint8_t *g_entry_cave;
void port_install_entry_trace(
    uintptr_t base, uintptr_t fn_off, void *logger, int nargs, const char *what) {
  uint8_t *fn = (uint8_t *)(base + fn_off);
  unsigned calloff = ~0u;
  int32_t imm = 0;
  for (unsigned i = 0; i < 40; i++) {
    if (fn[i] == 0xe8 && fn[i + 5] == 0x81 && fn[i + 6] == 0xc3) {
      calloff = i;
      memcpy(&imm, fn + i + 7, sizeof(imm));
      break;
    }
  }
  if (calloff == ~0u) {
    fprintf(stderr, "[mission] %s: no PIC prologue, entry hook skipped\n", what);
    return;
  }
  unsigned replay = calloff + 11;
  if (!g_entry_cave) {
    for (intptr_t d = 0x2000000; d <= 0x40000000 && !g_entry_cave; d += 0x4000000) {
      for (int s = 0; s < 2 && !g_entry_cave; s++) {
        void *hint = (void *)(base + (s ? -d : d));
        void *p = mmap(hint,
                       65536,
                       PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                       -1,
                       0);
        if (p != MAP_FAILED && p == hint)
          g_entry_cave = (uint8_t *)p;
        else if (p != MAP_FAILED)
          munmap(p, 65536);
      }
    }
    if (!g_entry_cave || g_entry_cave == MAP_FAILED) goto fail;
  }
  uint8_t *p = g_entry_cave;
  g_entry_cave += 256;
  uint8_t *cave = p;
  *p++ = 0x60;

  for (int k = nargs - 1; k >= 0; k--) {
    *p++ = 0xff;
    *p++ = 0x74;
    *p++ = 0x24;
    *p++ = (uint8_t)(32 + 4 * nargs);
  }
  *p++ = 0xb8;
  *(uint32_t *)p = (uint32_t)(uintptr_t)logger;
  p += 4;
  *p++ = 0xff;
  *p++ = 0xd0;
  if (nargs > 0) {
    *p++ = 0x83;
    *p++ = 0xc4;
    *p++ = (uint8_t)(4 * nargs);
  }
  *p++ = 0x61;
  for (unsigned i = 0; i < replay;) {
    if (i == calloff) {
      *p++ = 0xbb;
      *(uint32_t *)p = (uint32_t)(uintptr_t)(fn + calloff + 5);
      p += 4;
      *p++ = 0x81;
      *p++ = 0xc3;
      *(uint32_t *)p = (uint32_t)imm;
      p += 4;
      i += 11;
    } else {
      *p++ = fn[i++];
    }
  }
  *p++ = 0xe9;
  *(int32_t *)p = (int32_t)((uintptr_t)(fn + replay) - (uintptr_t)(p + 4));
  p += 4;
  __builtin___clear_cache((char *)cave, (char *)p);
  {
    int64_t rel = (int64_t)(uintptr_t)cave - (int64_t)(uintptr_t)(fn + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
      fprintf(stderr, "[mission] %s: cave out of rel32 range, skipped\n", what);
      return;
    }
  }
  hook_x86((uintptr_t)fn, (uintptr_t)cave);
  fprintf(stderr,
          "[mission] entry hook %-12s so+0x%lx (replay %uB, cave %p)\n",
          what,
          (unsigned long)fn_off,
          replay,
          (void *)cave);
  return;
fail:
  fprintf(stderr, "[mission] %s: no reachable cave, hook skipped\n", what);
}
