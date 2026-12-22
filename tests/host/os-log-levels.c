// os_log type enablement: debug is off by default and turned on by OS_ACTIVITY_MODE=debug, the other types are always on
// (as observed on macOS 26.7.3), and a debug message that is off costs no hex formatting, no decoding and no ASL message. Run by run-levels.sh against the real os_log.c.
// argv[1] is OS_ACTIVITY_MODE and argv[2] OS_ACTIVITY_DT_MODE ("" = unset); run once per combination, the environment is read once.
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <os/log.h>
#include <xpc/xpc.h>
#include <asl.h>
#include "os_log_s.h"

// as declared in WebKit's OSLogSPI.h
struct os_log_message_s {
	uint64_t trace_id;
	char padding[80];
	const char *format;
	const uint8_t *buffer;
	size_t buffer_sz;
	const uint8_t *privdata;
	size_t privdata_sz;
	const char *subsystem;
	const char *category;
};
typedef void (^hook_t)(os_log_type_t type, struct os_log_message_s *message);
hook_t os_log_set_hook(os_log_type_t level, hook_t hook);
char *os_log_copy_message_string(struct os_log_message_s *message);
void *_Block_copy(const void *block) { return (void *)block; }

static long asl_logs, asl_news, hex_calls, decode_calls;
static int last_level;

asl_object_t asl_open(const char *i, const char *f, unsigned o) { return (void *)1; }
aslmsg asl_new(unsigned t) { asl_news++; return (void *)1; }
int asl_set(aslmsg m, const char *k, const char *v) { errno = EBADF; return 0; }
int asl_log(asl_object_t c, aslmsg m, int level, const char *f, ...) { asl_logs++; last_level = level; return 0; }
void asl_release(asl_object_t o) {}
void *_NSConcreteGlobalBlock[32];
void dispatch_once(dispatch_once_t *t, void (^b)(void)) { if (!*t) { *t = 1; b(); } }
const char *getprogname(void) { return "ostest"; }
uint64_t __thread_selfid(void) { return 1; }
os_log_t os_log_create(const char *subsystem, const char *category)
{
	static struct os_log_s log = { .magic = OS_LOG_MAGIC };
	log.subsystem = subsystem;
	log.category = category;
	return &log;
}
const struct { int unused; } OS_os_log_class;
void *_os_object_alloc(const void *cls, size_t size) { return calloc(1, size); }
void _libtrace_assert_fail(const char *message, ...) { fprintf(stderr, "%s\n", message); abort(); }
const char *os_log_buffer_to_hex_string(const uint8_t *b, uint32_t n) { hex_calls++; return strdup(""); }
char *os_log_decode_buffer(const char *f, uint8_t *b, uint32_t n) { decode_calls++; return strdup(f); }

static void emit(os_log_t log, os_log_type_t type)
{
	uint8_t buf[4] = {1, 2, 3, 4};
	errno = EACCES;
	_os_log_impl(NULL, log, type, "x", buf, sizeof buf);
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "";
	int want_debug = !strcmp(mode, "debug");
	const char *dt = argc > 2 ? argv[2] : "";
	if (*mode) setenv("OS_ACTIVITY_MODE", mode, 1); else unsetenv("OS_ACTIVITY_MODE");
	if (*dt) setenv("OS_ACTIVITY_DT_MODE", dt, 1); else unsetenv("OS_ACTIVITY_DT_MODE");

	os_log_t log = os_log_create("com.example.levels", "t");
	assert(os_log_type_enabled(log, OS_LOG_TYPE_DEFAULT));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_ERROR));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_FAULT));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_INFO));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_DEBUG) == want_debug);
	assert(os_log_is_debug_enabled(log) == want_debug);
	assert(!os_log_type_enabled(NULL, OS_LOG_TYPE_ERROR));

	// a disabled type reaches _os_log_impl directly too (callers compiled against another header): nothing is built or sent
	for (int i = 0; i < 100000; i++) emit(log, OS_LOG_TYPE_DEBUG);
	assert(asl_logs == (want_debug ? 100000 : 0));
	assert(hex_calls == asl_logs && decode_calls == asl_logs);
	assert(asl_news == asl_logs);

	long before = asl_logs;
	for (int i = 0; i < 1000; i++) emit(log, OS_LOG_TYPE_INFO);
	assert(asl_logs - before == 1000);

	before = asl_logs;
	emit(log, OS_LOG_TYPE_ERROR);
	assert(asl_logs == before + 1 && last_level == ASL_LEVEL_ERR);
	emit(log, OS_LOG_TYPE_DEFAULT);
	emit(log, OS_LOG_TYPE_FAULT);
	assert(asl_logs == before + 3 && last_level == ASL_LEVEL_ALERT);

	// the hook sees messages of its level and above, and none after it is removed
	static int seen;
	static os_log_type_t seen_type;
	hook_t hook = ^(os_log_type_t type, struct os_log_message_s *message) {
		char *text = os_log_copy_message_string(message);
		assert(!strcmp(text, "x"));
		assert(errno == EACCES);
		assert(message->buffer_sz == 4 && !memcmp(message->buffer, "\1\2\3\4", 4));
		assert(!strcmp(message->subsystem, "com.example.levels") && !strcmp(message->category, "t"));
		free(text);
		seen++;
		seen_type = type;
	};
	assert(os_log_set_hook(OS_LOG_TYPE_DEFAULT, hook) == NULL);
	emit(log, OS_LOG_TYPE_INFO);
	emit(log, OS_LOG_TYPE_DEBUG);
	assert(seen == 0);
	emit(log, OS_LOG_TYPE_DEFAULT);
	assert(seen == 1 && seen_type == OS_LOG_TYPE_DEFAULT);
	emit(log, OS_LOG_TYPE_ERROR);
	assert(seen == 2 && seen_type == OS_LOG_TYPE_ERROR);
	assert(os_log_set_hook(OS_LOG_TYPE_DEBUG, hook) == hook);
	emit(log, OS_LOG_TYPE_INFO);
	assert(seen == 3);
	emit(log, OS_LOG_TYPE_DEBUG);
	assert(seen == 4 && seen_type == OS_LOG_TYPE_DEBUG);
	assert(os_log_type_enabled(log, OS_LOG_TYPE_DEBUG));
	assert(os_log_set_hook(0, NULL) == hook);
	assert(os_log_type_enabled(log, OS_LOG_TYPE_DEBUG) == want_debug);
	emit(log, OS_LOG_TYPE_FAULT);
	assert(seen == 4);
	assert(os_log_copy_message_string(NULL) == NULL);
	printf("PASS mode=%s dt=%s\n", *mode ? mode : "(unset)", *dt ? dt : "(unset)");
	return 0;
}
