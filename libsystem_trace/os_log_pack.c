#include <os/log_private.h>

// Declared in <mach/mach_time.h> only under PRIVATE; libsystem_kernel exports it.
int mach_get_times(uint64_t *absolute_time, uint64_t *continuous_time, struct timespec *tp);

// Callers (CoreFoundation's os_log helpers, for one) size a buffer with _os_log_pack_size, hand it to
// _os_log_pack_fill and write their encoded arguments through the returned pointer, so the pointer
// must lead into that buffer.

size_t
_os_log_pack_size(size_t os_log_format_buffer_size)
{
	return sizeof(struct os_log_pack_s) + os_log_format_buffer_size;
}

// Always inlined so __builtin_return_address(0) passed by each entry point captures its direct caller even at -O0.
static inline __attribute__((always_inline)) uint8_t *
pack_fill_at(os_log_pack_t pack, size_t size, int saved_errno, const void *dso, const char *format, const void *pc)
{
	(void)size;
	(void)saved_errno;
	if (pack == NULL) {
		return NULL;
	}
	mach_get_times(NULL, &pack->olp_continuous_time, &pack->olp_wall_time);
	pack->olp_mh = dso;
	pack->olp_pc = pc;
	pack->olp_format = format;
	return pack->olp_data;
}

// saved_errno is not stored: the pack has no field for it. This build has no log backend to read it back.
uint8_t *
_os_log_pack_fill(os_log_pack_t pack, size_t size, int saved_errno, const void *dso, const char *format)
{
	return pack_fill_at(pack, size, saved_errno, dso, format, __builtin_return_address(0));
}

// QUIRK: prototype is inferred from _os_log_pack_fill and signpost callers (evidence tier: inference).
OS_EXPORT
uint8_t *
_os_signpost_pack_fill(os_log_pack_t pack, size_t size, int saved_errno, const void *dso, const char *format, const char *name, uint8_t type, uint64_t spid)
{
	(void)name;
	(void)type;
	(void)spid;
	return pack_fill_at(pack, size, saved_errno, dso, format, __builtin_return_address(0));
}

// QUIRK: prototype is inferred from os_log_pack_send (evidence tier: inference).
// Signposts are not recorded in Darling (os_signpost_enabled returns false), so sending is a no-op.
OS_EXPORT
void
_os_signpost_pack_send(os_log_pack_t pack, os_log_t log)
{
	(void)pack;
	(void)log;
}
