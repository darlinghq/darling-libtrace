// Regression test for _os_activity_start and os_activity_end under ARC:
// _os_activity_start returns an os_activity_t (an OS_os_activity object without
// OS_OBJECT_RETURNS_RETAINED), so ARC callers call objc_retain on the return
// value. Previously _os_activity_start was a void stub whose register held the
// unimplemented-stub C string pointer, causing SIGSEGV in objc_retain.
//   clang -fobjc-arc -framework Foundation -o /tmp/os-activity-start tests/os-activity-start.m
// Exits non-zero on failure.
#import <Foundation/Foundation.h>
#include <mach-o/ldsyms.h>
#include <os/activity.h>
#include <stdio.h>

static int fail;

static void report(BOOL ok, const char *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		fail = 1;
}

int main(void)
{
	@autoreleasepool {
		Class actClass = NSClassFromString(@"OS_os_activity");
		report(actClass != Nil, "OS_os_activity class is registered");

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		// Under ARC, assigning the return value of _os_activity_start triggers objc_retain.
		@autoreleasepool {
			os_activity_t started = _os_activity_start(&__dso_handle, "test-start", OS_ACTIVITY_FLAG_DEFAULT);
			report(started != NULL, "_os_activity_start returns non-NULL os_activity_t");
			report(started != OS_ACTIVITY_NONE, "_os_activity_start result is distinct from OS_ACTIVITY_NONE");
			report(started != OS_ACTIVITY_CURRENT, "_os_activity_start result is distinct from OS_ACTIVITY_CURRENT");
			if (actClass != Nil && started != NULL) {
				report([(id)started isKindOfClass: actClass],
				       "_os_activity_start returns an OS_os_activity instance");
			}

			os_activity_end(started);
			report(YES, "os_activity_end succeeds without crashing");
		}

		// Repeat across an ARC release boundary to verify repeated start/end reuse.
		os_activity_t second = _os_activity_start(&__dso_handle, "test-start-2", OS_ACTIVITY_FLAG_DEFAULT);
		report(second != NULL, "second _os_activity_start returns non-NULL os_activity_t");
		if (actClass != Nil && second != NULL) {
			report([(id)second isKindOfClass: actClass],
			       "second _os_activity_start returns an OS_os_activity instance");
		}
		os_activity_end(second);
		report(YES, "second os_activity_end succeeds without crashing");
#pragma clang diagnostic pop

		os_activity_t created = _os_activity_create(&__dso_handle, "test-create",
		                                            OS_ACTIVITY_CURRENT, OS_ACTIVITY_FLAG_DEFAULT);
		report(created != NULL, "_os_activity_create returns non-NULL os_activity_t");
		if (actClass != Nil && created != NULL) {
			report([(id)created isKindOfClass: actClass],
			       "_os_activity_create returns an OS_os_activity instance");
		}
	}
	return fail;
}
