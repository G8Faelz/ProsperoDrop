#include "upload.h"
#include "extract.h"
#include "fs.h"
#include "history.h"
#include "log.h"
#include "pkg.h"
#include "stream.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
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

#define UP_MAX_WORKERS   24
#define UP_IO_BUF        (1024 * 1024)
#define UP_STREAM_SLICE  (4 * 1024 * 1024)
#define UP_STREAM_MAX    (24 * 1024 * 1024 + 4096)
#define UP_ROOM_MARGIN   (64LL * 1024 * 1024)
#define UP_MAX_RANGES    64

typedef struct {
    long long start;
    long long end;
} up_range_t;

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
    long long contig_off;
    up_range_t ranges[UP_MAX_RANGES];
    int n_ranges;
    long long live_written;
    long long spd_bytes;
    long long spd_t;
    long long started_ms;
    long long last_act_ms;
    double speed;
    int active_workers;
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
static int g_write_id_atom = 0;
static long long g_meta_saved_contig = -1;
static int g_meta_saved_id = 0;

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

static int send_json_ka(int fd, int code, const char *json, int keep_alive)
{
    char hdr[320];
    const char *txt = code == 200 ? "OK" : code == 409 ? "Conflict" : "Bad Request";
    size_t len = strlen(json);
    int n = snprintf(hdr, sizeof(hdr),
                     keep_alive
                         ? "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                           "Cache-Control: no-store\r\nConnection: keep-alive\r\nKeep-Alive: timeout=15, max=2000\r\n\r\n"
                         : "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, txt, len);
    if (n <= 0 || !send_all(fd, hdr, (size_t)n)) return 0;
    if (len > 0 && !send_all(fd, json, len)) return 0;
    return 1;
}

static void send_json(int fd, int code, const char *json)
{
    send_json_ka(fd, code, json, 0);
}

static int is_ka_route(const char *target)
{
    return !strcmp(target, "/api/local-stream/chunk") ||
           !strcmp(target, "/api/local-stream/next") ||
           !strcmp(target, "/api/upload/chunk");
}

static int read_next_ka_req(int fd, unsigned char **carry, size_t *carry_len,
                            char *method, size_t mn, char *target, size_t tn,
                            char *query, size_t qn, size_t *clen, int *client_close)
{
    enum { KA_HEAD_CAP = 8192, KA_URL_CAP = 2048 };
    char *head = malloc(KA_HEAD_CAP);
    if (!head) return 0;
    size_t n = 0;
    char *hdr_end = NULL;
    if (carry && *carry && *carry_len > 0) {
        size_t cp = *carry_len < KA_HEAD_CAP - 1 ? *carry_len : KA_HEAD_CAP - 1;
        memcpy(head, *carry, cp);
        n = cp;
        head[n] = 0;
        hdr_end = strstr(head, "\r\n\r\n");
        if (*carry_len > cp) {
            free(head);
            return 0;
        }
        free(*carry);
        *carry = NULL;
        *carry_len = 0;
    }
    int waited = 0;
    while (!hdr_end && n < KA_HEAD_CAP - 1) {
        if (!__atomic_load_n(&g_running, __ATOMIC_ACQUIRE)) { free(head); return 0; }
        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, 250);
        if (pr == 0) {
            waited += 250;
            if (waited >= 15000) { free(head); return 0; }
            continue;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            free(head);
            return 0;
        }
        waited = 0;
        ssize_t r = read(fd, head + n, KA_HEAD_CAP - 1 - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { free(head); return 0; }
        n += (size_t)r;
        head[n] = 0;
        hdr_end = strstr(head, "\r\n\r\n");
    }
    if (!hdr_end) { free(head); return 0; }
    size_t head_len = (size_t)(hdr_end + 4 - head);
    size_t pre_len = n - head_len;

    char *url_buf = malloc(KA_URL_CAP);
    if (!url_buf) { free(head); return 0; }
    url_buf[0] = 0;
    if (sscanf(head, "%7s %2047s", method, url_buf) != 2) {
        free(url_buf);
        free(head);
        return 0;
    }
    method[mn - 1] = 0;
    char *q = strchr(url_buf, '?');
    if (q) {
        *q++ = 0;
        snprintf(query, qn, "%s", q);
    } else {
        query[0] = 0;
    }
    snprintf(target, tn, "%s", url_buf);
    free(url_buf);
    if (!is_ka_route(target)) { free(head); return 0; }

    *clen = 0;
    *client_close = 0;
    const char *line = strstr(head, "\r\n");
    while (line && line < hdr_end) {
        line += 2;
        if (!strncasecmp(line, "Content-Length:", 15)) {
            const char *v = line + 15;
            while (*v == ' ' || *v == '\t') v++;
            long long c = strtoll(v, NULL, 10);
            if (c < 0) { free(head); return 0; }
            *clen = (size_t)c;
        } else if (!strncasecmp(line, "Connection:", 11)) {
            const char *v = line + 11;
            const char *eol = strstr(v, "\r\n");
            if (!eol) eol = hdr_end;
            size_t vl = (size_t)(eol - v);
            for (size_t i = 0; i + 5 <= vl; i++) {
                if (!strncasecmp(v + i, "close", 5)) {
                    *client_close = 1;
                    break;
                }
            }
        }
        line = strstr(line, "\r\n");
    }
    if (pre_len > 0) {
        unsigned char *nb = malloc(pre_len);
        if (!nb) { free(head); return 0; }
        memcpy(nb, head + head_len, pre_len);
        *carry = nb;
        *carry_len = pre_len;
    }
    free(head);
    return 1;
}

static void send_err_flags(int fd, int code, const char *msg, int fatal, int retryable, int released)
{
    jb_t b;
    jb_init(&b);
    jb_printf(&b, "{\"ok\":false,\"fatal\":%s,\"retryable\":%s,\"released\":%s,\"error\":",
              fatal ? "true" : "false", retryable ? "true" : "false", released ? "true" : "false");
    jb_str(&b, msg && msg[0] ? msg : "upload error");
    jb_printf(&b, "}");
    send_json(fd, code, b.failed ? "{\"ok\":false,\"error\":\"oom\"}" : b.buf);
    jb_free(&b);
}

static void send_err(int fd, int code, const char *msg)
{
    send_err_flags(fd, code, msg, 0, 0, 0);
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
    __atomic_store_n(&g_write_id_atom, 0, __ATOMIC_RELEASE);
    g_meta_saved_id = 0;
    g_meta_saved_contig = -1;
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

static int read_meta_info(const char *meta_path, long long *size_out, long long *contig_out)
{
    FILE *f = fopen(meta_path, "rb");
    if (!f) return 0;
    char buf[128] = "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return 0;
    long long sz = -1, cg = -1;
    int got = sscanf(buf, "%lld %lld", &sz, &cg);
    if (got < 1 || sz < 0) return 0;
    if (size_out) *size_out = sz;
    if (contig_out) *contig_out = got >= 2 && cg >= 0 ? cg : -1;
    return 1;
}

static void write_meta_info(const char *meta_path, long long sz, long long contig_off)
{
    FILE *f = fopen(meta_path, "wb");
    if (!f) return;
    fprintf(f, "%lld %lld\n", sz, contig_off);
    fclose(f);
}

/* Tracks completed chunk byte ranges for safe parallel out-of-order uploads.
 * Advances g_up.contig_off only across contiguous coverage starting at 0.
 * Caller must hold g_lock. Returns 1 if contig_off advanced, 0 otherwise, -1 if range table full. */
static int record_range_locked(long long s, long long e)
{
    if (e <= s || e <= g_up.contig_off) return 0;
    if (s < g_up.contig_off) s = g_up.contig_off;

    int pos = 0;
    while (pos < g_up.n_ranges && g_up.ranges[pos].end < s) pos++;

    int merged_start = pos;
    long long ns = s, ne = e;
    while (pos < g_up.n_ranges && g_up.ranges[pos].start <= ne) {
        if (g_up.ranges[pos].start < ns) ns = g_up.ranges[pos].start;
        if (g_up.ranges[pos].end > ne) ne = g_up.ranges[pos].end;
        pos++;
    }
    int merged_cnt = pos - merged_start;
    if (merged_cnt > 0) {
        g_up.ranges[merged_start].start = ns;
        g_up.ranges[merged_start].end = ne;
        int tail = g_up.n_ranges - pos;
        if (merged_cnt > 1 && tail > 0) {
            memmove(&g_up.ranges[merged_start + 1], &g_up.ranges[pos],
                    (size_t)tail * sizeof(g_up.ranges[0]));
        }
        g_up.n_ranges -= (merged_cnt - 1);
    } else {
        if (g_up.n_ranges >= UP_MAX_RANGES) return -1;
        int tail = g_up.n_ranges - merged_start;
        if (tail > 0) {
            memmove(&g_up.ranges[merged_start + 1], &g_up.ranges[merged_start],
                    (size_t)tail * sizeof(g_up.ranges[0]));
        }
        g_up.ranges[merged_start].start = ns;
        g_up.ranges[merged_start].end = ne;
        g_up.n_ranges++;
    }

    long long old_contig = g_up.contig_off;
    while (g_up.n_ranges > 0 && g_up.ranges[0].start <= g_up.contig_off) {
        if (g_up.ranges[0].end > g_up.contig_off) g_up.contig_off = g_up.ranges[0].end;
        g_up.n_ranges--;
        if (g_up.n_ranges > 0) {
            memmove(&g_up.ranges[0], &g_up.ranges[1],
                    (size_t)g_up.n_ranges * sizeof(g_up.ranges[0]));
        }
    }

    long long extra = 0;
    for (int i = 0; i < g_up.n_ranges; i++) {
        extra += g_up.ranges[i].end - g_up.ranges[i].start;
    }
    g_up.got = g_up.contig_off + extra;
    if (g_up.got > g_up.total) g_up.got = g_up.total;
    return g_up.contig_off > old_contig ? 1 : 0;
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
        long long prev_sz = -1, prev_contig = -1;
        if (read_meta_info(meta_path, &prev_sz, &prev_contig) && prev_sz == size) {
            long long cand = prev_contig >= 0 ? prev_contig : (long long)pst.st_size;
            if (cand > (long long)pst.st_size) cand = (long long)pst.st_size;
            if (cand >= 0 && cand <= size) resume_off = cand;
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
    write_meta_info(meta_path, size, resume_off);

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
    __atomic_store_n(&g_write_id_atom, id, __ATOMIC_RELEASE);
    g_meta_saved_id = id;
    g_meta_saved_contig = resume_off;
    pthread_mutex_unlock(&g_write_lock);
    snprintf(g_up.dir, sizeof(g_up.dir), "%s", resolved);
    snprintf(g_up.name, sizeof(g_up.name), "%s", clean_name);
    snprintf(g_up.final_path, sizeof(g_up.final_path), "%s", final_path);
    snprintf(g_up.part_path, sizeof(g_up.part_path), "%s", part_path);
    snprintf(g_up.meta_path, sizeof(g_up.meta_path), "%s", meta_path);
    g_up.total = size;
    g_up.got = resume_off;
    g_up.contig_off = resume_off;
    g_up.n_ranges = 0;
    g_up.live_written = 0;
    g_up.spd_bytes = 0;
    g_up.started_ms = now_ms();
    g_up.spd_t = g_up.started_ms;
    g_up.last_act_ms = g_up.started_ms;
    g_up.speed = 0;
    g_up.active_workers = 0;
    pthread_mutex_unlock(&g_lock);

    log_line("upload %d: %s %s (%lld B, resume=%lld)", id, resume_off > 0 ? "resumed" : "started", clean_name, size, resume_off);
    jb_printf(b, "{\"ok\":true,\"id\":%d,\"offset\":%lld,\"path\":", id, resume_off);
    jb_str(b, final_path);
    jb_printf(b, "}");
    free(pb);
    return 1;
}

static int upload_write_stream(int id, long long off, int fd, const unsigned char *pre, size_t pre_len,
                               size_t content_len, long long *got_out, int *fatal_out, char *err, size_t errn)
{
    if (fatal_out) *fatal_out = 0;
    pthread_mutex_lock(&g_lock);
    if (!g_up.active || g_up.id != id || g_up.fd < 0) {
        pthread_mutex_unlock(&g_lock);
        if (fatal_out) *fatal_out = 1;
        snprintf(err, errn, "upload session not found");
        return 0;
    }
    if (off < 0 || off + (long long)content_len > g_up.total) {
        pthread_mutex_unlock(&g_lock);
        if (fatal_out) *fatal_out = 1;
        snprintf(err, errn, "chunk offset out of bounds");
        return 0;
    }
    g_up.active_workers++;
    pthread_mutex_unlock(&g_lock);

    unsigned char *buf = malloc(UP_IO_BUF);
    if (!buf) {
        pthread_mutex_lock(&g_lock);
        if (g_up.active_workers > 0) g_up.active_workers--;
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "out of memory");
        return 0;
    }
    size_t rem = content_len, pre_pos = 0;
    long long cur_off = off;
    int ok = 1, fatal = 0;
    struct pollfd pfd = { fd, POLLIN, 0 };

    while (rem > 0 && ok) {
        size_t want = rem < UP_IO_BUF ? rem : UP_IO_BUF;
        size_t filled = 0;
        while (filled < want && ok) {
            if (__atomic_load_n(&g_write_id_atom, __ATOMIC_ACQUIRE) != id) {
                ok = 0;
                fatal = 1;
                snprintf(err, errn, "upload cancelled");
                break;
            }
            if (pre_pos < pre_len) {
                size_t avail = pre_len - pre_pos;
                size_t need = want - filled;
                size_t cp = avail < need ? avail : need;
                memcpy(buf + filled, pre + pre_pos, cp);
                pre_pos += cp;
                filled += cp;
                continue;
            }
            int pr = 0, waited = 0;
            while (waited < 30000) {
                if (__atomic_load_n(&g_write_id_atom, __ATOMIC_ACQUIRE) != id) {
                    ok = 0;
                    fatal = 1;
                    snprintf(err, errn, "upload cancelled");
                    break;
                }
                pr = poll(&pfd, 1, 2000);
                if (pr > 0) break;
                if (pr < 0 && errno == EINTR) continue;
                if (pr < 0) break;
                waited += 2000;
            }
            if (!ok) break;
            if (pr <= 0) {
                ok = 0;
                snprintf(err, errn, "timed out receiving chunk");
                break;
            }
            ssize_t r = read(fd, buf + filled, want - filled);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) {
                ok = 0;
                snprintf(err, errn, "connection closed during upload");
                break;
            }
            filled += (size_t)r;
        }
        if (!ok || filled == 0) break;

        size_t w = 0;
        pthread_mutex_lock(&g_write_lock);
        if (g_write_id != id || g_write_fd < 0) {
            ok = 0;
            fatal = 1;
            snprintf(err, errn, "upload cancelled");
        }
        while (w < filled && ok) {
            ssize_t k = pwrite(g_write_fd, buf + w, filled - w, (off_t)(cur_off + (long long)w));
            if (k > 0) { w += (size_t)k; continue; }
            if (errno == EINTR) continue;
            ok = 0;
            fatal = 1;
            snprintf(err, errn, "write failed: %s", errno == ENOSPC ? "drive full" : strerror(errno));
        }
        pthread_mutex_unlock(&g_write_lock);

        if (ok) {
            pthread_mutex_lock(&g_lock);
            if (g_up.active && g_up.id == id) {
                g_up.live_written += (long long)filled;
                long long now = now_ms(), dt = now - g_up.spd_t;
                g_up.last_act_ms = now;
                if (dt >= 350) {
                    double inst = (double)(g_up.live_written - g_up.spd_bytes) * 1000.0 / (double)dt;
                    g_up.speed = g_up.speed > 0 ? g_up.speed * 0.5 + inst * 0.5 : inst;
                    g_up.spd_bytes = g_up.live_written;
                    g_up.spd_t = now;
                }
            }
            pthread_mutex_unlock(&g_lock);
        }
        cur_off += (long long)filled;
        rem -= filled;
    }
    free(buf);

    char err_part[FS_PATH_MAX + 16] = "", err_meta[FS_PATH_MAX + 24] = "", err_dir[FS_PATH_MAX] = "";
    char meta_snap[FS_PATH_MAX + 24] = "";
    long long meta_total = 0, meta_contig = 0;
    int save_meta = 0;

    pthread_mutex_lock(&g_lock);
    if (g_up.active_workers > 0) g_up.active_workers--;
    if (g_up.active && g_up.id == id && ok) {
        int rr = record_range_locked(off, off + (long long)content_len);
        if (rr < 0) {
            ok = 0;
            fatal = 1;
            snprintf(err, errn, "too many out-of-order chunks");
        } else {
            g_up.last_act_ms = now_ms();
            if (rr > 0) {
                snprintf(meta_snap, sizeof(meta_snap), "%s", g_up.meta_path);
                meta_total = g_up.total;
                meta_contig = g_up.contig_off;
                save_meta = 1;
            }
            if (got_out) *got_out = g_up.got;
        }
    }
    if (!ok && fatal && g_up.active && g_up.id == id) {
        snprintf(err_part, sizeof(err_part), "%s", g_up.part_path);
        snprintf(err_meta, sizeof(err_meta), "%s", g_up.meta_path);
        snprintf(err_dir, sizeof(err_dir), "%s", g_up.dir);
        close_locked();
        if (got_out) *got_out = 0;
    } else if (!ok) {
        if (g_up.active && g_up.id == id) g_up.last_act_ms = now_ms();
        if (got_out) *got_out = 0;
    }
    pthread_mutex_unlock(&g_lock);
    if (fatal_out) *fatal_out = fatal;

    if (save_meta) {
        pthread_mutex_lock(&g_write_lock);
        if (g_meta_saved_id == id && meta_contig > g_meta_saved_contig) {
            write_meta_info(meta_snap, meta_total, meta_contig);
            g_meta_saved_contig = meta_contig;
        }
        pthread_mutex_unlock(&g_write_lock);
    }
    if (err_part[0]) {
        cleanup_part_and_empty_dirs(err_part, err_meta, err_dir);
        log_line("upload %d: fatal error (%s) — cleaned up partial file", id, err[0] ? err : "write failed");
    } else if (!ok) {
        log_line("upload %d: transient error (%s) — keeping session for retry", id, err[0] ? err : "read failed");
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
    char name[256] = "";
    long long contig = 0, total = 0, started_ms = 0;
    pthread_mutex_lock(&g_lock);
    if (!g_up.active || g_up.id != id) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload session not found");
        return 0;
    }
    if (g_up.active_workers > 0) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload still receiving chunks");
        return 0;
    }
    contig = g_up.contig_off;
    total = g_up.total;
    if (total > 0 && contig < total) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "upload incomplete (%lld / %lld bytes)", contig, total);
        return 0;
    }
    snprintf(final_path, sizeof(final_path), "%s", g_up.final_path);
    snprintf(part_path, sizeof(part_path), "%s", g_up.part_path);
    snprintf(meta_path, sizeof(meta_path), "%s", g_up.meta_path);
    snprintf(dir, sizeof(dir), "%s", g_up.dir);
    snprintf(name, sizeof(name), "%s", g_up.name);
    started_ms = g_up.started_ms;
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
    long long el_s = started_ms > 0 ? (now_ms() - started_ms) / 1000 : 0;
    if (el_s < 0) el_s = 0;
    int want_managed = ((!strcmp(action, "install") && is_pkg_name(final_path)) || !strcmp(action, "extract")) ? 1 : 0;
    history_add_full(0, name, final_path, total, 1, el_s, 0, want_managed);
    log_line("upload %d: finished %s (%lld B, %lld s, action=%s)", id, final_path, total, el_s, action);

    char act_err[192] = "";
    const char *done_act = "none";
    if (!strcmp(action, "install") && is_pkg_name(final_path)) {
        if (pkg_install(final_path, del_after, act_err, sizeof(act_err))) done_act = "install";
        else log_line("upload %d: auto-install refused: %s", id, act_err);
    } else if (!strcmp(action, "extract")) {
        if (extract_start_auto(final_path, dir, password, 1, del_after, auto_inst, del_after, 1, act_err, sizeof(act_err)))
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
    int rcv_sizes[] = { 2 * 1024 * 1024, 1024 * 1024, 512 * 1024 };
    for (int i = 0; i < 3; i++) {
        if (setsockopt(w->fd, SOL_SOCKET, SO_RCVBUF, &rcv_sizes[i], sizeof(rcv_sizes[i])) == 0) break;
    }
#ifdef TCP_NODELAY
    int nodelay = 1;
    setsockopt(w->fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
#endif

    char method[8], target[64], query[256];
    snprintf(method, sizeof(method), "%s", w->method);
    snprintf(target, sizeof(target), "%s", w->target);
    snprintf(query, sizeof(query), "%s", w->query);
    unsigned char *pre = w->pre;
    size_t pre_len = w->pre_len;
    size_t content_len = w->content_len;
    w->pre = NULL;
    w->pre_len = 0;
    int client_close = 0;

    for (int ka_iter = 0; ka_iter < 2000; ka_iter++) {
        unsigned char *carry = NULL;
        size_t carry_len = 0;
        if (content_len > 0 && pre_len > content_len) {
            carry_len = pre_len - content_len;
            carry = malloc(carry_len);
            if (carry) memcpy(carry, pre + content_len, carry_len);
            else carry_len = 0;
            pre_len = content_len;
        }
        int can_ka = is_ka_route(target) && ka_iter + 1 < 2000 && !client_close &&
                     __atomic_load_n(&g_running, __ATOMIC_ACQUIRE);
        int keep = 0;

        if (!strcmp(target, "/api/upload/chunk") && !strcmp(method, "POST")) {
            char s_id[24] = "", s_off[32] = "", err[192] = "";
            query_param(query, "id", s_id, sizeof(s_id));
            query_param(query, "off", s_off, sizeof(s_off));
            int id = atoi(s_id), fatal = 0;
            long long off = strtoll(s_off, NULL, 10), got = 0;
            if (upload_write_stream(id, off, w->fd, pre, pre_len, content_len, &got, &fatal, err, sizeof(err))) {
                char ok[96];
                snprintf(ok, sizeof(ok), "{\"ok\":true,\"got\":%lld}", got);
                keep = can_ka && send_json_ka(w->fd, 200, ok, can_ka);
            } else {
                send_err_flags(w->fd, 409, err, fatal, !fatal, 0);
            }
        } else if (!strcmp(target, "/api/local-stream/next") && !strcmp(method, "GET")) {
            char s_id[24] = "", s_max[16] = "";
            query_param(query, "id", s_id, sizeof(s_id));
            query_param(query, "max", s_max, sizeof(s_max));
            int id = atoi(s_id), max_c = s_max[0] ? atoi(s_max) : 1, req = 0, done = 0;
            long long start = 0, end = 0;
            if (stream_local_next(id, max_c, 600, &req, &start, &end, &done)) {
                char ok[160];
                snprintf(ok, sizeof(ok), "{\"ok\":true,\"req\":%d,\"start\":%lld,\"end\":%lld}", req, start, end);
                keep = can_ka && send_json_ka(w->fd, 200, ok, can_ka);
            } else if (done) {
                send_json_ka(w->fd, 200, "{\"ok\":true,\"done\":true}", 0);
            } else {
                keep = can_ka && send_json_ka(w->fd, 200, "{\"ok\":true,\"wait\":true}", can_ka);
            }
        } else if (!strcmp(target, "/api/local-stream/chunk") && !strcmp(method, "POST")) {
            char s_id[24] = "", s_req[24] = "", s_st[32] = "", s_en[32] = "", s_nmax[16] = "", err[192] = "";
            query_param(query, "id", s_id, sizeof(s_id));
            query_param(query, "req", s_req, sizeof(s_req));
            query_param(query, "start", s_st, sizeof(s_st));
            query_param(query, "end", s_en, sizeof(s_en));
            query_param(query, "next_max", s_nmax, sizeof(s_nmax));
            int id = atoi(s_id), req = atoi(s_req), next_max = s_nmax[0] ? atoi(s_nmax) : 0;
            long long st = strtoll(s_st, NULL, 10), en = strtoll(s_en, NULL, 10);
            if (content_len > UP_STREAM_MAX) {
                stream_local_release(id, req);
                send_err_flags(w->fd, 400, "chunk too large", 0, 0, 1);
            } else if (req < 0) {
                unsigned char *buf = content_len > 0 ? malloc(content_len) : NULL;
                int ok = content_len == 0 || buf != NULL;
                size_t have = 0;
                if (ok && pre_len > 0) {
                    size_t cp = pre_len < content_len ? pre_len : content_len;
                    memcpy(buf, pre, cp);
                    have = cp;
                }
                struct pollfd pfd = { w->fd, POLLIN, 0 };
                while (ok && have < content_len) {
                    if (poll(&pfd, 1, 15000) <= 0) { ok = 0; break; }
                    ssize_t r = read(w->fd, buf + have, content_len - have);
                    if (r < 0 && errno == EINTR) continue;
                    if (r <= 0) { ok = 0; break; }
                    have += (size_t)r;
                }
                if (!ok) {
                    stream_local_release(id, req);
                    send_err_flags(w->fd, 409, "incomplete chunk received", 0, 1, 1);
                } else if (stream_local_feed(id, req, st, en, buf, have, err, sizeof(err))) {
                    keep = can_ka && send_json_ka(w->fd, 200, "{\"ok\":true}", can_ka);
                } else {
                    stream_local_release(id, req);
                    send_err_flags(w->fd, 409, err, 0, 1, 1);
                }
                free(buf);
            } else {
                size_t buf_cap = content_len < UP_STREAM_SLICE ? content_len : UP_STREAM_SLICE;
                unsigned char *buf = buf_cap > 0 ? malloc(buf_cap) : NULL;
                int ok = (buf_cap == 0 || buf != NULL), fed_ok = 1;
                size_t pre_pos = 0, rem = content_len;
                long long cur_st = st;
                struct pollfd pfd = { w->fd, POLLIN, 0 };
                while (ok && fed_ok && rem > 0) {
                    size_t slice_want = rem < UP_STREAM_SLICE ? rem : UP_STREAM_SLICE;
                    size_t have = 0;
                    while (ok && have < slice_want) {
                        if (pre_pos < pre_len) {
                            size_t avail = pre_len - pre_pos;
                            size_t need = slice_want - have;
                            size_t cp = avail < need ? avail : need;
                            memcpy(buf + have, pre + pre_pos, cp);
                            pre_pos += cp;
                            have += cp;
                            continue;
                        }
                        if (poll(&pfd, 1, 15000) <= 0) { ok = 0; break; }
                        ssize_t r = read(w->fd, buf + have, slice_want - have);
                        if (r < 0 && errno == EINTR) continue;
                        if (r <= 0) { ok = 0; break; }
                        have += (size_t)r;
                    }
                    if (!ok) break;
                    long long slice_en = cur_st + (long long)have - 1;
                    if (!stream_local_feed(id, req, cur_st, slice_en, buf, have, err, sizeof(err))) {
                        fed_ok = 0;
                        break;
                    }
                    cur_st += (long long)have;
                    rem -= have;
                }
                free(buf);
                if (!ok) {
                    stream_local_release(id, req);
                    send_err_flags(w->fd, 409, "incomplete chunk received", 0, 1, 1);
                } else if (!fed_ok) {
                    stream_local_release(id, req);
                    send_err_flags(w->fd, 409, err, 0, 1, 1);
                } else if (next_max > 0) {
                    int nreq = 0, ndone = 0;
                    long long nstart = 0, nend = 0;
                    if (stream_local_next(id, next_max, 0, &nreq, &nstart, &nend, &ndone)) {
                        char resp[192];
                        snprintf(resp, sizeof(resp), "{\"ok\":true,\"next\":{\"req\":%d,\"start\":%lld,\"end\":%lld}}", nreq, nstart, nend);
                        keep = can_ka && send_json_ka(w->fd, 200, resp, can_ka);
                    } else if (ndone) {
                        send_json_ka(w->fd, 200, "{\"ok\":true,\"done\":true}", 0);
                    } else {
                        keep = can_ka && send_json_ka(w->fd, 200, "{\"ok\":true}", can_ka);
                    }
                } else {
                    keep = can_ka && send_json_ka(w->fd, 200, "{\"ok\":true}", can_ka);
                }
            }
        } else if (!strcmp(target, "/api/pkg/cover") && !strcmp(method, "GET")) {
            char tid[32] = "", kind[16] = "";
            query_param(query, "title_id", tid, sizeof(tid));
            query_param(query, "kind", kind, sizeof(kind));
            int is_bg = !strcmp(kind, "bg");
            size_t len = 0;
            const char *mime = NULL;
            unsigned char *img = pkg_title_cover(tid, is_bg, 1, &len, &mime);
            if (img && len > 0) {
                char hdr[256];
                int hl = snprintf(hdr, sizeof(hdr),
                                  "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                                  "Cache-Control: max-age=86400\r\nConnection: close\r\n\r\n",
                                  mime ? mime : "image/webp", len);
                if (hl > 0) send_all(w->fd, hdr, (size_t)hl);
                send_all(w->fd, img, len);
                free(img);
            } else {
                const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nCache-Control: max-age=300\r\nConnection: close\r\n\r\n";
                send_all(w->fd, nf, strlen(nf));
            }
        } else {
            send_err(w->fd, 404, "not found");
        }

        free(pre);
        pre = NULL;
        pre_len = 0;
        if (!keep) {
            free(carry);
            break;
        }
        if (!read_next_ka_req(w->fd, &carry, &carry_len, method, sizeof(method), target, sizeof(target),
                              query, sizeof(query), &content_len, &client_close)) {
            free(carry);
            break;
        }
        pre = carry;
        pre_len = carry_len;
    }

    free(pre);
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
    __atomic_store_n(&g_running, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_workers_lock);
}

void upload_stop_module(void)
{
    pthread_mutex_lock(&g_workers_lock);
    __atomic_store_n(&g_running, 0, __ATOMIC_RELEASE);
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
    jb_printf(b, ",\"dir\":");
    jb_str(b, g_up.dir);
    jb_printf(b, ",\"path\":");
    jb_str(b, g_up.final_path);
    jb_printf(b, ",\"got\":%lld,\"live_got\":%lld,\"total\":%lld,\"speed\":%.0f,\"active\":%d,\"state\":\"uploading\"}",
              g_up.contig_off, g_up.got, g_up.total, g_up.speed, g_up.active_workers);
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
