#ifndef PLATFORM_H
#define PLATFORM_H

#include <stddef.h>
#include <sys/types.h>

/* Returns the target console label (e.g. "PS5"). */
const char *platform_target(void);

/* Returns the payload state folder path on the target console. */
const char *platform_state_dir(void);

/* Writes the console firmware string (e.g. "14.42"), or "" off the console. */
void platform_firmware(char *out, size_t n);

/* Reads the process name for pid into out. Returns 1 if read. */
int platform_process_name(pid_t pid, char *out, size_t n);

/* Raises process credentials and logs firmware, pid, and privilege result. */
void platform_elevate_rights(void);

/* Prevents the console from entering rest mode while work is active. */
void platform_keep_awake(void);

#endif /* PLATFORM_H */
