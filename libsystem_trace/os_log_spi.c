#include <Block.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <os/log.h>

// SPI entry points that tools and logging clients link against. Darling has no log
// backend (see os_log_compose.c), so no message is ever delivered to a hook or
// composed: the functions answer "no message" and never leave stray register contents.
// QUIRK: prototypes are inferred from the symbol names and caller use, not from a
// public header (evidence tier: inference).
// Test: tests/os-log-spi.c (guest).

typedef void (^os_log_hook_s)(os_log_type_t type, void *message);

static _Atomic uintptr_t current_hook;

// Installs a hook for messages of at least the given level and returns the previous
// hook. The hook is stored atomically and never invoked because there is no log backend.
OS_EXPORT
os_log_hook_s
os_log_set_hook(os_log_type_t level, os_log_hook_s hook)
{
	(void)level;
	// The caller owns the returned block, so it is handed over without copying;
	// the newly installed hook is copied so it outlives the caller's stack frame.
	uintptr_t next = hook != NULL ? (uintptr_t)Block_copy(hook) : 0;
	return (os_log_hook_s)atomic_exchange_explicit(&current_hook, next, memory_order_acq_rel);
}

OS_EXPORT
char *
os_log_copy_message_string(void *message)
{
	(void)message;
	return NULL;
}

OS_EXPORT
int
os_log_compare_enablement(void *a, void *b)
{
	(void)a;
	(void)b;
	return 0;
}

// Nothing is composed because Darling has no log backend, but callers expect a
// non-NULL heap-allocated C string they can pass to string routines or free()
// instead of crashing on NULL.
// QUIRK: prototype is inferred (evidence tier: inference); void leaves caller-supplied
// arguments untouched on the register/caller-cleaned ABIs.
OS_EXPORT
char *
_os_log_send_and_compose_impl(void)
{
	return calloc(1, 1);
}
