#include <Block.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <os/log.h>
#include "os_log_s.h"

char *os_log_decode_buffer(const char *formatString, uint8_t *buffer, uint32_t bufferSize);

// SPI entry points that tools and logging clients link against.
// QUIRK: the hook functions and the message are declared as in WebKit's
// Source/WTF/wtf/spi/cocoa/OSLogSPI.h; the other prototypes are inferred from the
// symbol names and caller use (evidence tier: inference).
// Test: tests/os-log-spi.c (guest), tests/host/run-levels.sh.

struct os_log_message_s {
	uint64_t trace_id;
	char padding[80]; // unnamed in the public declaration, always zero here
	const char *format;
	const uint8_t *buffer;
	size_t buffer_sz;
	const uint8_t *privdata;
	size_t privdata_sz;
	const char *subsystem;
	const char *category;
};

typedef void (^os_log_hook_s)(os_log_type_t type, struct os_log_message_s *message);

static _Atomic uintptr_t current_hook;
static _Atomic os_log_type_t current_hook_level;

// The values of os_log_type_t are not in the order of severity: default (0) is above info (1) and debug (2).
static int
severity(os_log_type_t type)
{
	switch (type) {
		case OS_LOG_TYPE_DEBUG: return 0;
		case OS_LOG_TYPE_INFO: return 1;
		case OS_LOG_TYPE_DEFAULT: return 2;
		case OS_LOG_TYPE_ERROR: return 3;
		default: return 4;
	}
}

// Whether a hook is installed that wants messages of this type.
__XNU_PRIVATE_EXTERN
bool
_os_log_hook_wants(os_log_type_t type)
{
	return atomic_load_explicit(&current_hook, memory_order_acquire) != 0 &&
		severity(type) >= severity(atomic_load_explicit(&current_hook_level, memory_order_relaxed));
}

// Passes a message to the installed hook, if it wants this type.
__XNU_PRIVATE_EXTERN
void
_os_log_call_hook(os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size)
{
	os_log_hook_s hook = (os_log_hook_s)atomic_load_explicit(&current_hook, memory_order_acquire);
	if (hook == NULL || !_os_log_hook_wants(type))
		return;

	struct os_log_message_s message = {
		.format = format,
		.buffer = buf,
		.buffer_sz = size,
		.subsystem = log->subsystem,
		.category = log->category,
	};
	hook(type, &message);
}

// Installs a hook for messages of at least the given level and returns the previous hook.
OS_EXPORT
os_log_hook_s
os_log_set_hook(os_log_type_t level, os_log_hook_s hook)
{
	atomic_store_explicit(&current_hook_level, level, memory_order_relaxed);
	// The caller owns the returned block, so it is handed over without copying;
	// the newly installed hook is copied so it outlives the caller's stack frame.
	uintptr_t next = hook != NULL ? (uintptr_t)Block_copy(hook) : 0;
	return (os_log_hook_s)atomic_exchange_explicit(&current_hook, next, memory_order_acq_rel);
}

OS_EXPORT
char *
os_log_copy_message_string(struct os_log_message_s *message)
{
	if (message == NULL || message->format == NULL)
		return NULL;
	return os_log_decode_buffer(message->format, (uint8_t *)message->buffer, (uint32_t)message->buffer_sz);
}

OS_EXPORT
int
os_log_compare_enablement(void *a, void *b)
{
	(void)a;
	(void)b;
	return 0;
}

// Nothing is composed because Darling has no log backend (see os_log_compose.c), but callers expect a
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
