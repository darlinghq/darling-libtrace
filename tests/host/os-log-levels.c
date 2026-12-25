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

static long asl_logs, asl_news, asl_releases, hex_calls, decode_calls;
static int last_level, asl_new_fail, hex_return_null;
static int saw_os_log_key, saw_hex_key;
static char last_os_log_val[32], last_subsystem[64], last_category[64], last_hex_val[64];
static uint32_t last_hex_len;

asl_object_t asl_open(const char *i, const char *f, unsigned o) { return (void *)1; }
aslmsg asl_new(unsigned t) { asl_news++; return asl_new_fail ? NULL : (void *)1; }
int asl_set(aslmsg m, const char *k, const char *v)
{
	if (k && v) {
		if (!strcmp(k, "os_log(3)")) { saw_os_log_key++; snprintf(last_os_log_val, sizeof last_os_log_val, "%s", v); }
		else if (!strcmp(k, "Subsystem")) snprintf(last_subsystem, sizeof last_subsystem, "%s", v);
		else if (!strcmp(k, "Category")) snprintf(last_category, sizeof last_category, "%s", v);
		else if (!strcmp(k, "HexBuffer")) { saw_hex_key++; snprintf(last_hex_val, sizeof last_hex_val, "%s", v); }
	}
	errno = EBADF;
	return 0;
}
int asl_log(asl_object_t c, aslmsg m, int level, const char *f, ...) { asl_logs++; last_level = level; return 0; }
void asl_release(asl_object_t o) { if (o) asl_releases++; }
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
const char *os_log_buffer_to_hex_string(const uint8_t *b, uint32_t n)
{
	hex_calls++;
	last_hex_len = n;
	return hex_return_null ? NULL : strdup("DEADBEEF");
}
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

	// legacy _os_trace_with_buffer: raw buffer hex-logged only (capped), never decoded, payload ignored, errno preserved
	static int payload_called = 0;
	void (^payload)(xpc_object_t) = ^(xpc_object_t x) { (void)x; payload_called++; };
	long trace_asl_before = asl_logs;
	long trace_news_before = asl_news;
	long trace_rel_before = asl_releases;
	long trace_hex_before = hex_calls;
	long trace_dec_before = decode_calls;
	uint8_t trace_buf[4] = {0xde, 0xad, 0xbe, 0xef};

	errno = EACCES;
	_os_trace_with_buffer(NULL, NULL, OS_TRACE_TYPE_RELEASE, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES);
	assert(asl_logs == trace_asl_before && hex_calls == trace_hex_before && decode_calls == trace_dec_before);

	// debug hook installed without OS_ACTIVITY_MODE=debug must not emit legacy debug traces to ASL
	assert(os_log_set_hook(OS_LOG_TYPE_DEBUG, hook) == NULL);
	errno = EACCES;
	_os_trace_with_buffer(NULL, "dbg", OS_TRACE_TYPE_DEBUG, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES);
	assert(asl_logs == trace_asl_before + (want_debug ? 1 : 0));
	assert(hex_calls == trace_hex_before + (want_debug ? 1 : 0));
	if (want_debug) assert(last_level == ASL_LEVEL_DEBUG && last_hex_len == 4);
	assert(os_log_set_hook(0, NULL) == hook);

	long t0 = asl_logs;
	int os_key0 = saw_os_log_key, hex_key0 = saw_hex_key;
	errno = EACCES;
	_os_trace_with_buffer(NULL, "rel", OS_TRACE_TYPE_RELEASE, NULL, 128, payload);
	assert(errno == EACCES && asl_logs == t0 + 1 && last_level == ASL_LEVEL_INFO && last_hex_len == 0);
	assert(saw_os_log_key == os_key0 + 1 && !strcmp(last_os_log_val, "TRUE"));
	assert(!strcmp(last_subsystem, "(default)") && !strcmp(last_category, "(default)"));
	assert(saw_hex_key == hex_key0 + 1 && !strcmp(last_hex_val, "DEADBEEF"));

	errno = EACCES;
	_os_trace_with_buffer(NULL, "zero", 0x00, trace_buf, 0, payload);
	assert(errno == EACCES && asl_logs == t0 + 2 && last_level == ASL_LEVEL_INFO && last_hex_len == 0);

	errno = EACCES;
	_os_trace_with_buffer(NULL, "info", OS_TRACE_TYPE_INFO, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES && asl_logs == t0 + 3 && last_level == ASL_LEVEL_INFO && last_hex_len == 4);

	errno = EACCES;
	_os_trace_with_buffer(NULL, "mix", OS_TRACE_TYPE_RELEASE | OS_TRACE_TYPE_DEBUG, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES && asl_logs == t0 + 3 + (want_debug ? 1 : 0));
	long t1 = asl_logs;

	errno = EACCES;
	_os_trace_with_buffer(NULL, "err", OS_TRACE_TYPE_ERROR, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES && asl_logs == t1 + 1 && last_level == ASL_LEVEL_ERR && last_hex_len == 4);

	errno = EACCES;
	_os_trace_with_buffer(NULL, "errdbg", 0x42, trace_buf, sizeof trace_buf, payload);
	assert(errno == EACCES && asl_logs == t1 + 2 && last_level == ASL_LEVEL_ERR && last_hex_len == 4);

	static uint8_t big_buf[4097];
	errno = EACCES;
	_os_trace_with_buffer(NULL, "flt4096", OS_TRACE_TYPE_FAULT, big_buf, 4096, payload);
	assert(errno == EACCES && asl_logs == t1 + 3 && last_level == ASL_LEVEL_ALERT && last_hex_len == 4096);

	errno = EACCES;
	_os_trace_with_buffer(NULL, "flt4097", 0x82, big_buf, sizeof big_buf, payload);
	assert(errno == EACCES && asl_logs == t1 + 4 && last_level == ASL_LEVEL_ALERT && last_hex_len == 4096);

	errno = EACCES;
	_os_trace_with_buffer(NULL, "fltmax", OS_TRACE_TYPE_FAULT, big_buf, SIZE_MAX, payload);
	assert(errno == EACCES && asl_logs == t1 + 5 && last_level == ASL_LEVEL_ALERT && last_hex_len == 4096);

	// hex formatter returning NULL still logs without calling asl_set("HexBuffer", ...)
	int hex_key1 = saw_hex_key;
	hex_return_null = 1;
	errno = EACCES;
	_os_trace_with_buffer(NULL, "hexnull", OS_TRACE_TYPE_RELEASE, trace_buf, sizeof trace_buf, payload);
	hex_return_null = 0;
	assert(errno == EACCES && asl_logs == t1 + 6 && saw_hex_key == hex_key1);

	// asl_new returning NULL skips hex formatting, asl_log and asl_release, and preserves errno
	long hex_before_oom = hex_calls;
	long rel_before_oom = asl_releases;
	asl_new_fail = 1;
	errno = EACCES;
	_os_trace_with_buffer(NULL, "oom", OS_TRACE_TYPE_RELEASE, trace_buf, sizeof trace_buf, payload);
	asl_new_fail = 0;
	assert(errno == EACCES && asl_logs == t1 + 6 && hex_calls == hex_before_oom && asl_releases == rel_before_oom);

	assert((asl_releases - trace_rel_before) == (asl_news - trace_news_before - 1));
	assert(decode_calls == trace_dec_before);
	assert(payload_called == 0);
	printf("PASS mode=%s dt=%s\n", *mode ? mode : "(unset)", *dt ? dt : "(unset)");
	return 0;
}
