#ifndef PREMIUMIZE_H
#define PREMIUMIZE_H

#include "json.h"

#include <stddef.h>

#define PM_MAX_FILES 100

/* A file inside a Premiumize magnet, transfer folder, or directdl result. */
typedef struct {
    int id;
    long long size;
    char name[256];
    char link[1024];
    char item_id[96];
} pm_file_t;

/* Loads state_dir/premiumize.json and starts the background worker. Returns 0 on failure. */
int pm_init(const char *state_dir);

/* Stops the worker and saves pending jobs. */
void pm_stop(void);

/* Sends a magnet link or an http(s) hoster link (with optional password, never saved) to Premiumize.
 * Returns the job id, or 0 with err set. */
int pm_add(const char *link, const char *dir, int conns, const char *password, char *err, size_t errn);

/* Like pm_add, with explicit stream_mode (-1 = default setting, 0 = traditional disk, 1 = direct stream). */
int pm_add_mode(const char *link, const char *dir, int conns, const char *password, int stream_mode, char *err, size_t errn);

/* Like pm_add_mode, marking the job (and its handed-off disk download) as owned by Easy Setup. */
int pm_add_managed(const char *link, const char *dir, int conns, const char *password, int stream_mode, char *err, size_t errn);

/* Marks an existing Premiumize job as owned by Easy Setup (managed=1). */
void pm_set_managed(int id, int managed);

/* Uploads a raw .torrent file to Premiumize (POST /transfer/create multipart). Returns the job id, or 0 with err set. */
int pm_add_torrent_file(const char *name, const unsigned char *data, size_t len, const char *dir, int conns,
                        int stream_mode, char *err, size_t errn);

/* Validates key via GET /account/info and updates license/days/customer_id in settings. Returns 0 with err set. */
int pm_check_key(const char *key, char *err, size_t errn);

/* Appends live Premiumize hoster status JSON object {"live":bool,"up":[...],"down":[...]} (30 min cache). */
void pm_hosters_json(jb_t *b, int force_refresh);

/* Selects files ids[0..n) for a job waiting for file selection. Returns 0 with err set. */
int pm_pick(int id, const int *ids, int n, char *err, size_t errn);

/* Retries a failed Premiumize web link that asked for a password. Returns 0 with err set. */
int pm_retry_password(int id, const char *password, char *err, size_t errn);

/* Moves a failed Premiumize web link to a direct download without Premiumize. Returns 0 with err set. */
int pm_fallback_direct(int id, char *err, size_t errn);

/* Removes a job from the local list (stays in the Premiumize account). Returns 0 when not found. */
int pm_remove(int id);

/* 1 while a job is adding or waiting for Premiumize. */
int pm_is_active(void);

/* "premiumize":[...] for /api/state. */
void pm_json(jb_t *b);

/* Writes {"ok":true,"items":[...]} with the user's Premiumize root cloud folders and files. Returns 0 with err set. */
int pm_library_json(jb_t *b, char *err, size_t errn);

/* Queues a Premiumize library item (kind "folder" or "file") into streaming or disk downloads.
 * Returns how many files were added, or 0 with err set. */
int pm_library_download(const char *kind, const char *item_id, const char *dir, int conns, int stream_mode, char *err, size_t errn);

/* Deletes a cloud file, folder, or transfer (kind "file", "folder", or "transfer") from the Premiumize account. */
int pm_library_delete(const char *kind, const char *item_id, char *err, size_t errn);

/* For a sentinel URL produced by this module: asks Premiumize for a fresh download URL now.
 * Returns 1 with out set, -1 with err set on failure, 0 for any other URL. */
int pm_file_link(const char *url, char *out, size_t n, char *err, size_t errn);

/* Synchronously resolves a hoster link through Premiumize directdl into a direct CDN URL.
 * Returns 1 with out_url/out_size set, or 0 with err set. */
int pm_resolve_direct(const char *link, const char *password, char *out_url, size_t un, long long *out_size,
                      char *err, size_t errn);

/* Reads the status or handoff result (dl_id or used_stream) for Premiumize job id. Returns 1 if found. */
int pm_get_status(int id, char *state_out, size_t sn, int *dl_id_out, int *stream_out, char *err_out, size_t en);

#endif /* PREMIUMIZE_H */
