/*
 * Copyright (c) 2019 PureDarwin Project
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <xpc/xpc.h>
#include "os_log_s.h"
#include "libtrace_assert.h"
#include <asl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#import <os/object_private.h>

#ifdef os_log_create
#undef os_log_create
#endif

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

struct os_log_s _os_log_disabled = {
	.isa = NULL,
	.ref_cnt = _OS_OBJECT_GLOBAL_REFCNT,
	.xref_cnt = _OS_OBJECT_GLOBAL_REFCNT,
	.magic = OS_LOG_DISABLED_MAGIC,
	.subsystem = "",
	.category = ""
};

struct os_log_s _os_log_default = {
	.isa = NULL,
	.ref_cnt = _OS_OBJECT_GLOBAL_REFCNT,
	.xref_cnt = _OS_OBJECT_GLOBAL_REFCNT,
	.magic = OS_LOG_DEFAULT_MAGIC,
	.subsystem = "",
	.category = ""
};

static asl_object_t get_client() {
	static asl_object_t client = NULL;
	static dispatch_once_t token;
	dispatch_once(&token, ^{
		client = asl_open(NULL, "org.puredarwin.os_log", 0);
	});
	return client;
};

__XNU_PRIVATE_EXTERN
char *os_log_decode_buffer(const char *formatString, uint8_t *buffer, uint32_t bufferSize);
__XNU_PRIVATE_EXTERN
bool _os_log_hook_wants(os_log_type_t type);
__XNU_PRIVATE_EXTERN
void _os_log_call_hook(os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size);
__XNU_PRIVATE_EXTERN
const char *os_log_buffer_to_hex_string(const uint8_t *buffer, uint32_t buffer_size);

// QUIRK: with OS_ACTIVITY_DT_MODE present in the environment (any value, even an empty one), macOS prints every
// os_log message that is not a debug message to the process's stderr, as
// "YYYY-MM-DD HH:MM:SS.uuuuuu+ZZZZ program[pid:thread] [category] text" (no brackets for OS_LOG_DEFAULT). This is not in
// Apple's reference documentation. Evidence: black-box observation on macOS 26.7.3 (tier 2), and the variable is the
// one Xcode sets to show os_log output in its debug console (widely reported on public forums). Darling's logging
// daemon is disabled, so without this nothing shows os_log output. The text is printed as the app logged it, unredacted,
// like macOS in this mode. Test: tests/host/os-log-stderr.c.
static bool os_log_stderr_enabled(void) {
	// 0 = not read yet, 1 = off, 2 = on. Racing first calls read the same environment, so a repeated store is harmless.
	static int state;
	int current = __atomic_load_n(&state, __ATOMIC_RELAXED);
	if (current == 0) {
		current = (getenv("OS_ACTIVITY_DT_MODE") != NULL) ? 2 : 1;
		__atomic_store_n(&state, current, __ATOMIC_RELAXED);
	}
	return current == 2;
}

// Whether debug messages are captured. Default, info, error and fault are always enabled. The public os_log documentation
// says that debug messages are not persisted by default; Darling has no log store, so they are dropped unless asked for,
// and a dropped debug message returns before any buffer is formatted or any ASL message is built.
//
// QUIRK: os_log_type_enabled() is false for OS_LOG_TYPE_DEBUG unless the environment has OS_ACTIVITY_MODE=debug, and true
// for info without any setting. How debug is switched on is not in the public reference documentation. Evidence:
// black-box observation on macOS 26.7.3 and 10.14.4, the same on both (tier 2): os_log_type_enabled() was 1 for default, info, error and fault and 0
// for debug with no environment and with OS_ACTIVITY_DT_MODE set; 1 for debug with OS_ACTIVITY_MODE=debug; 0 for debug
// with OS_ACTIVITY_MODE=info. (OS_ACTIVITY_MODE=disable made every type 0 on both; that is not reproduced.) The
// environment is read once, on first use. A hook for debug messages (os_log_set_hook) switches them on too: WebKit and
// vrevm of security-pcc install one to get them. Test: tests/host/os-log-levels.c.
static bool debug_env_enabled(void) {
	static bool debug_enabled;
	static dispatch_once_t token;
	dispatch_once(&token, ^{
		const char *mode = getenv("OS_ACTIVITY_MODE");
		debug_enabled = mode != NULL && strcmp(mode, "debug") == 0;
	});
	return debug_enabled;
}

static bool type_enabled(os_log_type_t type) {
	if (type != OS_LOG_TYPE_DEBUG) return true;
	return debug_env_enabled() || _os_log_hook_wants(type);
}

bool os_log_type_enabled(os_log_t log, os_log_type_t type) {
	if (log == NULL) return false;
	if (log->magic == OS_LOG_DISABLED_MAGIC) return false;

	return type_enabled(type);
}

// libsystem_kernel; the id pthread_threadid_np reports (libsystem_trace is below libpthread)
extern uint64_t __thread_selfid(void);

static void os_log_echo_to_stderr(os_log_t log, const char *text) {
	struct timeval now;
	gettimeofday(&now, NULL);
	struct tm local;
	time_t seconds = now.tv_sec;
	localtime_r(&seconds, &local);
	char date[32], zone[8];
	strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &local);
	strftime(zone, sizeof(zone), "%z", &local);
	uint64_t thread = __thread_selfid();
	char category[256] = "";
	if (log->magic != OS_LOG_DEFAULT_MAGIC)
		snprintf(category, sizeof(category), "[%s] ", log->category);
	// one call, so that lines of racing threads do not interleave
	fprintf(stderr, "%s.%06d%s %s[%d:%llu] %s%s\n", date, (int)now.tv_usec, zone, getprogname(), (int)getpid(),
			(unsigned long long)thread, category, text);
}

void
_os_log_impl(void *dso, os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size) {
	int saved_errno = errno;
	libtrace_precondition(log != NULL, "os_log_t cannot be NULL");
	if (log->magic == OS_LOG_DISABLED_MAGIC) return;
	libtrace_precondition(log->magic == OS_LOG_DEFAULT_MAGIC || log->magic == OS_LOG_MAGIC, "Invalid os_log_t pointer parameter passed to _os_log_impl()");
	libtrace_precondition(type >= OS_LOG_TYPE_DEFAULT && type <= OS_LOG_TYPE_FAULT, "Invalid os_log_type_t parameter passed to _os_log_impl()");
	if (!type_enabled(type)) return;

	aslmsg message = asl_new(ASL_TYPE_MSG);
	asl_set(message, "os_log(3)", "TRUE");

	const char *subsystem = log->subsystem;
	if (strlen(subsystem) == 0) subsystem = "(default)";
	const char *category = log->category;
	if (strlen(category) == 0) category = "(default)";

	asl_set(message, "Subsystem", subsystem);
	asl_set(message, "Category", category);

	const char *buffer_hex = os_log_buffer_to_hex_string(buf, size);
	asl_set(message, "HexBuffer", buffer_hex);

	int level;
	switch (type) {
		case OS_LOG_TYPE_DEBUG:
			level = ASL_LEVEL_DEBUG;
			break;

		case OS_LOG_TYPE_INFO:
		case OS_LOG_TYPE_DEFAULT:
			level = ASL_LEVEL_INFO;
			break;

		case OS_LOG_TYPE_ERROR:
			level = ASL_LEVEL_ERR;
			break;

		case OS_LOG_TYPE_FAULT:
			level = ASL_LEVEL_ALERT;
			break;

		default:
			libtrace_assert(false, "Invalid os_log_type_t not caught by precondition");
	}

	char *decodedBuffer = os_log_decode_buffer(format, buf, size);
	if (type != OS_LOG_TYPE_DEBUG && os_log_stderr_enabled())
		os_log_echo_to_stderr(log, decodedBuffer ? decodedBuffer : "(undecodable)");
	errno = saved_errno; // for %m
	_os_log_call_hook(log, type, format, buf, size);
	asl_log(get_client(), message, level, "%s", decodedBuffer);
	asl_release(message);
	free(decodedBuffer);
	free((void *)buffer_hex);
}

// Level-specialized entry points (macOS 10.14+). They take the same arguments as
// _os_log_impl(); the only reason they exist upstream is so that logd can tell
// the call sites apart cheaply, so forwarding is behaviourally correct.

void
_os_log_debug_impl(void *dso, os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size) {
	_os_log_impl(dso, log, type, format, buf, size);
}

void
_os_log_error_impl(void *dso, os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size) {
	_os_log_impl(dso, log, type, format, buf, size);
}

void
_os_log_fault_impl(void *dso, os_log_t log, os_log_type_t type, const char *format, uint8_t *buf, uint32_t size) {
	_os_log_impl(dso, log, type, format, buf, size);
}

#pragma mark Legacy Functions

os_log_t _os_log_create(void *dso __unused, const char *subsystem, const char *category) {
	return os_log_create(subsystem, category);
}

bool os_log_is_enabled(os_log_t log) {
	return true;
}

bool os_log_is_debug_enabled(os_log_t log) {
	return os_log_type_enabled(log, OS_LOG_TYPE_DEBUG);
}

// Cap hex formatting for legacy os_trace scalar buffers so large payloads cannot stall logging.
#define OS_TRACE_MAX_HEX_BYTES 4096u

static os_log_type_t os_trace_type_to_log_type(uint8_t type) {
	if (type & 0x80u) return OS_LOG_TYPE_FAULT;
	if (type & 0x40u) return OS_LOG_TYPE_ERROR;
	if (type & OS_TRACE_TYPE_DEBUG) return OS_LOG_TYPE_DEBUG;
	if (type & OS_TRACE_TYPE_INFO) return OS_LOG_TYPE_INFO;
	return OS_LOG_TYPE_DEFAULT;
}

static int log_type_to_asl_level(os_log_type_t type) {
	switch (type) {
		case OS_LOG_TYPE_DEBUG:
			return ASL_LEVEL_DEBUG;
		case OS_LOG_TYPE_INFO:
		case OS_LOG_TYPE_DEFAULT:
			return ASL_LEVEL_INFO;
		case OS_LOG_TYPE_ERROR:
			return ASL_LEVEL_ERR;
		case OS_LOG_TYPE_FAULT:
			return ASL_LEVEL_ALERT;
		default:
			libtrace_assert(false, "Invalid os_log_type_t");
			return ASL_LEVEL_INFO;
	}
}

void
_os_trace_with_buffer(void *dso, const char *message, uint8_t type, const void *buffer, size_t buffer_size, os_trace_payload_t payload) {
	int saved_errno = errno;
	(void)dso;
	(void)payload;
	if (message == NULL) {
		errno = saved_errno;
		return;
	}
	os_log_type_t log_type = os_trace_type_to_log_type(type);
	// Check the environment directly rather than type_enabled() so an os_log hook does not leak legacy debug traces to ASL.
	if (log_type == OS_LOG_TYPE_DEBUG && !debug_env_enabled()) {
		errno = saved_errno;
		return;
	}

	aslmsg asl_msg = asl_new(ASL_TYPE_MSG);
	const char *buffer_hex = NULL;
	if (asl_msg != NULL) {
		asl_set(asl_msg, "os_log(3)", "TRUE");
		asl_set(asl_msg, "Subsystem", "(default)");
		asl_set(asl_msg, "Category", "(default)");

		uint32_t hex_len = (buffer == NULL || buffer_size == 0) ? 0
			: (buffer_size > OS_TRACE_MAX_HEX_BYTES ? OS_TRACE_MAX_HEX_BYTES : (uint32_t)buffer_size);
		buffer_hex = os_log_buffer_to_hex_string((const uint8_t *)buffer, hex_len);
		if (buffer_hex != NULL)
			asl_set(asl_msg, "HexBuffer", buffer_hex);
	}

	// Do not pass buffer to os_log_decode_buffer(): legacy os_trace packs raw scalar bytes without os_log item tags.
	if (log_type != OS_LOG_TYPE_DEBUG && os_log_stderr_enabled())
		os_log_echo_to_stderr((os_log_t)&_os_log_default, message);

	if (asl_msg != NULL) {
		asl_log(get_client(), asl_msg, log_type_to_asl_level(log_type), "%s", message);
		asl_release(asl_msg);
	}
	free((void *)buffer_hex);
	errno = saved_errno;
}
