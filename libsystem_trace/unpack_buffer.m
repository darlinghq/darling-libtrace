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

#include <ctype.h>
#include <errno.h>
#include "os_log_s.h"
#include "libtrace_assert.h"
#include "libsbuf.h"
#include <wchar.h>
#import <Foundation/NSString.h>
#import <objc/runtime.h>

// disable os_log privacy by default for debug builds
#ifndef OS_LOG_PRIVACY
	#ifdef NDEBUG
		#define OS_LOG_PRIVACY 1
	#else
		#define OS_LOG_PRIVACY 0
	#endif
#endif

static bool contains_attribute(char *allAttributes, char *desired) {
	if (strcmp(allAttributes, desired) == 0) return true;

	char *needle = strstr(allAttributes, desired);
	if (needle == NULL) return false;

	if (needle != allAttributes) {
		// The "if" check on the above line is to avoid underflowing the buffer,
		// in case the desired attribute is located at the very start of allAttributes.
		char *comma = needle - 1;
		if (*comma != ',') return false;
	}

	char *end = needle + strlen(desired);
	if (*end == '\0' || *end == ',') return true;

	return false;
}

typedef enum {
	privacy_setting_unset = 0,
	privacy_setting_private = 1,
	privacy_setting_public = 2
} privacy_setting_t;

OS_ENUM(os_log_buffer_item_type, uint8_t,
	os_log_buffer_item_type_scalar = 0,
	os_log_buffer_item_type_count,
	os_log_buffer_item_type_string,
	os_log_buffer_item_type_pointer,
	os_log_buffer_item_type_objc,
	os_log_buffer_item_type_wide_string,
	os_log_buffer_item_type_errno,
);

static bool readScalar(const void* buffer, uint8_t length, uint64_t* outScalar) {
	if (length == 1) {
		uint8_t v = 0;
		memcpy(&v, buffer, sizeof(v));
		*outScalar = v;
	} else if (length == 2) {
		uint16_t v = 0;
		memcpy(&v, buffer, sizeof(v));
		*outScalar = v;
	} else if (length == 4) {
		uint32_t v = 0;
		memcpy(&v, buffer, sizeof(v));
		*outScalar = v;
	} else if (length == 8) {
		uint64_t v = 0;
		memcpy(&v, buffer, sizeof(v));
		*outScalar = v;
	} else {
		return false;
	}
	return true;
}

static bool readBufferItemHeader(
	const uint8_t *buffer,
	uint32_t bufferSize,
	uint32_t *bufferIndex,
	os_log_buffer_item_type_t *outType,
	privacy_setting_t *outPrivacy,
	uint8_t *outSize
) {
	if (bufferSize - *bufferIndex < 2) {
		return false;
	}

	uint8_t header = buffer[*bufferIndex];
	uint8_t size = buffer[*bufferIndex + 1];
	*bufferIndex += 2;

	if (bufferSize - *bufferIndex < size) {
		return false;
	}

	*outType = (os_log_buffer_item_type_t)(header >> 4);
	*outPrivacy = (privacy_setting_t)(header & 0x0f);
	*outSize = size;
	return true;
}

static bool consumeCountItems(
	const uint8_t *buffer,
	uint32_t bufferSize,
	uint32_t *bufferIndex,
	os_log_buffer_item_type_t *itemType,
	privacy_setting_t *privacy,
	uint8_t *itemSize,
	uint64_t *outMaxLength
) {
	while (*itemType == os_log_buffer_item_type_count) {
		libtrace_assert(readScalar(&buffer[*bufferIndex], *itemSize, outMaxLength), "failed to read maximum string length from buffer");
		*bufferIndex += *itemSize;
		if (!readBufferItemHeader(buffer, bufferSize, bufferIndex, itemType, privacy, itemSize)) {
			return false;
		}
	}
	return true;
}

static bool readExpectedScalar(
	const uint8_t *buffer,
	uint32_t *bufferIndex,
	os_log_buffer_item_type_t itemType,
	uint8_t itemSize,
	uint8_t requiredSize,
	bool allowCharPromotion,
	uint64_t *outValue,
	char **formattedArgument,
	bool *formattedArgumentNeedsFree
) {
	bool sizeOk = true;
	if (allowCharPromotion) {
		sizeOk = (itemSize == 1 || itemSize == sizeof(int));
	} else if (requiredSize != 0) {
		sizeOk = (itemSize == requiredSize);
	}

	if (itemType == os_log_buffer_item_type_scalar && sizeOk && readScalar(&buffer[*bufferIndex], itemSize, outValue)) {
		*bufferIndex += itemSize;
		return true;
	}

	libtrace_assert(itemType == os_log_buffer_item_type_scalar, "expected buffer item to be a scalar");
	if (allowCharPromotion) {
		libtrace_assert(sizeOk, "expected item size to be 1 or sizeof(int)");
	} else if (requiredSize != 0) {
		libtrace_assert(sizeOk, "unexpected scalar item size %u", itemSize);
	} else {
		libtrace_assert(itemSize == 1 || itemSize == 2 || itemSize == 4 || itemSize == 8, "failed to read scalar from buffer");
	}
	*bufferIndex += itemSize;
	*formattedArgument = "<invalid>";
	*formattedArgumentNeedsFree = false;
	return false;
}

__XNU_PRIVATE_EXTERN
char *os_log_decode_buffer(const char *formatString, uint8_t *buffer, uint32_t bufferSize) {
	if (formatString == NULL) {
		return strdup("");
	}

	uint32_t bufferIndex = 0;
	uint8_t argsSeen = 0;
	uint8_t argCount = 0;

	if (buffer == NULL || bufferSize < 2) {
		bufferSize = 0;
	} else {
		// uint8_t summaryByte = buffer[bufferIndex]; // not actually used, hence commented out
		bufferIndex++;
		argCount = buffer[bufferIndex];
		bufferIndex++;
	}

	struct sbuf *sbuf = sbuf_new_auto();
	size_t formatIndex = 0;

	while (formatString[formatIndex] != '\0') {
		if (formatString[formatIndex] != '%') {
			sbuf_putc(sbuf, formatString[formatIndex]);
			formatIndex++;
			continue;
		}

		libtrace_assert(formatString[formatIndex] == '%', "next char not % (this shouldn't happen)");
		formatIndex++;

		if (formatString[formatIndex] == '%') {
			sbuf_putc(sbuf, '%');
			formatIndex++;
			continue;
		}
		if (formatString[formatIndex] == '\0') {
			sbuf_putc(sbuf, '%');
			break;
		}

		if (formatString[formatIndex] == '{') {
			// just skip it; the buffer will tell us if it's public or private or unspecified
			const char* close = strchr(formatString + formatIndex, '}');
			libtrace_assert(close != NULL, "unterminated {} privacy annotation in os_log format");
			if (close == NULL) {
				break;
			}
			formatIndex = (size_t)(close - formatString) + 1;
		}

		bool seenDot = false;
		bool hasWidthStar = false;
		bool hasPrecStar = false;
		// skip these, for now
		// TODO: implement these
		while (
			formatString[formatIndex] == '-'    ||
			formatString[formatIndex] == '+'    ||
			formatString[formatIndex] == ' '    ||
			formatString[formatIndex] == '#'    ||
			formatString[formatIndex] == '0'    ||
			formatString[formatIndex] == '.'    ||
			formatString[formatIndex] == '*'    ||
			isdigit((unsigned char)formatString[formatIndex])
		) {
			if (formatString[formatIndex] == '.') {
				seenDot = true;
			} else if (formatString[formatIndex] == '*') {
				if (seenDot) {
					hasPrecStar = true;
				} else {
					hasWidthStar = true;
				}
			}
			formatIndex++;
		}

		// skip the length specifiers (the buffer already includes this information)
		if (formatString[formatIndex] == 'h') {
			++formatIndex;
			if (formatString[formatIndex] == 'h') {
				++formatIndex;
			}
		} else if (formatString[formatIndex] == 'l') {
			++formatIndex;
			if (formatString[formatIndex] == 'l') {
				++formatIndex;
			}
		} else if (formatString[formatIndex] == 'j') {
			++formatIndex;
		} else if (formatString[formatIndex] == 'z') {
			++formatIndex;
		} else if (formatString[formatIndex] == 't') {
			++formatIndex;
		} else if (formatString[formatIndex] == 'L') {
			++formatIndex;
		} else if (formatString[formatIndex] == 'q') {
			++formatIndex;
		}

		if (formatString[formatIndex] == '\0') {
			break;
		}

		os_log_buffer_item_type_t itemType = 0;
		privacy_setting_t privacy = privacy_setting_unset;
		uint8_t itemSize = 0;
		if (!readBufferItemHeader(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize)) {
			break;
		}

		libtrace_assert(argsSeen < argCount, "Too many format specifiers in os_log string (expected %d)", argCount);

		if (hasWidthStar && (itemType == os_log_buffer_item_type_scalar || itemType == os_log_buffer_item_type_count)) {
			bufferIndex += itemSize;
			if (!readBufferItemHeader(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize)) {
				break;
			}
		}

		uint64_t maxLength = SIZE_MAX;
		if (hasPrecStar && formatString[formatIndex] != 'P') {
			if (itemType == os_log_buffer_item_type_count || itemType == os_log_buffer_item_type_scalar) {
				if (formatString[formatIndex] == 's' || formatString[formatIndex] == 'S') {
					libtrace_assert(readScalar(&buffer[bufferIndex], itemSize, &maxLength), "failed to read maximum string length from buffer");
				}
				bufferIndex += itemSize;
				if (!readBufferItemHeader(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize)) {
					break;
				}
			}
		}

		char* formattedArgument = NULL;
		bool formattedArgumentNeedsFree = true;
		size_t formattedArgumentLength = SIZE_MAX;

		if (formatString[formatIndex] == 's') {
			uint64_t pointer = 0;

			if (!consumeCountItems(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize, &maxLength)) {
				break;
			}

			if (itemType == os_log_buffer_item_type_string && itemSize == sizeof(const char*) && readScalar(&buffer[bufferIndex], itemSize, &pointer)) {
				bufferIndex += itemSize;
				formattedArgument = (char*)(uintptr_t)pointer;
				formattedArgumentNeedsFree = false;
				formattedArgumentLength = maxLength > SIZE_MAX ? SIZE_MAX : (size_t)maxLength;
			} else {
				libtrace_assert(itemType == os_log_buffer_item_type_string, "expected buffer item to be a string");
				libtrace_assert(itemSize == sizeof(const char*), "expected pointer size to match platform pointer length");
				bufferIndex += itemSize;
				formattedArgument = "<invalid>";
				formattedArgumentNeedsFree = false;
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_private;
		} else if (formatString[formatIndex] == 'S') {
			uint64_t pointer = 0;
			const wchar_t* wideArgument = NULL;
			mbstate_t state = {0};

			if (!consumeCountItems(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize, &maxLength)) {
				break;
			}

			bool validWideType = (itemType == os_log_buffer_item_type_wide_string || itemType == os_log_buffer_item_type_string);
			if (validWideType && itemSize == sizeof(const wchar_t*) && readScalar(&buffer[bufferIndex], itemSize, &pointer)) {
				bufferIndex += itemSize;

				// technically, this is wrong; the output string will be a multi-byte string of whatever locale the system is currently using
				// but we're kinda stuck with it because the input string *does* need to be in the current locale :/
				// i wonder how Apple handles these in their libtrace...

				/* A NULL wide string prints "(null)" through the guard after this chain, like %s. */
				if (pointer == 0) {
					formattedArgumentNeedsFree = false;
					formattedArgumentLength = maxLength > SIZE_MAX ? SIZE_MAX : (size_t)maxLength;
				} else {
					bool hasMaxWchars = (maxLength <= (uint64_t)PTRDIFF_MAX);
					size_t maxWchars = hasMaxWchars ? (size_t)maxLength : 0;
					wideArgument = (const wchar_t*)(uintptr_t)pointer;
					formattedArgumentLength = hasMaxWchars
						? wcsnrtombs(NULL, &wideArgument, maxWchars, 0, &state)
						: wcsrtombs(NULL, &wideArgument, 0, &state);
					libtrace_assert(formattedArgumentLength != (size_t)-1, "wide character string argument cannot be converted to multi-byte string");
					if (formattedArgumentLength == (size_t)-1) {
						formattedArgument = "<invalid>";
						formattedArgumentNeedsFree = false;
						formattedArgumentLength = SIZE_MAX;
					} else {
						formattedArgument = calloc(formattedArgumentLength + 1, sizeof(char));
						if (formattedArgument != NULL) {
							memset(&state, 0, sizeof(state));
							wideArgument = (const wchar_t*)(uintptr_t)pointer;
							size_t converted = hasMaxWchars
								? wcsnrtombs(formattedArgument, &wideArgument, maxWchars, formattedArgumentLength, &state)
								: wcsrtombs(formattedArgument, &wideArgument, formattedArgumentLength + 1, &state);
							libtrace_assert(converted == formattedArgumentLength, "wide character string argument cannot be converted to multi-byte string");
						} else {
							formattedArgumentNeedsFree = false;
							formattedArgumentLength = SIZE_MAX;
						}
					}
				}
			} else {
				libtrace_assert(validWideType, "expected buffer item to be a string");
				libtrace_assert(itemSize == sizeof(const wchar_t*), "expected pointer size to match platform pointer length");
				bufferIndex += itemSize;
				formattedArgument = "<invalid>";
				formattedArgumentNeedsFree = false;
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_private;
		} else if (formatString[formatIndex] == 'P') {
			uint64_t length = 0;
			uint64_t pointer = 0;

			if (itemType == os_log_buffer_item_type_count) {
				bool lengthOk = readScalar(&buffer[bufferIndex], itemSize, &length);
				libtrace_assert(lengthOk, "failed to read maximum data length from buffer");
				bufferIndex += itemSize;
				if (!readBufferItemHeader(buffer, bufferSize, &bufferIndex, &itemType, &privacy, &itemSize)) {
					break;
				}
				if (lengthOk && itemType == os_log_buffer_item_type_pointer && itemSize == sizeof(const void*) && readScalar(&buffer[bufferIndex], itemSize, &pointer)) {
					bufferIndex += itemSize;

					/* A NULL pointer with a non-zero length prints "(null)" through the guard after this chain. */
					if (pointer != 0 || length == 0) {
						struct sbuf *dataHex = sbuf_new_auto();
						sbuf_putc(dataHex, '<');

						for (uint64_t i = 0; i < length; i++) {
							sbuf_printf(dataHex, "%02x", ((const uint8_t*)(uintptr_t)pointer)[i]);
						}

						sbuf_putc(dataHex, '>');
						formattedArgument = strdup(sbuf_data(dataHex));
						sbuf_delete(dataHex);
					}
				} else {
					libtrace_assert(itemType == os_log_buffer_item_type_pointer, "expected buffer item to be a pointer");
					libtrace_assert(itemSize == sizeof(const void*), "expected pointer size to match platform pointer length");
					bufferIndex += itemSize;
					formattedArgument = "<invalid>";
					formattedArgumentNeedsFree = false;
				}
			} else {
				libtrace_assert(itemType == os_log_buffer_item_type_count, "expected buffer item to be a count");
				bufferIndex += itemSize;
				formattedArgument = "<invalid>";
				formattedArgumentNeedsFree = false;
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_private;
		} else if (formatString[formatIndex] == '@') {
			uint64_t integer = 0;
			id object = nil;
			NSString* description = nil;

			if (itemType == os_log_buffer_item_type_objc && itemSize == sizeof(id) && readScalar(&buffer[bufferIndex], itemSize, &integer)) {
				bufferIndex += itemSize;
				object = (id)(uintptr_t)integer;

				/* A nil object prints "(null)" through the guard after this chain. */
				if (object != nil) @autoreleasepool {
					description = [object description];
					const char* descriptionUTF8 = description ? description.UTF8String : NULL;

					/* UTF8String is NULL for a string that cannot be converted; strdup(NULL) would crash. */
					if (descriptionUTF8) {
						formattedArgument = strdup(descriptionUTF8);
					} else {
						if (asprintf(&formattedArgument, "<%s: %p>", object_getClassName(object), object) < 0) {
							formattedArgument = NULL;
						}
					}
				}
			} else {
				libtrace_assert(itemType == os_log_buffer_item_type_objc, "expected buffer item to be an object pointer");
				libtrace_assert(itemSize == sizeof(id), "expected pointer size to match platform pointer length");
				bufferIndex += itemSize;
				formattedArgument = "<invalid>";
				formattedArgumentNeedsFree = false;
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_private;
		} else if (formatString[formatIndex] == 'm') {
			if (itemType == os_log_buffer_item_type_errno && itemSize == 0) {
				formattedArgument = strdup(strerror(errno));
			} else {
				libtrace_assert(itemType == os_log_buffer_item_type_errno, "expected buffer item to be a request for errno");
				libtrace_assert(itemSize == 0, "expected item size to be 0");
				bufferIndex += itemSize;
				formattedArgument = "<invalid>";
				formattedArgumentNeedsFree = false;
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_public;
		} else if (formatString[formatIndex] == 'c') {
			uint64_t integer = 0;

			if (readExpectedScalar(buffer, &bufferIndex, itemType, itemSize, 0, true, &integer, &formattedArgument, &formattedArgumentNeedsFree)) {
				if (asprintf(&formattedArgument, "%c", (char)integer) < 0) {
					formattedArgument = NULL;
				}
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_public;
		} else if (formatString[formatIndex] == 'd' || formatString[formatIndex] == 'i') {
			uint64_t integer = 0;

			if (readExpectedScalar(buffer, &bufferIndex, itemType, itemSize, 0, false, &integer, &formattedArgument, &formattedArgumentNeedsFree)) {
				if (asprintf(&formattedArgument, "%lld", (long long)(int64_t)integer) < 0) {
					formattedArgument = NULL;
				}
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_public;
		} else if (formatString[formatIndex] == 'u' || formatString[formatIndex] == 'o' || formatString[formatIndex] == 'x' || formatString[formatIndex] == 'X') {
			uint64_t integer = 0;
			char format[] = { '%', 'l', 'l', formatString[formatIndex], '\0' };

			if (readExpectedScalar(buffer, &bufferIndex, itemType, itemSize, 0, false, &integer, &formattedArgument, &formattedArgumentNeedsFree)) {
				if (asprintf(&formattedArgument, format, (unsigned long long)integer) < 0) {
					formattedArgument = NULL;
				}
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_public;
		} else if (formatString[formatIndex] == 'p') {
			uint64_t integer = 0;

			if (readExpectedScalar(buffer, &bufferIndex, itemType, itemSize, sizeof(void*), false, &integer, &formattedArgument, &formattedArgumentNeedsFree)) {
				if (asprintf(&formattedArgument, "%p", (void*)(uintptr_t)integer) < 0) {
					formattedArgument = NULL;
				}
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_private;
		} else if (formatString[formatIndex] == 'f' || formatString[formatIndex] == 'F' || formatString[formatIndex] == 'e' || formatString[formatIndex] == 'E' || formatString[formatIndex] == 'g' || formatString[formatIndex] == 'G' || formatString[formatIndex] == 'a' || formatString[formatIndex] == 'A') {
			uint64_t raw = 0;
			double decimal = 0.0;
			char format[] = { '%', formatString[formatIndex], '\0' };

			if (readExpectedScalar(buffer, &bufferIndex, itemType, itemSize, sizeof(double), false, &raw, &formattedArgument, &formattedArgumentNeedsFree)) {
				memcpy(&decimal, &raw, sizeof(decimal));
				if (asprintf(&formattedArgument, format, decimal) < 0) {
					formattedArgument = NULL;
				}
			}

			if (privacy == privacy_setting_unset) privacy = privacy_setting_public;
		} else {
			if (asprintf(&formattedArgument, "<missing formatter for %%%c>", formatString[formatIndex]) < 0) {
				formattedArgument = NULL;
			}

			// skip the item in the buffer
			bufferIndex += itemSize;

			libtrace_assert(false, "Unknown format argument %%%c in os_log() call", formatString[formatIndex]);
		}

		++formatIndex;

		/* Never strnlen(NULL): a NULL %s pointer, or a failed asprintf/strdup above, prints "(null)". */
		if (formattedArgument == NULL) {
			formattedArgument = "(null)";
			formattedArgumentNeedsFree = false;
		}
		formattedArgumentLength = strnlen(formattedArgument, formattedArgumentLength);

#if OS_LOG_PRIVACY
		if (privacy == privacy_setting_public) {
#endif
			sbuf_bcat(sbuf, formattedArgument, formattedArgumentLength * sizeof(char));
#if OS_LOG_PRIVACY
		} else {
			sbuf_cat(sbuf, "<private>");
		}
#endif

		if (formattedArgumentNeedsFree) {
			free(formattedArgument);
		}

		argsSeen++;
	}

	char *retval = strdup(sbuf_data(sbuf));
	sbuf_delete(sbuf);
	return retval;
}

__XNU_PRIVATE_EXTERN
const char *os_log_buffer_to_hex_string(const uint8_t *buffer, uint32_t buffer_size) {
	static const char digits[] = "0123456789ABCDEF";
	char *retval = malloc((size_t)buffer_size * 2 + 1);
	if (retval == NULL) return NULL;

	char *out = retval;
	for (uint32_t i = 0; i < buffer_size; i++) {
		*out++ = digits[buffer[i] >> 4];
		*out++ = digits[buffer[i] & 0xf];
	}
	*out = '\0';
	return retval;
}
