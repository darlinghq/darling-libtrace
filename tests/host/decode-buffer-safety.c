#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *os_log_decode_buffer(const char *formatString, uint8_t *buffer, uint32_t bufferSize);
const char *os_log_buffer_to_hex_string(const uint8_t *buffer, uint32_t buffer_size);

struct stub { int kind; };
enum { PLAIN = 1, DESCRIBED = 2, UNCONVERTIBLE = 3 };
struct stub unconvertible = { UNCONVERTIBLE };

static int assert_count = 0;

// Darling's _libtrace_assert_fail logs without aborting, so decoder safety must hold when assertions return.
void _libtrace_assert_fail(const char *message, ...)
{
	(void)message;
	assert_count++;
}

const char *object_getClassName(void *object) { (void)object; return "Stub"; }

void *objc_msgSend(struct stub *receiver, void *sel)
{
	(void)sel;
	return receiver && receiver->kind == DESCRIBED ? (void *)&unconvertible : NULL;
}

void *objc_autoreleasePoolPush(void) { return 0; }
void objc_autoreleasePoolPop(void *pool) { (void)pool; }
void __objc_exec_class(void *module) { (void)module; }

static int failures = 0;
static uint8_t raw_buf[256];
static uint32_t n;

static void begin(uint8_t count)
{
	n = 0;
	raw_buf[n++] = 0;
	raw_buf[n++] = count;
}

static void putItem(uint8_t type, const void *data, uint8_t size)
{
	raw_buf[n++] = (uint8_t)((type << 4) | 2);
	raw_buf[n++] = size;
	if (size > 0 && data != NULL) {
		memcpy(&raw_buf[n], data, size);
	}
	n += size;
}

static void putPointer(uint8_t type, const void *pointer)
{
	uint64_t p = (uint64_t)(uintptr_t)pointer;
	putItem(type, &p, (uint8_t)sizeof(void *));
}

static void putCount(uint32_t count) { putItem(1, &count, sizeof(count)); }
static void putScalar32(uint32_t value) { putItem(0, &value, sizeof(value)); }
static void putScalarPtr(uint64_t value) { putItem(0, &value, (uint8_t)sizeof(void *)); }
static void putDouble(double value) { putItem(0, &value, sizeof(value)); }

// Copy into an exact-size heap buffer so ASan detects any 1-byte out-of-bounds read.
static void check_exact(const char *name, const char *format, const uint8_t *src, uint32_t len, const char *want, int prefix, int expect_assert)
{
	uint8_t *heap = NULL;
	if (src != NULL) {
		heap = malloc(len > 0 ? len : 1);
		if (len > 0) {
			memcpy(heap, src, len);
		}
	}
	int before_asserts = assert_count;
	char *got = os_log_decode_buffer(format, heap, len);
	int fired = assert_count - before_asserts;
	int ok = got != NULL && (prefix ? strncmp(got, want, strlen(want)) == 0 : strcmp(got, want) == 0);
	if (expect_assert == 0 && fired != 0) {
		fprintf(stderr, "FAIL %s: unexpected assertion (%d)\n", name, fired);
		failures++;
	} else if (expect_assert > 0 && fired == 0) {
		fprintf(stderr, "FAIL %s: expected assertion to fire\n", name);
		failures++;
	}
	if (!ok) {
		fprintf(stderr, "FAIL %s: got [%s], want [%s]\n", name, got ? got : "(null)", want);
		failures++;
	}
	free(got);
	free(heap);
}

static void check(const char *name, const char *format, const char *want, int prefix, int expect_assert)
{
	check_exact(name, format, raw_buf, n, want, prefix, expect_assert);
}

int main(void)
{
	struct stub plain = { PLAIN };
	uint8_t one_byte[1] = { 0 };

	// NULL format / NULL or tiny buffer
	check_exact("NULL format", NULL, one_byte, 1, "", 0, 0);
	check_exact("NULL buffer 0 bytes %s", "%s", NULL, 0, "", 0, 0);
	check_exact("NULL buffer 10 bytes %s", "%s", NULL, 10, "", 0, 0);
	check_exact("NULL buffer literal %%", "hello %% world", NULL, 0, "hello % world", 0, 0);
	check_exact("0-byte buffer %s", "%s", one_byte, 0, "", 0, 0);
	check_exact("1-byte buffer %s", "%s", one_byte, 1, "", 0, 0);
	check_exact("1-byte buffer prefix %s", "pre %s", one_byte, 1, "pre ", 0, 0);

	// Missing / truncated item header and truncated payload
	begin(1);
	check("missing header %s", "%s", "", 0, 0);
	check("missing header %@", "%@", "", 0, 0);
	check("missing header %S", "%S", "", 0, 0);
	check("missing header %P", "%P", "", 0, 0);
	check("missing header %d", "%d", "", 0, 0);
	check("missing header %m", "%m", "", 0, 0);

	raw_buf[0] = 0; raw_buf[1] = 1; raw_buf[2] = 0x22;
	check_exact("truncated header (3 bytes)", "%s", raw_buf, 3, "", 0, 0);

	raw_buf[0] = 0; raw_buf[1] = 1; raw_buf[2] = 0x22; raw_buf[3] = 8;
	raw_buf[4] = 1; raw_buf[5] = 2;
	check_exact("truncated payload %s", "pre %s", raw_buf, 6, "pre ", 0, 0);

	// Truncated after count / width star item
	begin(2); putCount(3);
	check("truncated after count %.*s", "%.*s", "", 0, 0);
	check("truncated after count %S", "%S", "", 0, 0);
	check("truncated after count %P", "%P", "", 0, 0);

	begin(2); putCount(3); raw_buf[n++] = 0x22; raw_buf[n++] = 8; raw_buf[n++] = 1;
	check("truncated string payload after count", "%.*s", "", 0, 0);

	begin(3); putScalar32(5); putCount(3);
	check("truncated %*.*s before string", "%*.*s", "", 0, 0);

	begin(2); putScalar32(5);
	check("truncated %*d", "%*d", "", 0, 0);

	// %% followed by %s and %@ (must not desync or crash)
	begin(2); putPointer(2, "ok"); putPointer(4, &plain);
	check("%% then %s %@", "100%% %s %@", "100% ok <Stub: ", 1, 0);

	begin(2); putScalar32(3); putPointer(2, "after");
	check("%% then scalar 3 as %s must not crash", "50%% %s %s", "50% <invalid> after", 0, 1);

	// Mismatched item type/size (both 4-byte and pointer-sized scalars) must never dereference bogus pointers and must stay in sync
	begin(2); putScalar32(3); putPointer(2, "ok");
	check("%s given scalar 3", "%s|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalarPtr(3); putPointer(2, "ok");
	check("%s given ptr-sized scalar 3", "%s|%s", "<invalid>|ok", 0, 1);

	begin(2); putItem(2, &(uint32_t){ 3 }, 4); putPointer(2, "ok");
	check("%s given 4-byte string", "%s|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalar32(3); putPointer(2, "ok");
	check("%@ given scalar 3", "%@|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalarPtr(3); putPointer(2, "ok");
	check("%@ given ptr-sized scalar 3", "%@|%s", "<invalid>|ok", 0, 1);

	begin(2); putItem(4, &(uint32_t){ 3 }, 4); putPointer(2, "ok");
	check("%@ given 4-byte objc", "%@|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalar32(3); putPointer(2, "ok");
	check("%S given scalar 3", "%S|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalarPtr(3); putPointer(2, "ok");
	check("%S given ptr-sized scalar 3", "%S|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalar32(3); putPointer(2, "ok");
	check("%P given scalar 3 as count", "%P|%s", "<invalid>|ok", 0, 1);

	begin(3); putCount(4); putScalar32(3); putPointer(2, "ok");
	check("%P given scalar 3 as pointer", "%P|%s", "<invalid>|ok", 0, 1);

	begin(3); putCount(4); putScalarPtr(3); putPointer(2, "ok");
	check("%P given ptr-sized scalar 3 as pointer", "%P|%s", "<invalid>|ok", 0, 1);

	uint8_t bad_count[3] = { 1, 2, 3 };
	begin(3); putItem(1, NULL, 0); putPointer(3, "abc"); putPointer(2, "ok");
	check("%P given 0-byte count", "%P|%s", "<invalid>|ok", 0, 1);

	begin(3); putItem(1, bad_count, 3); putPointer(3, "abc"); putPointer(2, "ok");
	check("%P given 3-byte count", "%P|%s", "<invalid>|ok", 0, 1);

	begin(2); putScalar32(3); putPointer(2, "ok");
	check("%m given scalar 3", "%m|%s", "<invalid>|ok", 0, 1);

	begin(2); putItem(0, NULL, 0); putPointer(2, "ok");
	check("%m given 0-byte scalar", "%m|%s", "<invalid>|ok", 0, 1);

	begin(2); putPointer(2, "not-scalar"); putPointer(2, "ok");
	check("%d given string", "%d|%s", "<invalid>|ok", 0, 1);
	check("%u given string", "%u|%s", "<invalid>|ok", 0, 1);
	check("%p given string", "%p|%s", "<invalid>|ok", 0, 1);
	check("%f given string", "%f|%s", "<invalid>|ok", 0, 1);
	check("%c given string", "%c|%s", "<invalid>|ok", 0, 1);

	uint8_t bad_scalar[3] = { 1, 2, 3 };
	begin(2); putItem(0, bad_scalar, 3); putPointer(2, "ok");
	check("%d given 3-byte scalar", "%d|%s", "<invalid>|ok", 0, 1);
	check("%u given 3-byte scalar", "%u|%s", "<invalid>|ok", 0, 1);

	wchar_t bad_wide[] = { (wchar_t)0x110000, 0 };
	begin(2); putPointer(5, bad_wide); putPointer(2, "ok");
	check("%S unconvertible wide string", "%S|%s", "<invalid>|ok", 0, 1);

	// Count items before %s (%.*s and %*.*s)
	begin(2); putCount(3); putPointer(2, "hello");
	check("%.*s", "%.*s", "hel", 0, 0);

	begin(3); putScalar32(5); putCount(3); putPointer(2, "hello");
	check("%*.*s", "%*.*s", "hel", 0, 0);

	// Precision star on numeric specifiers (%.*d and %*.*f)
	begin(3); putScalar32(3); putScalar32(42); putPointer(2, "ok");
	check("%.*d", "%.*d|%s", "42|ok", 0, 0);

	begin(4); putScalar32(5); putScalar32(2); putDouble(1.5); putPointer(2, "ok");
	check("%*.*f", "%*.*f|%s", "1.500000|ok", 0, 0);

	// Trailing % and unterminated %{public
	begin(0);
	check("trailing % alone", "%", "%", 0, 0);
	check("trailing % after text", "100%", "100%", 0, 0);
	check("incomplete %l", "x%l", "x", 0, 0);
	check("incomplete %{public}", "x%{public}", "x", 0, 0);
	check("unterminated %{public empty buf", "hello %{public", "hello ", 0, 1);

	begin(1); putPointer(2, "unused");
	check("unterminated %{public non-empty buf", "hello %{public", "hello ", 0, 1);

	// Power-of-two sbuf boundary sizes (512, 1024, 2048, 4096 bytes -> 1024, 2048, 4096, 8192 hex chars) must stay NUL-terminated.
	uint32_t hex_sizes[] = { 0, 1, 512, 1024, 2048, 4096 };
	static uint8_t hex_in[4096];
	memset(hex_in, 0xA5, sizeof hex_in);
	for (size_t i = 0; i < sizeof hex_sizes / sizeof hex_sizes[0]; i++) {
		uint32_t sz = hex_sizes[i];
		const char *hex = os_log_buffer_to_hex_string(sz ? hex_in : NULL, sz);
		if (!hex || strlen(hex) != (size_t)sz * 2) {
			fprintf(stderr, "FAIL hex size %u: len=%zu want=%zu\n", sz, hex ? strlen(hex) : 0, (size_t)sz * 2);
			failures++;
		}
		free((void *)hex);
	}

	uint8_t every_byte[256];
	char want_hex[513];
	for (int i = 0; i < 256; i++) {
		every_byte[i] = (uint8_t)i;
		snprintf(want_hex + 2 * i, 3, "%02X", i);
	}
	const char *every_hex = os_log_buffer_to_hex_string(every_byte, sizeof every_byte);
	if (!every_hex || strcmp(every_hex, want_hex)) {
		fprintf(stderr, "FAIL hex text: %s\n", every_hex ? every_hex : "(null)");
		failures++;
	}
	free((void *)every_hex);

	if (failures) {
		return 1;
	}
	printf("decode-buffer-safety: ok\n");
	return 0;
}
