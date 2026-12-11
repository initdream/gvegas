#ifndef PTHREAD_BRIDGE_H
#define PTHREAD_BRIDGE_H

#include <pthread.h>
#include <stddef.h>
#include <time.h>

int b_pthread_attr_init(void *a);
int b_pthread_attr_destroy(void *a);
int b_pthread_attr_setstacksize(void *a, size_t s);
int b_pthread_attr_setdetachstate(void *a, int s);

int b_pthread_create(pthread_t *thread,
                     const void *attr,
                     void *(*start_routine)(void *),
                     void *arg);

int b_mutexattr_init(void *a);
int b_mutexattr_destroy(void *a);
int b_mutexattr_settype(void *a, int type);

int b_mutex_init(void *m, const void *attr);
int b_mutex_lock(void *m);
int b_mutex_unlock(void *m);
int b_mutex_trylock(void *m);
int b_mutex_destroy(void *m);

int b_cond_init(void *c, const void *attr);
int b_cond_wait(void *c, void *m);
int b_cond_timedwait(void *c, void *m, const struct timespec *t);
int b_cond_signal(void *c);
int b_cond_broadcast(void *c);
int b_cond_destroy(void *c);

int b_rwlock_rdlock(void *r);
int b_rwlock_wrlock(void *r);
int b_rwlock_unlock(void *r);

int b_once(void *once_ctl, void (*init)(void));

int pthread_equal_fake(pthread_t a, pthread_t b);
int pthread_getschedparam_fake(pthread_t t, int *policy, struct sched_param *p);
int pthread_setschedparam_fake(pthread_t t, int policy, const struct sched_param *p);
void *pthread_getspecific_fake(pthread_key_t k);
int pthread_setspecific_fake(pthread_key_t k, const void *v);
int pthread_key_create_fake(pthread_key_t *k, void (*dtor)(void *));
int pthread_key_delete_fake(pthread_key_t k);
int pthread_setname_np_fake(pthread_t t, const char *name);

#endif
