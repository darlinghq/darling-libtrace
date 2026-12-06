// os_log type enablement: debug and info are off by default and turned on by OS_ACTIVITY_MODE, and a type that is
// off costs no hex formatting, no decoding and no ASL message. Run by run-levels.sh against the real os_log.c.
// argv[1] is OS_ACTIVITY_MODE and argv[2] OS_ACTIVITY_DT_MODE ("" = unset); run once per combination, the environment is read once.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <os/log.h>
#include <xpc/xpc.h>
#include <asl.h>
#include "os_log_s.h"

static long asl_logs, asl_news, hex_calls, decode_calls;
static int last_level;

asl_object_t asl_open(const char *i, const char *f, unsigned o) { return (void *)1; }
aslmsg asl_new(unsigned t) { asl_news++; return (void *)1; }
int asl_set(aslmsg m, const char *k, const char *v) { return 0; }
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
char *os_log_decode_buffer(const char *f, uint8_t *b, uint32_t n) { decode_calls++; return strdup(""); }

static void emit(os_log_t log, os_log_type_t type)
{
	uint8_t buf[4] = {0};
	_os_log_impl(NULL, log, type, "x", buf, sizeof buf);
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "";
	int want_info = !strcmp(mode, "info") || !strcmp(mode, "debug");
	int want_debug = !strcmp(mode, "debug");
	const char *dt = argc > 2 ? argv[2] : "";
	if (*mode) setenv("OS_ACTIVITY_MODE", mode, 1); else unsetenv("OS_ACTIVITY_MODE");
	if (*dt) setenv("OS_ACTIVITY_DT_MODE", dt, 1); else unsetenv("OS_ACTIVITY_DT_MODE");
	want_info |= *dt != 0;

	os_log_t log = os_log_create("com.example.levels", "t");
	assert(os_log_type_enabled(log, OS_LOG_TYPE_DEFAULT));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_ERROR));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_FAULT));
	assert(os_log_type_enabled(log, OS_LOG_TYPE_INFO) == want_info);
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
	assert(asl_logs - before == (want_info ? 1000 : 0));

	before = asl_logs;
	emit(log, OS_LOG_TYPE_ERROR);
	assert(asl_logs == before + 1 && last_level == ASL_LEVEL_ERR);
	emit(log, OS_LOG_TYPE_DEFAULT);
	emit(log, OS_LOG_TYPE_FAULT);
	assert(asl_logs == before + 3 && last_level == ASL_LEVEL_ALERT);
	printf("PASS mode=%s dt=%s\n", *mode ? mode : "(unset)", *dt ? dt : "(unset)");
	return 0;
}
