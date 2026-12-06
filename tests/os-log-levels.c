// os_log type enablement, observed from a guest process: debug and info are off unless OS_ACTIVITY_MODE asks for them,
// default, error and fault are always on, and a debug call that is off is cheap (100000 of them finish in well under a
// second; formatting and sending each one used to take far longer). A second pass with OS_ACTIVITY_DT_MODE set checks
// that os_log_error still reaches the log, through the stderr echo, while os_log_debug does not.
//   clang -o /tmp/os-log-levels tests/os-log-levels.c   (run inside Darwin; any arch)
//   /tmp/os-log-levels                 (OS_ACTIVITY_MODE and OS_ACTIVITY_DT_MODE unset)
//   OS_ACTIVITY_DT_MODE=1 /tmp/os-log-levels dt   (the argument also checks the stderr echo)
// Exits non-zero on failure.
#include <fcntl.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fail;

static void check(bool ok, const char* what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	fail |= !ok;
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int count_lines_with(const char* path, const char* needle)
{
	char text[65536];
	FILE* f = fopen(path, "r");
	size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
	if (f) fclose(f);
	text[n] = 0;
	int found = 0;
	for (char* p = text; (p = strstr(p, needle)); p += strlen(needle)) found++;
	return found;
}

int main(int argc, char** argv)
{
	bool dt = getenv("OS_ACTIVITY_DT_MODE") != NULL;
	bool check_echo = dt && argc > 1 && strcmp(argv[1], "dt") == 0;
	os_log_t log = os_log_create("com.example.levels", "t");

	check(os_log_type_enabled(log, OS_LOG_TYPE_DEFAULT), "default is enabled");
	check(os_log_type_enabled(log, OS_LOG_TYPE_ERROR), "error is enabled");
	check(os_log_type_enabled(log, OS_LOG_TYPE_FAULT), "fault is enabled");
	check(os_log_type_enabled(log, OS_LOG_TYPE_DEBUG) == (getenv("OS_ACTIVITY_MODE") && !strcmp(getenv("OS_ACTIVITY_MODE"), "debug")),
		"debug follows OS_ACTIVITY_MODE=debug");
	check(os_log_type_enabled(log, OS_LOG_TYPE_INFO) == (dt || (getenv("OS_ACTIVITY_MODE") && (!strcmp(getenv("OS_ACTIVITY_MODE"), "debug") || !strcmp(getenv("OS_ACTIVITY_MODE"), "info")))),
		"info follows OS_ACTIVITY_MODE and the DT mode");
	check(!os_log_type_enabled(NULL, OS_LOG_TYPE_ERROR), "a NULL log is disabled");

	if (getenv("OS_ACTIVITY_MODE") == NULL) {
		double start = now();
		for (int i = 0; i < 100000; i++) os_log_debug(log, "debug message %d", i);
		double elapsed = now() - start;
		printf("100000 os_log_debug calls: %.3f s\n", elapsed);
		check(elapsed < 1.0, "100000 disabled debug calls take under a second");
	}

	if (check_echo) {
		char path[] = "/tmp/os-log-levels.XXXXXX";
		int fd = mkstemp(path);
		fflush(stderr);
		dup2(fd, 2);
		os_log_error(log, "error-marker");
		os_log_debug(log, "debug-marker");
		close(fd);
		check(count_lines_with(path, "error-marker") == 1, "os_log_error reaches the log");
		check(count_lines_with(path, "debug-marker") == 0, "os_log_debug does not");
		unlink(path);
	}
	return fail;
}
