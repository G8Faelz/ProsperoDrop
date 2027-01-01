#ifndef STREAM_H
#define STREAM_H

#include "json.h"

#include <stddef.h>

/* Starts the loopback HTTP streaming proxy on 127.0.0.1:port and restores any paused stream from state_dir. Returns 1 on success. */
int stream_init(int port, const char *state_dir);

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

/* Pauses the active streaming install, releasing RAM and saving state for later resume. Returns 0 with err set. */
int stream_pause(char *err, size_t errn);

/* Resumes a paused streaming install using the same loopback stream ID and a fresh upstream link. Returns 0 with err set. */
int stream_resume(char *err, size_t errn);

/* Dismisses a finished, cancelled or failed stream card from /api/state. Returns 0 while active. */
int stream_clear(char *err, size_t errn);

/* Retries the last failed streaming install (refreshing TorBox link when applicable). Returns 0 with err set. */
int stream_retry(char *err, size_t errn);

/* Moves the current/failed stream URL to a regular disk download via dl_add(). Returns 0 with err set. */
int stream_fallback_disk(char *err, size_t errn);

/* 1 while a streaming install is probing or actively running. */
int stream_is_active(void);

/* Reads the current stream state ("none", "probing", "streaming", "paused", "done", "failed", "cancelled") and error. */
int stream_get_status(char *state_out, size_t sn, char *err_out, size_t en);

/* "stream":null|{...} for /api/state. */
void stream_json(jb_t *b);

/* Attaches torrent metadata (is_torrent, seeds, peers) to the current stream when started from a torrent/magnet. */
void stream_set_torrent_meta(int is_torrent, int seeds, int peers);

/* Remembers the most recent raw hoster link and optional password submitted for streaming so live provider switch works standalone. */
void stream_remember_last_link(const char *raw_link, const char *password);

/* Adjusts connection count live on an active or paused stream (0 = Auto, 1..32 = manual). Returns 1 on success. */
int stream_set_conns(int conns);

/* Hot-swaps the upstream Debrid/direct provider on an active or paused stream without interrupting the PS5 installer. */
int stream_switch_provider(const char *target_provider, const char *raw_link, const char *password, char *err, size_t errn);

/* Starts a 1x Direct Streaming install fed over LAN by the user's PC/Mobile browser. Returns stream id > 0 or 0. */
int stream_start_local(const char *name, long long size, const char *title_id, int workers, char *err, size_t errn);

/* Long-polls (up to wait_ms, 0 = instant peek) for the next 1..max_chunks contiguous byte range [start..end].
 * Returns 1 with *req_out != 0 (work ready), 0 with *done_out=1 (stream finished/stopped), or 0 with *done_out=0 (wait). */
int stream_local_next(int stream_id, int max_chunks, int wait_ms, int *req_out, long long *start_out, long long *end_out, int *done_out);

/* Immediately frees any unfilled slots/metadata assigned to req_id so a dropped LAN request never stalls the ring. */
void stream_local_release(int stream_id, int req_id);

/* Feeds raw bytes received from the browser for a local LAN stream request. Returns 1 on success. */
int stream_local_feed(int stream_id, int req_id, long long start, long long end, const unsigned char *data, size_t len, char *err, size_t errn);

#endif /* STREAM_H */
