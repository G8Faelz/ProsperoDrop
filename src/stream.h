#ifndef STREAM_H
#define STREAM_H

#include "json.h"

#include <stddef.h>

/* Starts the loopback HTTP streaming proxy on 127.0.0.1:port for direct PKG installs. Returns 1 on success. */
int stream_init(int port);

/* Stops any active stream, frees its RAM ring buffer, and closes the loopback listener. */
void stream_stop(void);

/* 1 when name ends with .pkg or .fpkg (case-insensitive); 0 for archives and other files. */
int stream_is_pkg_name(const char *name);

/* Starts streaming a direct or TorBox .pkg/.fpkg URL straight into sceAppInstUtilInstallByPackage.
 * Uses 1x console storage (64 MiB RAM prefetch ring, 0 bytes pre-saved to SSD). Returns 0 with err set. */
int stream_start(const char *url, const char *fallback_dir, const char *name, long long known_size, int conns,
                 char *err, size_t errn);

/* Cancels the active streaming install. Returns 0 when none is active. */
int stream_cancel(char *err, size_t errn);

/* Dismisses a finished, cancelled or failed stream card from /api/state. Returns 0 while active. */
int stream_clear(char *err, size_t errn);

/* Retries the last failed streaming install (refreshing TorBox link when applicable). Returns 0 with err set. */
int stream_retry(char *err, size_t errn);

/* Moves the current/failed stream URL to a regular disk download via dl_add(). Returns 0 with err set. */
int stream_fallback_disk(char *err, size_t errn);

/* 1 while a streaming install is probing or actively running. */
int stream_is_active(void);

/* "stream":null|{...} for /api/state. */
void stream_json(jb_t *b);

#endif /* STREAM_H */
