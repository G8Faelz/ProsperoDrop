#ifndef UPLOAD_H
#define UPLOAD_H

#include "json.h"

#include <stddef.h>

/* Initializes the upload session manager and async transfer worker pool. */
void upload_init_module(void);

/* Stops the async transfer worker pool and closes any open upload file descriptor. */
void upload_stop_module(void);

/* Handles POST /api/upload/init: validates allowed dir/rel_path, checks space, creates or resumes .part. */
int upload_init(const char *body, jb_t *b, char *err, size_t errn);

/* Handles POST /api/upload/finish: renames .part -> final and optionally queues PKG install or extraction. */
int upload_finish(const char *body, jb_t *b, char *err, size_t errn);

/* Cancels an active or paused upload and removes its .part file. */
int upload_cancel(int id, char *err, size_t errn);

/* Hands off /api/upload/chunk, /api/local-stream/next, or /api/local-stream/chunk to a worker thread.
 * Returns 1 if the worker took ownership of fd (caller must NOT close fd); 0 if caller should reply/close. */
int upload_handle_async(int fd, const char *method, const char *target, const char *query,
                        const unsigned char *pre, size_t pre_len, size_t content_len);

/* Emits "upload":null|{...} for /api/state. */
void upload_json(jb_t *b);

/* 1 while a disk upload session is open. */
int upload_is_active(void);

/* 1 when path overlaps an active upload's .part or final destination. */
int upload_busy_path(const char *path);

#endif /* UPLOAD_H */
