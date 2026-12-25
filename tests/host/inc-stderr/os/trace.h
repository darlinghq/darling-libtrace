#pragma once
#include <stddef.h>
#include <stdint.h>
#include <xpc/xpc.h>

#define OS_TRACE_TYPE_RELEASE (1u << 0)
#define OS_TRACE_TYPE_DEBUG (1u << 1)
#define OS_TRACE_TYPE_INFO (1u << 2)
#define OS_TRACE_TYPE_ERROR ((1u << 6) | (1u << 0))
#define OS_TRACE_TYPE_FAULT ((1u << 7) | (1u << 6) | (1u << 0))

#ifdef __BLOCKS__
typedef void (^os_trace_payload_t)(xpc_object_t xdict);
#else
typedef void *os_trace_payload_t;
#endif

void _os_trace_with_buffer(void *dso, const char *message, uint8_t type, const void *buffer, size_t buffer_size, os_trace_payload_t payload);
