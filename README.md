# Libtrace
The library implementing os_log and friends.

## OS_ACTIVITY_DT_MODE

As on macOS, a process that has `OS_ACTIVITY_DT_MODE` in its environment (any value) gets every `os_log` message except debug messages printed to its stderr, as

    2026-12-02 14:00:00.123456+0100 program[pid:thread] [category] text

(no `[category]` for `OS_LOG_DEFAULT`). Darling's logging daemon is disabled, so without this nothing shows `os_log` output. The variable is read once per process, on the first message. The text is printed as the program logged it, with no redaction; it can contain user data, so redact it before pasting it into an issue or a chat. Writes go to stderr, so a closed stderr pipe can deliver SIGPIPE.
