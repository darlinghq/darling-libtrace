#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// os_log_decode_buffer must never dereference a NULL pointer argument or strdup(NULL).
// Item header byte = (type << 4) | privacy; types: 1 count, 2 string, 3 pointer, 4 object.

char *os_log_decode_buffer(const char *formatString, uint8_t *buffer, uint32_t bufferSize);

struct stub { int kind; };
extern struct stub unconvertible;

static int failures = 0;
static uint8_t buf[128];
static int n;

static void begin(int count) { n = 0; buf[n++] = 0; buf[n++] = (uint8_t)count; }
static void putItem(uint8_t type, const void *data, uint8_t size)
{
	buf[n++] = (uint8_t)(type << 4 | 2);
	buf[n++] = size;
	memcpy(&buf[n], data, size);
	n += size;
}
static void putPointer(uint8_t type, const void *pointer)
{
	uint64_t p = (uint64_t)(uintptr_t)pointer;
	putItem(type, &p, sizeof p);
}
static void putCount(uint32_t count) { putItem(1, &count, sizeof count); }
static void putScalar32(uint32_t value) { putItem(0, &value, sizeof value); }
static void putDouble(double value) { putItem(0, &value, sizeof value); }

static void check(const char *name, const char *format, const char *want, int prefix)
{
	char *got = os_log_decode_buffer(format, buf, (uint32_t)n);
	int ok = prefix ? strncmp(got, want, strlen(want)) == 0 : strcmp(got, want) == 0;
	if (!ok) {
		fprintf(stderr, "FAIL %s: got [%s], want [%s]\n", name, got, want);
		failures++;
	}
	free(got);
}

int main(void)
{
	static const uint8_t bytes[] = { 1, 2, 3 };
	static const uint8_t high[] = { 0x80, 0xff, 0x0a };
	static const wchar_t wide[] = L"hi";
	struct stub plain = { 1 }, described = { 2 };

	begin(1); putPointer(2, NULL);                  check("%s NULL", "%s", "(null)", 0);
	begin(1); putPointer(2, "hi");                  check("%s text", "%s", "hi", 0);
	begin(1); putCount(3); putPointer(2, NULL);     check("%.3s NULL", "%.3s", "(nu", 0);
	begin(1); putCount(3); putPointer(2, "hello");  check("%.3s text", "%.3s", "hel", 0);
	begin(1); putPointer(2, NULL);                  check("%S NULL", "%S", "(null)", 0);
	begin(1); putCount(3); putPointer(2, NULL);     check("%.3S NULL", "%.3S", "(nu", 0);
	begin(1); putPointer(2, wide);                  check("%S text", "%S", "hi", 0);
	begin(1); putCount(4); putPointer(3, NULL);     check("%P NULL", "%P", "(null)", 0);
	begin(1); putCount(0); putPointer(3, NULL);     check("%P empty NULL", "%P", "<>", 0);
	begin(1); putCount(3); putPointer(3, bytes);    check("%P bytes", "%P", "<010203>", 0);
	begin(1); putPointer(4, &plain);                check("%@ nil description", "%@", "<Stub: ", 1);
	begin(1); putPointer(4, &described);            check("%@ unconvertible description", "%@", "<Stub: ", 1);
	begin(1); putCount(3); putPointer(3, high);     check("%P high bytes", "%P", "<80ff0a>", 0);
	begin(1); putPointer(4, NULL);                  check("%@ nil object", "%@", "(null)", 0);
	begin(1); putPointer(2, "hi");                  check("%{public}s", "%{public}s", "hi", 0);
	begin(1); putPointer(2, "hi");                  check("text then %{public}s", "id=%{public}s!", "id=hi!", 0);
	begin(2); putPointer(2, "a"); putPointer(2, "b"); check("two annotated", "x %{public}s y %{private}s", "x a y b", 0);
	begin(2); putPointer(2, "ok"); putPointer(4, &plain); check("%% then %s %@", "100%% %s %@", "100% ok <Stub: ", 1);
	begin(2); putCount(3); putPointer(2, "hello");  check("%.*s text", "%.*s", "hel", 0);
	begin(3); putScalar32(5); putCount(3); putPointer(2, "hello"); check("%*.*s clang", "%*.*s", "hel", 0);
	begin(3); putCount(5); putCount(3); putPointer(2, "hello"); check("%*.*s counts", "%*.*s", "hel", 0);
	begin(2); putScalar32(5); putPointer(2, "hello"); check("%*s width", "%*s", "hello", 0);
	begin(2); putScalar32(5); putScalar32(42);      check("%*d width", "%*d", "42", 0);
	begin(3); putScalar32(5); putCount(3); putPointer(3, bytes); check("%*.*P", "%*.*P", "<010203>", 0);
	begin(1); putPointer(5, wide);                  check("%S wide_string type", "%S", "hi", 0);
	begin(0);                                       check("trailing %", "100%", "100%", 0);
	begin(1); putItem(0, "A", 1);                   check("%c 1-byte", "%c", "A", 0);
	begin(1); putScalar32('B');                     check("%c 4-byte", "%c", "B", 0);
	begin(3); putScalar32(42); putScalar32(7); putDouble(1.5); check("%d %u %f", "%d %u %.1f", "42 7 1.500000", 0);

	if (failures)
		return 1;
	printf("PASS\n");
	return 0;
}
