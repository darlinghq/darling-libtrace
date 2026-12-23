// Guest test for the os_log SPI and signpost pack/emit entry points.
// Verifies os_log_set_hook, os_log_copy_message_string, os_log_compare_enablement,
// _os_log_send_and_compose_impl, _os_signpost_pack_fill, _os_signpost_pack_send,
// and _os_signpost_emit_with_name_impl.
// Exits non-zero on failure.
#include <Block.h>
#include <os/log_private.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (^hook_t)(unsigned char type, void *message);
extern hook_t os_log_set_hook(unsigned char level, hook_t hook);
extern char *os_log_copy_message_string(void *message);
extern int os_log_compare_enablement(void *a, void *b);
extern char *_os_log_send_and_compose_impl(void);

extern uint8_t *_os_signpost_pack_fill(os_log_pack_t pack, size_t size, int saved_errno, const void *dso, const char *format, const char *name, uint8_t type, uint64_t spid);
extern void _os_signpost_pack_send(os_log_pack_t pack, os_log_t log);
extern void _os_signpost_emit_with_name_impl(void *dso, os_log_t log, uint8_t type, uint64_t spid, const char *name, const char *format, uint8_t *buf, uint32_t size);

static int fail;
static int dso_marker;
static int other_marker;

static void check(bool ok, const char *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	fail |= !ok;
}

__attribute__((noinline))
static hook_t install_stack_hook(int tag)
{
	hook_t stack_hook = ^(unsigned char type, void *message) {
		(void)type;
		if (message != NULL) {
			*(int *)message = tag;
		}
	};
	return os_log_set_hook(0, stack_hook);
}

__attribute__((noinline))
static void clobber_stack(void)
{
	volatile uint8_t buf[256];
	for (size_t i = 0; i < sizeof(buf); i++) {
		buf[i] = 0xCC;
	}
}

__attribute__((noinline))
static uint8_t *call_signpost_pack_fill(os_log_pack_t pack, size_t size, const void **pc_lo, const void **pc_hi)
{
	*pc_lo = &&before;
before:;
	uint8_t *data = _os_signpost_pack_fill(pack, size, 0, &dso_marker, "%s", "interval", 1, 99);
	*pc_hi = &&after;
after:;
	return data;
}

int main(void)
{
	hook_t first = ^(unsigned char type, void *message) {
		(void)type;
		(void)message;
	};
	check(os_log_set_hook(0, first) == NULL, "first hook has no previous hook");
	hook_t prev_first = install_stack_hook(42);
	clobber_stack();
	check(prev_first == first, "installing a stack hook returns the exact first hook");
	Block_release(prev_first);

	// Install a heap-copied block whose caller reference is released immediately,
	// verifying os_log_set_hook retained its own copy of the heap block.
	int heap_tag = 77;
	hook_t stack_src = ^(unsigned char type, void *message) {
		(void)type;
		if (message != NULL) {
			*(int *)message = heap_tag;
		}
	};
	hook_t caller_heap = Block_copy(stack_src);
	check(caller_heap != NULL, "Block_copy created heap block");
	hook_t prev_stack = os_log_set_hook(0, caller_heap);
	Block_release(caller_heap);
	clobber_stack();

	int observed = 0;
	check(prev_stack != NULL, "replacing stack hook returns copied stack hook");
	if (prev_stack != NULL) {
		prev_stack(0, &observed);
		Block_release(prev_stack);
	}
	check(observed == 42, "copied stack hook preserved captured value across stack reuse");

	hook_t prev_heap = os_log_set_hook(0, NULL);
	observed = 0;
	check(prev_heap != NULL, "clearing the hook returns the retained heap hook");
	if (prev_heap != NULL) {
		prev_heap(0, &observed);
		Block_release(prev_heap);
	}
	check(observed == 77, "retained heap hook survived caller Block_release");
	check(os_log_set_hook(0, NULL) == NULL, "after clearing there is no hook");

	check(os_log_copy_message_string(NULL) == NULL, "os_log_copy_message_string(NULL) returns NULL");

	__block char *text = NULL;
	check(os_log_set_hook(OS_LOG_TYPE_DEFAULT, ^(unsigned char type, void *message) {
		if (type == OS_LOG_TYPE_ERROR) text = os_log_copy_message_string(message);
	}) == NULL, "installing the message hook");
	os_log_error(OS_LOG_DEFAULT, "value %d of %{public}s", 7, "test");
	Block_release(os_log_set_hook(0, NULL));
	check(text != NULL && strcmp(text, "value 7 of test") == 0, "the hook gets the message");
	free(text);

	check(os_log_compare_enablement(NULL, NULL) == 0, "os_log_compare_enablement(NULL, NULL) compares equal");
	check(os_log_compare_enablement(&dso_marker, &other_marker) == 0, "os_log_compare_enablement(non-NULL) compares equal");

	char *composed = _os_log_send_and_compose_impl();
	check(composed != NULL && strcmp(composed, "") == 0, "_os_log_send_and_compose_impl returns an empty string");
	free(composed);

	size_t pack_buf_size = 24;
	size_t size = _os_log_pack_size(pack_buf_size);
	os_log_pack_t pack = calloc(1, size);
	check(pack != NULL, "allocated signpost pack");
	if (pack != NULL) {
		const void *pc_lo = NULL;
		const void *pc_hi = NULL;
		uint8_t *data = call_signpost_pack_fill(pack, size, &pc_lo, &pc_hi);
		check(data == (uint8_t *)pack + offsetof(struct os_log_pack_s, olp_data), "_os_signpost_pack_fill returns pack->olp_data");
		if (data != NULL) {
			memset(data, 0x5A, pack_buf_size);
			check(data[pack_buf_size - 1] == 0x5A, "signpost pack payload buffer is writable");
		}
		check(pack->olp_mh == &dso_marker, "_os_signpost_pack_fill sets olp_mh");
		check(pack->olp_pc != NULL, "_os_signpost_pack_fill sets olp_pc");
		check((uintptr_t)pack->olp_pc >= (uintptr_t)pc_lo && (uintptr_t)pack->olp_pc <= (uintptr_t)pc_hi,
			"_os_signpost_pack_fill records caller return address");
		check(pack->olp_format != NULL && strcmp(pack->olp_format, "%s") == 0, "_os_signpost_pack_fill sets olp_format");
		_os_signpost_pack_send(pack, NULL);
		_os_signpost_pack_send(pack, OS_LOG_DEFAULT);
		_os_signpost_pack_send(pack, OS_LOG_DISABLED);
		_os_signpost_emit_with_name_impl(&dso_marker, OS_LOG_DEFAULT, 1, 99, "interval", "%s", data, (uint32_t)pack_buf_size);
		free(pack);
	}
	check(_os_signpost_pack_fill(NULL, 0, 0, &dso_marker, "%s", "interval", 1, 99) == NULL, "_os_signpost_pack_fill(NULL) returns NULL");
	_os_signpost_pack_send(NULL, NULL);
	_os_signpost_emit_with_name_impl(NULL, NULL, 0, 0, NULL, NULL, NULL, 0);

	return fail;
}
