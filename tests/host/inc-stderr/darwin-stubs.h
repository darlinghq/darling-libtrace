#pragma once
// Darwin functions that the host (Linux) libc lacks or declares differently; os-log-stderr.c defines them.
#include <pthread.h>
#include <stdint.h>
int pthread_threadid_np(pthread_t thread, uint64_t *thread_id);
const char *getprogname(void);
