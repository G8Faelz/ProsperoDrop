#include "upload.h"
#include "extract.h"
#include "fs.h"
#include "log.h"
#include "pkg.h"
#include "stream.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define UP_MAX_WORKERS   8
#define UP_IO_BUF        (64 * 1024)
#define UP_STREAM_MAX    (4 * 1024 * 1024 + 4096)
#define UP_ROOM_MARGIN   (64LL * 1024 * 1024)

typedef struct {
    int id;
    int active;
    int fd;
    char dir[FS_PATH_MAX];
    char name[256];
    char final_path[FS_PATH_MAX];
    char part_path[FS_PATH_MAX + 16];
    char meta_path[FS_PATH_MAX + 24];
    long long total;
    long long got;
    long long spd_bytes;
    long long spd_t;
    long long last_act_ms;
    double speed;
    int next_id;
} up_sess_t;

typedef struct {
    int used;
    int done;
    int started;
    int fd;
    char method[8];
    char target[64];
    char query[256];
    unsigned char *pre;
    size_t pre_len;
    size_t content_len;
    pthread_t th;
} up_worker_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_write_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_workers_lock = PTHREAD_MUTEX_INITIALIZER;
static up_sess_t g_up;
static up_worker_t g_workers[UP_MAX_WORKERS];
static int g_running;
static int g_write_fd = -1;
static int g_write_id = 0;

static int query_param(const char *query, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    for (const char *p = query; p && *p;) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            p += klen + 1;
            size_t o = 0;
            while (*p && *p != '&' && o + 1 < cap) {
                if (*p == '%' && p[1] && p[2]) {
                    char hex[3] = { p[1], p[2], 0 };
                    out[o++] = (char)strtol(hex, NULL, 16);
                    p += 3;
                } else {
                    out[o++] = *p == '+' ? ' ' : *p;
                    p++;
                }
            }
            out[o] = 0;
            return 1;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return 0;
}

static int send_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t w = send(fd, p, len, 0);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 0;
        p += w;
        len -= (size_t)w;
    }
    return 1;
}

static void send_json(int fd, int code, const char *json)
{
    char hdr[256];
    const char *txt = code == 200 ? "OK" : code == 409 ? "Conflict" : "Bad Request";
    size_t len = strlen(json);
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, txt, len);
    if (n > 0) send_all(fd, hdr, (size_t)n);
    if (len > 0) send_all(fd, json, len);
}

static void send_err(int fd, int code, const char *msg)
{
    jb_t b;
    jb_init(&b);
    jb_printf(&b, "{\"ok\":false,\"error\":");
    jb_str(&b, msg && msg[0] ? msg : "upload error");
    jb_printf(&b, "}");
    send_json(fd, code, b.failed ? "{\"ok\":false,\"error\":\"oom\"}" : b.buf);
    jb_free(&b);
}

static int has_ext_ci(const char *s, const char *ext)
{
    if (!s || !ext) return 0;
    size_t sl = strlen(s), el = strlen(ext);
    return sl >= el && !strcasecmp(s + sl - el, ext);
}

static int is_pkg_name(const char *s)
{
    return has_ext_ci(s, ".pkg") || has_ext_ci(s, ".fpkg");
}

static void close_locked(void)
{
    pthread_mutex_lock(&g_write_lock);
    if (g_up.fd >= 0) {
        close(g_up.fd);
        g_up.fd = -1;
    }
    g_write_fd = -1;
    g_write_id = 0;
    pthread_mutex_unlock(&g_write_lock);
    g_up.active = 0;
    g_up.speed = 0;
}

static void cleanup_part_and_empty_dirs(const char *part_path, const char *meta_path, const char *base_dir)
{
    if (part_path && part_path[0]) unlink(part_path);
    if (meta_path && meta_path[0]) unlink(meta_path);
    if (!part_path || !part_path[0] || !base_dir || !base_dir[0]) return;
    char cur[FS_PATH_MAX + 24];
    size_t blen = strlen(base_dir);
    snprintf(cur, sizeof(cur), "%s", part_path);
    for (;;) {
        char *sl = strrchr(cur, '/');
        if (!sl || sl == cur) break;
        *sl = 0;
        if (strlen(cur) <= blen || strncmp(cur, base_dir, blen) != 0) break;
        if (rmdir(cur) != 0) break;
    }
}

/* Safely builds base_dir + optional rel_path (creating nested directories inside base_dir only).
 * Rejects any empty component, "." or ".." traversal. */
static int build_safe_dest(const char *base_dir, const char *rel_path, const char *name,
                           char *out, size_t out_n, char *clean_name_out, size_t cn, char *err, size_t errn)
{
    char cur[FS_PATH_MAX];
    size_t o = (size_t)snprintf(cur, sizeof(cur), "%s", base_dir);
    if (rel_path && rel_path[0]) {
        const char *p = rel_path;
        while (*p) {
            while (*p == '/' || *p == '\\') p++;
            if (!*p) break;
            size_t len = strcspn(p, "/\\");
            char seg[256], clean[256];
            if (len == 0 || len >= sizeof(seg)) {
                snprintf(err, errn, "invalid relative path");
                return 0;
            }
            memcpy(seg, p, len);
            seg[len] = 0;
            if (!strcmp(seg, ".") || !strcmp(seg, "..")) {
                snprintf(err, errn, "relative path cannot contain .. or .");
                return 0;
            }
            fs_clean_name(seg, clean, sizeof(clean));
            if (!clean[0] || !strcmp(clean, ".") || !strcmp(clean, "..")) {
                snprintf(err, errn, "invalid folder or file name");
                return 0;
            }
            p += len;
            const char *q = p;
            while (*q == '/' || *q == '\\') q++;
            int is_last = (*q == 0);
            int k = snprintf(cur + o, sizeof(cur) - o, "/%s", clean);
            if (k < 0 || o + (size_t)k >= FS_PATH_MAX - 32) {
                snprintf(err, errn, "destination path is too long");
                return 0;
            }
            o += (size_t)k;
            if (!is_last) {
                if (mkdir(cur, 0777) != 0 && errno != EEXIST) {
                    snprintf(err, errn, "cannot create subfolder: %s", strerror(errno));
                    return 0;
                }
            } else if (clean_name_out && cn) {
                snprintf(clean_name_out, cn, "%s", clean);
            }
        }
        if (o + 32 >= out_n) {
            snprintf(err, errn, "destination path is too long");
            return 0;
        }
        snprintf(out, out_n, "%s", cur);
        return 1;
    }

    char clean[256];
    if (!name || !name[0]) {
        snprintf(err, errn, "filename is required");
        return 0;
    }
    fs_clean_name(name, clean, sizeof(clean));
    if (!clean[0] || !strcmp(clean, ".") || !strcmp(clean, "..")) {
        snprintf(err, errn, "invalid filename");
        return 0;
    }
    int k = snprintf(out, out_n, "%s/%s", base_dir, clean);
    if (k < 0 || (size_t)k >= out_n - 32) {
        snprintf(err, errn, "destination path is too long");
        return 0;
    }
    if (clean_name_out && cn) snprintf(clean_name_out, cn, "%s", clean);
    return 1;
}

static long long read_meta_size(const char *meta_path)
{
    FILE *f = fopen(meta_path, "rb");
    if (!f) return -1;
    char buf[64] = "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return -1;
    return strtoll(buf, NULL, 10);
}

static void write_meta_size(const char *meta_path, long long sz)
{
    FILE *f = fopen(meta_path, "wb");
    if (!f) return;
    fprintf(f, "%lld\n", sz);
    fclose(f);
}

int upload_init(const char *body, jb_t *b, char *err, size_t errn)
{
    typedef struct {
        char dir[FS_PATH_MAX];
        char resolved[FS_PATH_MAX];
        char name[256];
        char rel[FS_PATH_MAX];
        char final_path[FS_PATH_MAX];
        char clean_name[256];
        char stale_part[FS_PATH_MAX + 16];
        char stale_meta[FS_PATH_MAX + 24];
        char stale_dir[FS_PATH_MAX];
        char part_path[FS_PATH_MAX + 16];
        char meta_path[FS_PATH_MAX + 24];
    } up_init_buf_t;
    up_init_buf_t *pb = calloc(1, sizeof(*pb));
    if (!pb) {
        snprintf(err, errn, "out of memory");
        return 0;
    }
    char *dir = pb->dir, *resolved = pb->resolved, *name = pb->name, *rel = pb->rel;
    char *final_path = pb->final_path, *clean_name = pb->clean_name;
    char *stale_part = pb->stale_part, *stale_meta = pb->stale_meta, *stale_dir = pb->stale_dir;
    char *part_path = pb->part_path, *meta_path = pb->meta_path;
    struct stat st;
    if (!json_str(body, "dir", dir, sizeof(pb->dir)) || !fs_resolve(dir, resolved, sizeof(pb->resolved)) ||
        stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(pb);
        snprintf(err, errn, "the folder is outside the allowed drives");
        return 0;
    }
    json_str(body, "name", name, sizeof(pb->name));
    json_str(body, "rel_path", rel, sizeof(pb->rel));
    long long size = json_num(body, "size", -1);
    if (size < 0) {
        free(pb);
        snprintf(err, errn, "invalid file size");
        return 0;
    }
    long long pre_free = fs_free_bytes(resolved);
    if (pre_free >= 0 && size > 0 && pre_free < UP_ROOM_MARGIN) {
        free(pb);
        snprintf(err, errn, "not enough free space (need %.2f GB, %.2f GB free)",
                 (double)(size + UP_ROOM_MARGIN) / 1073741824.0, (double)pre_free / 1073741824.0);
        return 0;
    }
    if (!build_safe_dest(resolved, rel, name, final_path, sizeof(pb->final_path), clean_name, sizeof(pb->clean_name), err, errn)) {
        free(pb);
        return 0;
    }

    pthread_mutex_lock(&g_lock);
    if (g_up.active && (strcmp(g_up.final_path, final_path) != 0 || g_up.total != size)) {
        if (now_ms() - g_up.last_act_ms < 60000) {
            pthread_mutex_unlock(&g_lock);
            free(pb);
            snprintf(err, errn, "another upload is already running");
            return 0;
        }
        snprintf(stale_part, sizeof(pb->stale_part), "%s", g_up.part_path);
        snprintf(stale_meta, sizeof(pb->stale_meta), "%s", g_up.meta_path);
        snprintf(stale_dir, sizeof(pb->stale_dir), "%s", g_up.dir);
        close_locked();
    }
    pthread_mutex_unlock(&g_lock);
    if (stale_part[0]) {
        log_line("upload: cleaning up stale abandoned partial %s", stale_part);
        cleanup_part_and_empty_dirs(stale_part, stale_meta, stale_dir);
    }

    snprintf(part_path, sizeof(pb->part_path), "%s.part", final_path);
    snprintf(meta_path, sizeof(pb->meta_path), "%s.part.meta", final_path);

    long long resume_off = 0;
    struct stat pst;
    if (stat(part_path, &pst) == 0 && S_ISREG(pst.st_mode)) {
        long long prev_sz = read_meta_size(meta_path);
        if (prev_sz == size && (long long)pst.st_size >= 0 && (long long)pst.st_size <= size) {
            resume_off = (long long)pst.st_size;
        }
    }
    long long need = size > resume_off ? size - resume_off : 0;
    long long free_b = fs_free_bytes(resolved);
    if (free_b >= 0 && need > 0 && free_b < need + UP_ROOM_MARGIN) {
        if (resume_off == 0) cleanup_part_and_empty_dirs(part_path, meta_path, resolved);
        free(pb);
        snprintf(err, errn, "not enough free space (need %.2f GB, %.2f GB free)",
                 (double)(need + UP_ROOM_MARGIN) / 1073741824.0, (double)free_b / 1073741824.0);
        return 0;
    }

    int flags = O_CREAT | O_RDWR | (resume_off > 0 ? 0 : O_TRUNC);
    int fd = open(part_path, flags, 0666);
    if (fd < 0) {
        cleanup_part_and_empty_dirs(part_path, meta_path, resolved);
        free(pb);
        snprintf(err, errn, "cannot create file: %s", strerror(errno));
        return 0;
    }
    write_meta_size(meta_path, size);

    pthread_mutex_lock(&g_lock);
    close_locked();
    int id = ++g_up.next_id;
    if (id <= 0) id = g_up.next_id = 1;
    g_up.id = id;
    g_up.active = 1;
    g_up.fd = fd;
    pthread_mutex_lock(&g_write_lock);
    g_write_fd = fd;
    g_write_id = id;
    pthread_mutex_unlock(&g_write_lock);
    snprintf(g_up.dir, sizeof(g_up.dir), "%s", resolved);
    snprintf(g_up.name, sizeof(g_up.name), "%s", clean_name);
    snprintf(g_up.final_path, sizeof(g_up.final_path), "%s", final_path);
    snprintf(g_up.part_path, sizeof(g_up.part_path), "%s", part_path);
    snprintf(g_up.meta_path, sizeof(g_up.meta_path), "%s", meta_path);
    g_up.total = size;
    g_up.got = resume_off;
    g_up.spd_bytes = resume_off;
    g_up.spd_t = now_ms();
    g_up.last_act_ms = g_up.spd_t;
    g_up.speed = 0;
    pthread_mutex_unlock(&g_lock);

    log_line("upload %d: %s %s (%lld B, resume=%lld)", id, resume_off > 0 ? "resumed" : "started", clean_name, size, resume_off);
    jb_printf(b, "{\"ok\":true,\"id\":%d,\"offset\":%lld,\"path\":", id, resume_off);
    jb_str(b, final_path);
    jb_printf(b, "}");
    free(pb);
    return 1;
}

static int upload_write_stream(int id, long long off, int fd, const unsigned char *pre, size_t pre_len,
                               size_t content_len, long long *got_out, char *err, size_t errn)
{
    pthread_mutex_lock(&g_lock);
    if (!g_up.active || g_up.id != id || g_up.fd < 0) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload session not found");
        return 0;
    }
    if (off < 0 || off + (long long)content_len > g_up.total) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "chunk offset out of bounds");
        return 0;
    }
    pthread_mutex_unlock(&g_lock);

    unsigned char *buf = malloc(UP_IO_BUF);
    if (!buf) {
        snprintf(err, errn, "out of memory");
        return 0;
    }
    size_t rem = content_len, pre_pos = 0;
    long long cur_off = off;
    int ok = 1;
    struct pollfd pfd = { fd, POLLIN, 0 };

    while (rem > 0 && ok) {
        size_t want = rem < UP_IO_BUF ? rem : UP_IO_BUF;
        size_t got = 0;
        if (pre_pos < pre_len) {
            size_t avail = pre_len - pre_pos;
            got = avail < want ? avail : want;
            memcpy(buf, pre + pre_pos, got);
            pre_pos += got;
        } else {
            if (poll(&pfd, 1, 30000) <= 0) { ok = 0; snprintf(err, errn, "timed out receiving chunk"); break; }
            ssize_t r = read(fd, buf, want);
            if (r <= 0) { ok = 0; snprintf(err, errn, "connection closed during upload"); break; }
            got = (size_t)r;
        }
        size_t w = 0;
        pthread_mutex_lock(&g_write_lock);
        if (g_write_id != id || g_write_fd < 0) {
            ok = 0;
            snprintf(err, errn, "upload cancelled");
        }
        while (w < got && ok) {
            ssize_t k = pwrite(g_write_fd, buf + w, got - w, (off_t)(cur_off + (long long)w));
            if (k > 0) { w += (size_t)k; continue; }
            if (errno == EINTR) continue;
            ok = 0;
            snprintf(err, errn, "write failed: %s", errno == ENOSPC ? "drive full" : strerror(errno));
        }
        pthread_mutex_unlock(&g_write_lock);
        cur_off += (long long)got;
        rem -= got;
    }
    free(buf);

    char err_part[FS_PATH_MAX + 16] = "", err_meta[FS_PATH_MAX + 24] = "", err_dir[FS_PATH_MAX] = "";
    pthread_mutex_lock(&g_lock);
    if (g_up.active && g_up.id == id && ok) {
        if (cur_off > g_up.got) g_up.got = cur_off;
        long long now = now_ms(), dt = now - g_up.spd_t;
        g_up.last_act_ms = now;
        if (dt >= 500) {
            double inst = (double)(g_up.got - g_up.spd_bytes) * 1000.0 / (double)dt;
            g_up.speed = g_up.speed > 0 ? g_up.speed * 0.5 + inst * 0.5 : inst;
            g_up.spd_bytes = g_up.got;
            g_up.spd_t = now;
        }
        if (got_out) *got_out = g_up.got;
    } else if (!ok && g_up.active && g_up.id == id) {
        snprintf(err_part, sizeof(err_part), "%s", g_up.part_path);
        snprintf(err_meta, sizeof(err_meta), "%s", g_up.meta_path);
        snprintf(err_dir, sizeof(err_dir), "%s", g_up.dir);
        close_locked();
        if (got_out) *got_out = 0;
    } else if (got_out) {
        *got_out = g_up.got;
    }
    pthread_mutex_unlock(&g_lock);
    if (err_part[0]) {
        cleanup_part_and_empty_dirs(err_part, err_meta, err_dir);
        log_line("upload %d: error (%s) — cleaned up partial file", id, err[0] ? err : "write failed");
    }
    return ok;
}

int upload_finish(const char *body, jb_t *b, char *err, size_t errn)
{
    int id = (int)json_num(body, "id", 0);
    char action[16] = "none", password[256] = "";
    json_str(body, "action", action, sizeof(action));
    json_str(body, "password", password, sizeof(password));
    int del_after = json_bool(body, "delete_after", 0);
    int auto_inst = json_bool(body, "auto_install", 1);

    char final_path[FS_PATH_MAX] = "", part_path[FS_PATH_MAX + 16] = "", meta_path[FS_PATH_MAX + 24] = "", dir[FS_PATH_MAX] = "";
    long long got = 0, total = 0;
    pthread_mutex_lock(&g_lock);
    if (!g_up.active || g_up.id != id) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload session not found");
        return 0;
    }
    got = g_up.got;
    total = g_up.total;
    if (total > 0 && got < total) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload incomplete (%lld / %lld bytes)", got, total);
        return 0;
    }
    snprintf(final_path, sizeof(final_path), "%s", g_up.final_path);
    snprintf(part_path, sizeof(part_path), "%s", g_up.part_path);
    snprintf(meta_path, sizeof(meta_path), "%s", g_up.meta_path);
    snprintf(dir, sizeof(dir), "%s", g_up.dir);
    close_locked();
    pthread_mutex_unlock(&g_lock);

    if (rename(part_path, final_path) != 0) {
        struct stat est;
        if (stat(final_path, &est) == 0 && S_ISREG(est.st_mode)) {
            unlink(final_path);
        }
        if (rename(part_path, final_path) != 0) {
            cleanup_part_and_empty_dirs(part_path, meta_path, dir);
            snprintf(err, errn, "cannot finalize file: %s", strerror(errno));
            return 0;
        }
    }
    unlink(meta_path);
    fs_tell_changed(NULL, final_path);
    log_line("upload %d: finished %s (%lld B, action=%s)", id, final_path, total, action);

    char act_err[192] = "";
    const char *done_act = "none";
    if (!strcmp(action, "install") && is_pkg_name(final_path)) {
        if (pkg_install(final_path, del_after, act_err, sizeof(act_err))) done_act = "install";
        else log_line("upload %d: auto-install refused: %s", id, act_err);
    } else if (!strcmp(action, "extract")) {
        if (extract_start_managed(final_path, dir, password, del_after, auto_inst, 1, act_err, sizeof(act_err)))
            done_act = "extract";
        else log_line("upload %d: auto-extract refused: %s", id, act_err);
    }
    memset(password, 0, sizeof(password));

    jb_printf(b, "{\"ok\":true,\"path\":");
    jb_str(b, final_path);
    jb_printf(b, ",\"action\":");
    jb_str(b, done_act);
    jb_printf(b, ",\"action_error\":");
    jb_str(b, act_err);
    jb_printf(b, "}");
    return 1;
}

int upload_cancel(int id, char *err, size_t errn)
{
    char part_path[FS_PATH_MAX + 16] = "", meta_path[FS_PATH_MAX + 24] = "", dir[FS_PATH_MAX] = "";
    pthread_mutex_lock(&g_lock);
    if (!g_up.active || (id > 0 && g_up.id != id)) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "no active upload");
        return 0;
    }
    snprintf(part_path, sizeof(part_path), "%s", g_up.part_path);
    snprintf(meta_path, sizeof(meta_path), "%s", g_up.meta_path);
    snprintf(dir, sizeof(dir), "%s", g_up.dir);
    close_locked();
    pthread_mutex_unlock(&g_lock);
    cleanup_part_and_empty_dirs(part_path, meta_path, dir);
    log_line("upload %d: cancelled (partial cleaned)", id);
    return 1;
}

static void *async_worker(void *arg)
{
    up_worker_t *w = arg;
    struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(w->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec = 15;
    setsockopt(w->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (!strcmp(w->target, "/api/upload/chunk") && !strcmp(w->method, "POST")) {
        char s_id[24] = "", s_off[32] = "", err[192] = "";
        query_param(w->query, "id", s_id, sizeof(s_id));
        query_param(w->query, "off", s_off, sizeof(s_off));
        int id = atoi(s_id);
        long long off = strtoll(s_off, NULL, 10), got = 0;
        if (upload_write_stream(id, off, w->fd, w->pre, w->pre_len, w->content_len, &got, err, sizeof(err))) {
            char ok[96];
            snprintf(ok, sizeof(ok), "{\"ok\":true,\"got\":%lld}", got);
            send_json(w->fd, 200, ok);
        } else {
            send_err(w->fd, 409, err);
        }
    } else if (!strcmp(w->target, "/api/local-stream/next") && !strcmp(w->method, "GET")) {
        char s_id[24] = "";
        query_param(w->query, "id", s_id, sizeof(s_id));
        int id = atoi(s_id), req = 0, done = 0;
        long long start = 0, end = 0;
        if (stream_local_next(id, &req, &start, &end, &done)) {
            char ok[160];
            snprintf(ok, sizeof(ok), "{\"ok\":true,\"req\":%d,\"start\":%lld,\"end\":%lld}", req, start, end);
            send_json(w->fd, 200, ok);
        } else if (done) {
            send_json(w->fd, 200, "{\"ok\":true,\"done\":true}");
        } else {
            send_json(w->fd, 200, "{\"ok\":true,\"wait\":true}");
        }
    } else if (!strcmp(w->target, "/api/local-stream/chunk") && !strcmp(w->method, "POST")) {
        char s_id[24] = "", s_req[24] = "", s_st[32] = "", s_en[32] = "", err[192] = "";
        query_param(w->query, "id", s_id, sizeof(s_id));
        query_param(w->query, "req", s_req, sizeof(s_req));
        query_param(w->query, "start", s_st, sizeof(s_st));
        query_param(w->query, "end", s_en, sizeof(s_en));
        int id = atoi(s_id), req = atoi(s_req);
        long long st = strtoll(s_st, NULL, 10), en = strtoll(s_en, NULL, 10);
        if (w->content_len > UP_STREAM_MAX) {
            send_err(w->fd, 400, "chunk too large");
        } else {
            unsigned char *buf = w->content_len > 0 ? malloc(w->content_len) : NULL;
            int ok = w->content_len == 0 || buf != NULL;
            size_t have = 0;
            if (ok && w->pre_len > 0) {
                size_t cp = w->pre_len < w->content_len ? w->pre_len : w->content_len;
                memcpy(buf, w->pre, cp);
                have = cp;
            }
            struct pollfd pfd = { w->fd, POLLIN, 0 };
            while (ok && have < w->content_len) {
                if (poll(&pfd, 1, 30000) <= 0) { ok = 0; break; }
                ssize_t r = read(w->fd, buf + have, w->content_len - have);
                if (r <= 0) { ok = 0; break; }
                have += (size_t)r;
            }
            if (!ok) {
                send_err(w->fd, 409, "incomplete chunk received");
            } else if (stream_local_feed(id, req, st, en, buf, have, err, sizeof(err))) {
                send_json(w->fd, 200, "{\"ok\":true}");
            } else {
                send_err(w->fd, 409, err);
            }
            free(buf);
        }
    } else {
        send_err(w->fd, 404, "not found");
    }

    free(w->pre);
    w->pre = NULL;
    close(w->fd);
    w->fd = -1;
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void reap_workers(int wait_all)
{
    pthread_t to_join[UP_MAX_WORKERS];
    int nj = 0;
    if (!wait_all) {
        pthread_mutex_lock(&g_workers_lock);
        for (int i = 0; i < UP_MAX_WORKERS; i++) {
            if (!g_workers[i].used || !__atomic_load_n(&g_workers[i].done, __ATOMIC_ACQUIRE)) continue;
            if (g_workers[i].started) to_join[nj++] = g_workers[i].th;
            free(g_workers[i].pre);
            if (g_workers[i].fd >= 0) close(g_workers[i].fd);
            memset(&g_workers[i], 0, sizeof(g_workers[i]));
            g_workers[i].fd = -1;
        }
        pthread_mutex_unlock(&g_workers_lock);
        for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
        return;
    }
    pthread_mutex_lock(&g_workers_lock);
    for (int i = 0; i < UP_MAX_WORKERS; i++) {
        if (g_workers[i].used && g_workers[i].started) to_join[nj++] = g_workers[i].th;
    }
    pthread_mutex_unlock(&g_workers_lock);
    for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
    pthread_mutex_lock(&g_workers_lock);
    for (int i = 0; i < UP_MAX_WORKERS; i++) {
        if (!g_workers[i].used) continue;
        free(g_workers[i].pre);
        if (g_workers[i].fd >= 0) close(g_workers[i].fd);
        memset(&g_workers[i], 0, sizeof(g_workers[i]));
        g_workers[i].fd = -1;
    }
    pthread_mutex_unlock(&g_workers_lock);
}

int upload_handle_async(int fd, const char *method, const char *target, const char *query,
                        const unsigned char *pre, size_t pre_len, size_t content_len)
{
    pthread_t to_join[UP_MAX_WORKERS];
    int nj = 0;
    pthread_mutex_lock(&g_workers_lock);
    if (!g_running) {
        pthread_mutex_unlock(&g_workers_lock);
        return 0;
    }
    for (int i = 0; i < UP_MAX_WORKERS; i++) {
        if (!g_workers[i].used || !__atomic_load_n(&g_workers[i].done, __ATOMIC_ACQUIRE)) continue;
        if (g_workers[i].started) to_join[nj++] = g_workers[i].th;
        free(g_workers[i].pre);
        if (g_workers[i].fd >= 0) close(g_workers[i].fd);
        memset(&g_workers[i], 0, sizeof(g_workers[i]));
        g_workers[i].fd = -1;
    }
    int slot = -1;
    for (int i = 0; i < UP_MAX_WORKERS; i++) {
        if (!g_workers[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_workers_lock);
        for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
        send_err(fd, 409, "upload workers busy, retry");
        close(fd);
        return 1;
    }
    up_worker_t *w = &g_workers[slot];
    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->fd = fd;
    snprintf(w->method, sizeof(w->method), "%s", method);
    snprintf(w->target, sizeof(w->target), "%s", target);
    snprintf(w->query, sizeof(w->query), "%s", query ? query : "");
    w->content_len = content_len;
    if (pre_len > 0 && pre) {
        w->pre = malloc(pre_len);
        if (!w->pre) {
            w->used = 0;
            w->fd = -1;
            pthread_mutex_unlock(&g_workers_lock);
            for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
            return 0;
        }
        memcpy(w->pre, pre, pre_len);
        w->pre_len = pre_len;
    }
    if (!thread_start(&w->th, async_worker, w, "up_w")) {
        free(w->pre);
        w->pre = NULL;
        w->used = 0;
        w->fd = -1;
        pthread_mutex_unlock(&g_workers_lock);
        for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
        return 0;
    }
    w->started = 1;
    pthread_mutex_unlock(&g_workers_lock);
    for (int i = 0; i < nj; i++) pthread_join(to_join[i], NULL);
    return 1;
}

void upload_init_module(void)
{
    pthread_mutex_lock(&g_lock);
    memset(&g_up, 0, sizeof(g_up));
    g_up.fd = -1;
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_workers_lock);
    for (int i = 0; i < UP_MAX_WORKERS; i++) g_workers[i].fd = -1;
    g_running = 1;
    pthread_mutex_unlock(&g_workers_lock);
}

void upload_stop_module(void)
{
    pthread_mutex_lock(&g_workers_lock);
    g_running = 0;
    pthread_mutex_unlock(&g_workers_lock);
    reap_workers(1);
    pthread_mutex_lock(&g_lock);
    close_locked();
    pthread_mutex_unlock(&g_lock);
}

void upload_json(jb_t *b)
{
    pthread_mutex_lock(&g_lock);
    if (!g_up.active) {
        jb_printf(b, "\"upload\":null");
        pthread_mutex_unlock(&g_lock);
        return;
    }
    jb_printf(b, "\"upload\":{\"id\":%d,\"name\":", g_up.id);
    jb_str(b, g_up.name);
    jb_printf(b, ",\"path\":");
    jb_str(b, g_up.final_path);
    jb_printf(b, ",\"got\":%lld,\"total\":%lld,\"speed\":%.0f,\"state\":\"uploading\"}",
              g_up.got, g_up.total, g_up.speed);
    pthread_mutex_unlock(&g_lock);
}

int upload_is_active(void)
{
    pthread_mutex_lock(&g_lock);
    int a = g_up.active;
    pthread_mutex_unlock(&g_lock);
    return a;
}

int upload_busy_path(const char *path)
{
    if (!path || !path[0]) return 0;
    size_t n = strlen(path);
    pthread_mutex_lock(&g_lock);
    int busy = g_up.active &&
               ((!strncmp(g_up.part_path, path, n) && (g_up.part_path[n] == 0 || g_up.part_path[n] == '/')) ||
                (!strncmp(g_up.final_path, path, n) && (g_up.final_path[n] == 0 || g_up.final_path[n] == '/')));
    pthread_mutex_unlock(&g_lock);
    return busy;
}
