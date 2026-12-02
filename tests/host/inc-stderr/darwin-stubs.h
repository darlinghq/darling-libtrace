#pragma once
// Darwin functions that the host (Linux) libc lacks; os-log-stderr.c defines them.
#include <stdint.h>
const char *getprogname(void);
