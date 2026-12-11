#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

extern void port_ensure_engine_context(void);
extern void *text_base;

int b_pthread_attr_init(void *a) {
  (void)a;
  return 0;
}
int b_pthread_attr_destroy(void *a) {
  (void)a;
  return 0;
}
int b_pthread_attr_setstacksize(void *a, size_t s) {
  (void)a;
  (void)s;
  return 0;
}
int b_pthread_attr_setdetachstate(void *a, int s) {
  (void)a;
  (void)s;
  return 0;
}

typedef struct {
  void *(*fn)(void *);
  void *arg;
} thread_wrap_t;
static void *thread_wrap(void *p) {
  thread_wrap_t w = *(thread_wrap_t *)p;
  free(p);
  port_ensure_engine_context();
  void *r = w.fn(w.arg);

  if (text_base) {
    void (*release_seqid)(void) = (void (*)(void))(uintptr_t)((char *)text_base + 0xc817e0);
    release_seqid();
  }
  return r;
}

int b_pthread_create(pthread_t *thread,
                     const void *attr,
                     void *(*start_routine)(void *),
                     void *arg) {
  (void)attr;
  pthread_attr_t real_attr;
  pthread_attr_init(&real_attr);
  pthread_attr_setstacksize(&real_attr, 4 * 1024 * 1024);
  thread_wrap_t *w = malloc(sizeof(*w));
  if (!w) {
    int ret = pthread_create(thread, &real_attr, start_routine, arg);
    pthread_attr_destroy(&real_attr);
    return ret;
  }
  w->fn = start_routine;
  w->arg = arg;
  int ret = pthread_create(thread, &real_attr, thread_wrap, w);
  if (ret != 0) free(w);
  pthread_attr_destroy(&real_attr);
  return ret;
}

static pthread_mutex_t g_lock;
__attribute__((constructor)) static void init_glock(void) {
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&g_lock, &a);
  pthread_mutexattr_destroy(&a);
}

int b_mutexattr_init(void *a) {
  if (a) *(int *)a = 0;
  return 0;
}
int b_mutexattr_destroy(void *a) {
  (void)a;
  return 0;
}
int b_mutexattr_settype(void *a, int type) {
  if (a) *(int *)a = type;
  return 0;
}

#define IS_HEAP_PTR(v) ((uintptr_t)(v) > 0x10000u)

static pthread_mutex_t *new_recursive_mutex(void) {
  pthread_mutex_t *r = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(r, &a);
  pthread_mutexattr_destroy(&a);
  return r;
}

static pthread_mutex_t *mtx_real(void *m) {
  pthread_mutex_t **slot = (pthread_mutex_t **)m;
  if (IS_HEAP_PTR(*slot)) return *slot;
  pthread_mutex_lock(&g_lock);
  if (!IS_HEAP_PTR(*slot)) *slot = new_recursive_mutex();
  pthread_mutex_unlock(&g_lock);
  return *slot;
}
int b_mutex_init(void *m, const void *attr) {
  (void)attr;
  pthread_mutex_t **slot = (pthread_mutex_t **)m;
  pthread_mutex_t *r = new_recursive_mutex();
  pthread_mutex_lock(&g_lock);
  *slot = r;
  pthread_mutex_unlock(&g_lock);
  return 0;
}

int b_mutex_lock(void *m) {
  pthread_mutex_lock(mtx_real(m));
  return 0;
}
int b_mutex_unlock(void *m) {
  pthread_mutex_unlock(mtx_real(m));
  return 0;
}
int b_mutex_trylock(void *m) {
  return pthread_mutex_trylock(mtx_real(m));
}
int b_mutex_destroy(void *m) {
  pthread_mutex_t **slot = (pthread_mutex_t **)m;
  pthread_mutex_lock(&g_lock);
  if (*slot) {
    pthread_mutex_destroy(*slot);
    free(*slot);
    *slot = NULL;
  }
  pthread_mutex_unlock(&g_lock);
  return 0;
}

static pthread_cond_t *cnd_real(void *c) {
  pthread_cond_t **slot = (pthread_cond_t **)c;
  if (IS_HEAP_PTR(*slot)) return *slot;
  pthread_mutex_lock(&g_lock);
  if (!IS_HEAP_PTR(*slot)) {
    pthread_cond_t *r = (pthread_cond_t *)calloc(1, sizeof(pthread_cond_t));
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(r, &a);
    pthread_condattr_destroy(&a);
    *slot = r;
  }
  pthread_mutex_unlock(&g_lock);
  return *slot;
}
int b_cond_init(void *c, const void *a) {
  (void)a;
  pthread_cond_t **slot = (pthread_cond_t **)c;
  pthread_mutex_lock(&g_lock);
  *slot = NULL;
  pthread_mutex_unlock(&g_lock);
  cnd_real(c);
  return 0;
}
int b_cond_wait(void *c, void *m) {
  return pthread_cond_wait(cnd_real(c), mtx_real(m));
}
int b_cond_timedwait(void *c, void *m, const struct timespec *t) {
  return pthread_cond_timedwait(cnd_real(c), mtx_real(m), t);
}
int b_cond_signal(void *c) {
  return pthread_cond_signal(cnd_real(c));
}
int b_cond_broadcast(void *c) {
  return pthread_cond_broadcast(cnd_real(c));
}
int b_cond_destroy(void *c) {
  pthread_cond_t **slot = (pthread_cond_t **)c;
  pthread_mutex_lock(&g_lock);
  if (*slot) {
    pthread_cond_destroy(*slot);
    free(*slot);
    *slot = NULL;
  }
  pthread_mutex_unlock(&g_lock);
  return 0;
}

static pthread_rwlock_t *rw_real(void *r) {
  pthread_rwlock_t **slot = (pthread_rwlock_t **)r;
  if (IS_HEAP_PTR(*slot)) return *slot;
  pthread_mutex_lock(&g_lock);
  if (!IS_HEAP_PTR(*slot)) {
    pthread_rwlock_t *rr = (pthread_rwlock_t *)calloc(1, sizeof(pthread_rwlock_t));
    pthread_rwlock_init(rr, NULL);
    *slot = rr;
  }
  pthread_mutex_unlock(&g_lock);
  return *slot;
}
int b_rwlock_rdlock(void *r) {
  return pthread_rwlock_rdlock(rw_real(r));
}
int b_rwlock_wrlock(void *r) {
  return pthread_rwlock_wrlock(rw_real(r));
}
int b_rwlock_unlock(void *r) {
  return pthread_rwlock_unlock(rw_real(r));
}

int b_once(void *once_ctl, void (*init)(void)) {
  volatile int *st = (volatile int *)once_ctl;
  pthread_mutex_lock(&g_lock);
  if (*st == 0) {
    *st = 1;
    init();
    *st = 2;
  }
  pthread_mutex_unlock(&g_lock);
  return 0;
}

int pthread_equal_fake(pthread_t a, pthread_t b) {
  return pthread_equal(a, b);
}
int pthread_getschedparam_fake(pthread_t t, int *policy, struct sched_param *p) {
  return pthread_getschedparam(t, policy, p);
}
int pthread_setschedparam_fake(pthread_t t, int policy, const struct sched_param *p) {
  return pthread_setschedparam(t, policy, p);
}
void *pthread_getspecific_fake(pthread_key_t k) {
  return pthread_getspecific(k);
}
int pthread_setspecific_fake(pthread_key_t k, const void *v) {
  return pthread_setspecific(k, v);
}
int pthread_key_create_fake(pthread_key_t *k, void (*dtor)(void *)) {
  return pthread_key_create(k, dtor);
}
int pthread_key_delete_fake(pthread_key_t k) {
  return pthread_key_delete(k);
}
int pthread_setname_np_fake(pthread_t t, const char *name) {
  char buf[16];
  snprintf(buf, sizeof(buf), "%s", name ? name : "game");
  return pthread_setname_np(t, buf);
}
