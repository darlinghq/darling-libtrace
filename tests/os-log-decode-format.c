// Copyright (C) 2026 Lubos Dolezel
//
// os_log() messages are decoded against their format string, shown here through the
// stderr echo that OS_ACTIVITY_DT_MODE enables. A literal %% does not consume an argument, so
// the specifiers after it stay paired with their own arguments; a dynamic field width (%*d)
// and precision (%.*s) consume their count items; a trailing lone % is printed.
//   clang -o /tmp/os-log-decode-format tests/os-log-decode-format.c   (run inside Darling; any arch)
// Exits non-zero on failure.
#include <fcntl.h>
#include <os/log.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail;

static void check(bool ok, const char* what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	fail |= !ok;
}

int main(void)
{
	setenv("OS_ACTIVITY_DT_MODE", "YES", 1);
	char path[] = "/tmp/os-log-decode-format.XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		perror("mkstemp");
		return 1;
	}
	int saved = dup(2);
	dup2(fd, 2);

	os_log_t log = os_log_create("org.darlinghq.test", "decode");
	os_log(log, "pct %% then %{public}s end", "public-arg");
	os_log(log, "width [%*d] done", 6, 42);
	os_log(log, "prec [%.*s] done", 3, "abcdefgh");
	os_log(log, "pair %d %% %d", 1, 2);
	os_log(log, "tail 100%%");

	fflush(stderr);
	dup2(saved, 2);
	close(saved);

	char buf[8192] = {0};
	lseek(fd, 0, SEEK_SET);
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	unlink(path);
	if (n <= 0) {
		printf("FAIL: nothing was echoed to stderr\n");
		return 1;
	}

	check(strstr(buf, "pct % then public-arg end") != NULL, "%% prints a percent sign and the next %s keeps its own argument");
	check(strstr(buf, "width [    42] done") != NULL || strstr(buf, "width [42] done") != NULL, "%*d consumes its width item and prints the value");
	check(strstr(buf, "prec [abc] done") != NULL, "%.*s limits the string to the precision");
	check(strstr(buf, "pair 1 % 2") != NULL, "%d %% %d keeps both arguments in order");
	check(strstr(buf, "tail 100%") != NULL, "a trailing %% prints one percent sign");
	return fail;
}
