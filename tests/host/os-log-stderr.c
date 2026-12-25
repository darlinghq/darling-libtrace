#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <os/log.h>
#include <xpc/xpc.h>
#include <asl.h>
#include "os_log_s.h"

// QUIRK test: OS_ACTIVITY_DT_MODE (any value) echoes os_log messages to stderr in the format macOS prints (see the QUIRK
// comment in os_log.c). _os_log_impl in the real os_log.c, run in a child process per case (the switch is read once per
// process) with stdout and stderr redirected to files that the parent reads to EOF.

void *_NSConcreteGlobalBlock[32];
void dispatch_once(dispatch_once_t *token, void (^block)(void))
{
	if (!*token) {
		*token = 1;
		block();
	}
}
const struct { int unused; } OS_os_log_class;
void *_os_object_alloc(const void *cls, size_t size) { return calloc(1, size); }

aslmsg asl_new(unsigned type) { return malloc(1); }
int asl_set(aslmsg msg, const char *key, const char *value) { return 0; }
asl_object_t asl_open(const char *ident, const char *facility, unsigned opts) { return (asl_object_t)&OS_os_log_class; }
void asl_release(aslmsg msg) { free(msg); }
int asl_log(asl_object_t client, aslmsg msg, int level, const char *format, ...)
{
	// one printf per message: racing threads must not interleave the pieces of a line
	char text[512];
	va_list ap;
	va_start(ap, format);
	vsnprintf(text, sizeof(text), format, ap);
	va_end(ap);
	printf("asl:%d:%s\n", level, text);
	return 0;
}

const char *getprogname(void) { return "ostest"; }
uint64_t __thread_selfid(void) { return (uint64_t)(uintptr_t)pthread_self() & 0xffff; }

static uint8_t buf[32];
static uint32_t size;
// os_log.c's legacy _os_log_create forwards here; the test never calls it.
os_log_t os_log_create(const char *subsystem, const char *category) { return NULL; }

static struct os_log_s app = { .magic = OS_LOG_MAGIC, .subsystem = "com.example.app", .category = "ui" };
static struct os_log_s nameless = { .magic = OS_LOG_MAGIC, .subsystem = "", .category = "" };
static struct os_log_s deflog = { .magic = OS_LOG_DEFAULT_MAGIC, .subsystem = "", .category = "" };

// one %{public}s argument, the layout unpack_buffer.m decodes
static void build(const char *text)
{
	uint64_t pointer = (uint64_t)(uintptr_t)text;
	size = 0;
	buf[size++] = 0;
	buf[size++] = 1;
	buf[size++] = 2 << 4 | 2;
	buf[size++] = sizeof pointer;
	memcpy(&buf[size], &pointer, sizeof pointer);
	size += sizeof pointer;
}

static void *logger(void *arg)
{
	_os_log_impl(NULL, &app, OS_LOG_TYPE_DEFAULT, "user=%{public}s", buf, size);
	return NULL;
}

enum { ONCE, RACE, TYPED, NAMELESS, DISABLED, FORMAT_CHARS, DEBUG_TYPE, DEFAULT_LOG, DEBUG_OFF, INFO_TYPE, TRACE_REL, TRACE_DBG, TRACE_FMT, TRACE_INFO, TRACE_ERR, TRACE_FLT };

static void child(int what, const char *env, FILE *out, FILE *err)
{
	if (env)
		setenv("OS_ACTIVITY_DT_MODE", env, 1);
	else
		unsetenv("OS_ACTIVITY_DT_MODE");
	dup2(fileno(out), 1);
	dup2(fileno(err), 2);
	build("alice");
	switch (what) {
	case ONCE:
		logger(NULL);
		logger(NULL);
		break;
	case RACE: {
		pthread_t threads[8];
		for (int i = 0; i < 8; i++)
			pthread_create(&threads[i], NULL, logger, NULL);
		for (int i = 0; i < 8; i++)
			pthread_join(threads[i], NULL);
		break;
	}
	case TYPED:
		_os_log_impl(NULL, &app, OS_LOG_TYPE_ERROR, "user=%{public}s", buf, size);
		break;
	case NAMELESS:
		_os_log_impl(NULL, &nameless, OS_LOG_TYPE_DEFAULT, "user=%{public}s", buf, size);
		break;
	case FORMAT_CHARS:
		// printf directives inside an argument must come out literally, never be interpreted
		build("%s%n%x");
		logger(NULL);
		break;
	case DEBUG_OFF:
		_os_log_impl(NULL, &app, OS_LOG_TYPE_DEBUG, "user=%{public}s", buf, size);
		break;
	case INFO_TYPE:
		_os_log_impl(NULL, &app, OS_LOG_TYPE_INFO, "user=%{public}s", buf, size);
		break;
	case DEBUG_TYPE:
		setenv("OS_ACTIVITY_MODE", "debug", 1); // debug reaches ASL only when asked for
		_os_log_impl(NULL, &app, OS_LOG_TYPE_DEBUG, "user=%{public}s", buf, size);
		break;
	case DEFAULT_LOG:
		_os_log_impl(NULL, &deflog, OS_LOG_TYPE_DEFAULT, "user=%{public}s", buf, size);
		break;
	case DISABLED: {
		struct os_log_s disabled = { .magic = OS_LOG_DISABLED_MAGIC };
		_os_log_impl(NULL, &disabled, OS_LOG_TYPE_DEFAULT, "user=%{public}s", buf, size);
		break;
	}
	case TRACE_REL:
		_os_trace_with_buffer(NULL, "trace-msg", OS_TRACE_TYPE_RELEASE, NULL, 0, NULL);
		break;
	case TRACE_DBG:
		setenv("OS_ACTIVITY_MODE", "debug", 1);
		_os_trace_with_buffer(NULL, "trace-dbg", OS_TRACE_TYPE_DEBUG, NULL, 0, NULL);
		break;
	case TRACE_FMT: {
		uint8_t raw[4] = {1, 2, 3, 4};
		_os_trace_with_buffer(NULL, "fmt=%s%n%x %m", OS_TRACE_TYPE_RELEASE, raw, sizeof raw, NULL);
		break;
	}
	case TRACE_INFO:
		_os_trace_with_buffer(NULL, "trace-info", OS_TRACE_TYPE_INFO, NULL, 0, NULL);
		break;
	case TRACE_ERR:
		_os_trace_with_buffer(NULL, "trace-err", OS_TRACE_TYPE_ERROR, NULL, 0, NULL);
		break;
	case TRACE_FLT:
		_os_trace_with_buffer(NULL, "trace-flt", OS_TRACE_TYPE_FAULT, NULL, 0, NULL);
		break;
	}
	fflush(stdout);
	_exit(0);
}

static char *slurp(FILE *file)
{
	static char data[4096];
	rewind(file);
	size_t n = fread(data, 1, sizeof data - 1, file);
	data[n] = 0;
	return data;
}

static int failures;

// Does every line of got read "YYYY-MM-DD HH:MM:SS.uuuuuu+ZZZZ ostest[pid:thread] " followed by the tail, and are
// there exactly count of them? (An empty want means no output at all.)
static int stderr_matches(const char *got, int count, const char *tail)
{
	if (count == 0)
		return *got == 0;
	for (int i = 0; i < count; i++) {
		int n = 0;
		unsigned y, mo, d, h, mi, sec, us, pid;
		char sign;
		unsigned zone;
		unsigned long long tid;
		if (sscanf(got, "%4u-%2u-%2u %2u:%2u:%2u.%6u%c%4u ostest[%u:%llu] %n", &y, &mo, &d, &h, &mi, &sec, &us, &sign, &zone, &pid, &tid, &n) != 11
		 || n == 0 || (sign != '+' && sign != '-') || got[4] != '-' || got[10] != ' ' || got[19] != '.' || got[26] != sign)
			return 0;
		got += n;
		size_t len = strlen(tail);
		if (strncmp(got, tail, len) != 0)
			return 0;
		got += len;
	}
	return *got == 0;
}

static void run(const char *name, int what, const char *env, int want_lines, const char *want_tail, const char *want_stdout)
{
	FILE *out = tmpfile(), *err = tmpfile();
	pid_t pid = fork();
	if (pid == 0)
		child(what, env, out, err);
	int status;
	waitpid(pid, &status, 0);
	char got_out[4096], got_err[4096];
	snprintf(got_out, sizeof got_out, "%s", slurp(out));
	snprintf(got_err, sizeof got_err, "%s", slurp(err));
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || !stderr_matches(got_err, want_lines, want_tail) || strcmp(got_out, want_stdout) != 0) {
		fprintf(stderr, "FAIL %s: status %d\n  stderr got [%s] want %d line(s) ending [%s]\n  stdout got [%s] want [%s]\n",
			name, status, got_err, want_lines, want_tail, got_out, want_stdout);
		failures++;
	}
	fclose(out);
	fclose(err);
}

#define TAIL "[ui] user=alice\n"
#define ASL "asl:6:user=alice\n"
bool _os_log_hook_wants(os_log_type_t type) { return false; }
void _os_log_call_hook(os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size) {}

int main(void)
{
	run("unset", ONCE, NULL, 0, "", ASL ASL);
	// macOS enables the echo for any value of the variable, an empty one and "0" included
	run("empty value", ONCE, "", 2, TAIL, ASL ASL);
	run("zero", ONCE, "0", 2, TAIL, ASL ASL);
	run("yes", ONCE, "YES", 2, TAIL, ASL ASL);
	run("one", ONCE, "1", 2, TAIL, ASL ASL);
	run("error type", TYPED, "YES", 1, "[ui] user=alice\n", "asl:3:user=alice\n");
	run("debug type is not echoed", DEBUG_TYPE, "YES", 0, "", "asl:7:user=alice\n");
	run("debug is dropped by default", DEBUG_OFF, "YES", 0, "", "");
	run("info is echoed in this mode", INFO_TYPE, "YES", 1, "[ui] user=alice\n", "asl:6:user=alice\n");
	run("info is not echoed without it", INFO_TYPE, NULL, 0, "", ASL);
	run("empty category keeps its brackets", NAMELESS, "YES", 1, "[] user=alice\n", ASL);
	run("default log has no brackets", DEFAULT_LOG, "YES", 1, "user=alice\n", ASL);
	run("format characters in argument", FORMAT_CHARS, "YES", 1, "[ui] user=%s%n%x\n", "asl:6:user=%s%n%x\n");
	run("disabled log", DISABLED, "YES", 0, "", "");
	run("trace release echoed", TRACE_REL, "YES", 1, "trace-msg\n", "asl:6:trace-msg\n");
	run("trace debug not echoed", TRACE_DBG, "YES", 0, "", "asl:7:trace-dbg\n");
	run("trace format chars literal", TRACE_FMT, "YES", 1, "fmt=%s%n%x %m\n", "asl:6:fmt=%s%n%x %m\n");
	run("trace info echoed", TRACE_INFO, "YES", 1, "trace-info\n", "asl:6:trace-info\n");
	run("trace error echoed", TRACE_ERR, "YES", 1, "trace-err\n", "asl:3:trace-err\n");
	run("trace fault echoed", TRACE_FLT, "YES", 1, "trace-flt\n", "asl:1:trace-flt\n");
	run("threads set", RACE, "YES", 8, TAIL, ASL ASL ASL ASL ASL ASL ASL ASL);
	run("threads unset", RACE, NULL, 0, "", ASL ASL ASL ASL ASL ASL ASL ASL);
	if (failures)
		return 1;
	puts("os-log-stderr: ok");
	return 0;
}
