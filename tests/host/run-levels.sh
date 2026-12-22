#!/bin/sh
# Builds libsystem_trace/os_log.c against stub headers with counting ASL stubs and runs os-log-levels.c once per
# OS_ACTIVITY_MODE / OS_ACTIVITY_DT_MODE combination. Needs clang; no Darling build.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root="$here/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
inc="-I $here/inc-stderr -I $here/inc -I $root/libsystem_trace"
common="-w -g -fblocks -fsanitize=address -include $here/inc-stderr/darwin-stubs.h"
clang $common -include stdlib.h -include string.h $inc -c "$root/libsystem_trace/os_log.c" -o "$tmp/log.o"
clang $common -I "$here/inc-stderr" -I "$root/libsystem_trace" -c "$here/os-log-levels.c" -o "$tmp/test.o"
clang $common -DOS_EXPORT= $inc -c "$root/libsystem_trace/os_log_spi.c" -o "$tmp/spi.o"
clang -fsanitize=address "$tmp/log.o" "$tmp/spi.o" "$tmp/test.o" -o "$tmp/test" -lpthread
ulimit -c 0
# the echo mode prints a line per info message on stderr; keep it unless the run fails
t() { "$tmp/test" "$@" 2>"$tmp/err" || { cat "$tmp/err"; exit 1; }; }
for mode in "" info debug disable bogus; do
	t "$mode" ""
done
t "" 1
t debug 1
