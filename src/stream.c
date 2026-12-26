#include "stream.h"
#include "dl.h"
#include "fs.h"
#include "http.h"
#include "log.h"
#include "pkg.h"
#include "torbox.h"
#include "ui_text.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define RING_SLOTS      16
#define RING_CHUNK      (4 * 1024 * 1024)
#define MAX_WORKERS     8
#define MAX_CLIENTS     6
#define MAX_TRIES       6
#define PLAYABLE_MS     5000
#define POLL_INST_MS    1000
#define META_MAX_BYTES  (4 * 1024 * 1024)

enum { ST_NONE, ST_PROBING, ST_STREAMING, ST_DONE, ST_FAILED, ST_CANCELLED };
static const char *const k_state[] = { "none", "probing", "streaming", "done", "failed", "cancelled" };

enum { SL_FREE, SL_FETCHING, SL_READY };

typedef struct {
    unsigned char *buf;
    int state;
    long long base;     /* aligned file offset, -1 if unused */
    long long len;      /* valid bytes in slot (<= RING_CHUNK) */
    int refs;           /* client threads currently reading this slot */
} slot_t;

typedef struct {
    int used, fd, done;
    pthread_t th;
    int started;
} client_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static int g_port, g_listen_fd = -1;
static volatile int g_running;
static pthread_t g_accept_th;
static int g_accept_started;

static client_t g_clients[MAX_CLIENTS];

static struct {
    int id, state, next_id;
    volatile int cancel;
    int workers_n;
    char orig_url[HTTP_URL_MAX];
    char active_url[HTTP_URL_MAX];
    char dir[FS_PATH_MAX];
    char name[256];
    char content_id[49];
    char error[192];
    int can_fallback;
    long long size;
    long long read_cursor;      /* furthest sequential offset requested by PS5 installer */
    long long net_bytes;        /* bytes fetched from upstream into RAM ring */
    long long inst_bytes;       /* bytes reported by sceAppInstUtil */
    long long retries;
    long long started_ms;
    long long playable_ms;
    int active_workers;
    double speed, avg;
    long long spd_t, spd_bytes;
    slot_t slots[RING_SLOTS];
    int has_ring;
    pthread_t coord_th;
    int coord_started;
} g_st;

static int g_worker_started[MAX_WORKERS];
static pthread_t g_worker_th[MAX_WORKERS];

int stream_is_pkg_name(const char *name)
{
    if (!name || !name[0]) return 0;
    size_t len = strcspn(name, "?#");
    if (len >= 5 && !strncasecmp(name + len - 5, ".fpkg", 5)) return 1;
    if (len >= 4 && !strncasecmp(name + len - 4, ".pkg", 4)) return 1;
    return 0;
}

static void free_ring_locked(void)
{
    for (int i = 0; i < RING_SLOTS; i++) {
        free(g_st.slots[i].buf);
        g_st.slots[i].buf = NULL;
        g_st.slots[i].state = SL_FREE;
        g_st.slots[i].base = -1;
        g_st.slots[i].len = 0;
        g_st.slots[i].refs = 0;
    }
    g_st.has_ring = 0;
}

static int alloc_ring_locked(void)
{
    free_ring_locked();
    for (int i = 0; i < RING_SLOTS; i++) {
        g_st.slots[i].buf = malloc(RING_CHUNK);
        if (!g_st.slots[i].buf) {
            free_ring_locked();
            return 0;
        }
        g_st.slots[i].state = SL_FREE;
        g_st.slots[i].base = -1;
        g_st.slots[i].len = 0;
        g_st.slots[i].refs = 0;
    }
    g_st.has_ring = 1;
    return 1;
}

static int is_torbox_source(const char *url)
{
    return strstr(url, "/requestdl?") != NULL;
}

static int resolve_upstream(int stream_id, char *out, size_t n, char *err, size_t errn)
{
    char orig[HTTP_URL_MAX];
    pthread_mutex_lock(&g_lock);
    if (g_st.id != stream_id) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    snprintf(orig, sizeof(orig), "%s", g_st.orig_url);
    pthread_mutex_unlock(&g_lock);

    if (is_torbox_source(orig)) {
        int r = tb_file_link(orig, out, n, err, errn);
        if (r == 1) {
            pthread_mutex_lock(&g_lock);
            if (g_st.id == stream_id) snprintf(g_st.active_url, sizeof(g_st.active_url), "%s", out);
            pthread_mutex_unlock(&g_lock);
            return 1;
        }
        return 0;
    }
    snprintf(out, n, "%s", orig);
    pthread_mutex_lock(&g_lock);
    if (g_st.id == stream_id) snprintf(g_st.active_url, sizeof(g_st.active_url), "%s", orig);
    pthread_mutex_unlock(&g_lock);
    return 1;
}

static int fetch_range_exact(int stream_id, long long start, long long end, unsigned char *dst, char *err, size_t errn)
{
    long long want = end - start + 1;
    char *url = malloc(HTTP_URL_MAX);
    if (!url) {
        snprintf(err, errn, "out of memory");
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    snprintf(url, HTTP_URL_MAX, "%s", g_st.active_url);
    int is_tb = is_torbox_source(g_st.orig_url);
    pthread_mutex_unlock(&g_lock);

    int ok = 0;
    for (int tries = 0; tries < MAX_TRIES && !ok; tries++) {
        pthread_mutex_lock(&g_lock);
        int stop = g_st.id != stream_id || g_st.cancel || !g_running;
        pthread_mutex_unlock(&g_lock);
        if (stop) break;

        if (tries > 0) {
            pthread_mutex_lock(&g_lock);
            if (g_st.id == stream_id) g_st.retries++;
            pthread_mutex_unlock(&g_lock);
            char fresh_err[192] = "";
            if (is_tb && resolve_upstream(stream_id, url, HTTP_URL_MAX, fresh_err, sizeof(fresh_err))) {
                log_line("stream %d: refreshed TorBox link for retry %d", stream_id, tries);
            }
            sleep_ms(tries * 400);
        }

        http_info_t info;
        http_conn_t *c = http_get(url, start, end, 1, NULL, NULL, &info, NULL, 0);
        if (!c) {
            snprintf(err, errn, "%s", info.error[0] ? info.error : "no answer");
            continue;
        }
        if (info.status != 206 && !(info.status == 200 && start == 0)) {
            snprintf(err, errn, "HTTP %d", info.status);
            http_close(c);
            continue;
        }
        long long got = 0;
        while (got < want) {
            pthread_mutex_lock(&g_lock);
            int stop2 = g_st.id != stream_id || g_st.cancel || !g_running;
            pthread_mutex_unlock(&g_lock);
            if (stop2) break;
            int n = http_read(c, (char *)dst + got, (size_t)(want - got));
            if (n <= 0) break;
            got += n;
        }
        http_close(c);
        if (got == want) {
            ok = 1;
        } else {
            snprintf(err, errn, "short read (%lld/%lld)", got, want);
        }
    }
    free(url);
    return ok;
}

static long long next_chunk_base_locked(void)
{
    long long aligned = (g_st.read_cursor / RING_CHUNK) * RING_CHUNK;
    for (int step = 0; step < RING_SLOTS; step++) {
        long long base = aligned + (long long)step * RING_CHUNK;
        if (base >= g_st.size) return -1;
        int found = 0;
        for (int i = 0; i < RING_SLOTS; i++) {
            if (g_st.slots[i].state != SL_FREE && g_st.slots[i].base == base) {
                found = 1;
                break;
            }
        }
        if (!found) return base;
    }
    return -1;
}

static void evict_old_slots_locked(void)
{
    long long aligned = (g_st.read_cursor / RING_CHUNK) * RING_CHUNK;
    for (int i = 0; i < RING_SLOTS; i++) {
        slot_t *s = &g_st.slots[i];
        if (s->state == SL_READY && s->refs == 0 && s->base >= 0 && s->base < aligned) {
            s->state = SL_FREE;
            s->base = -1;
            s->len = 0;
        }
    }
}

static void *worker_fn(void *arg)
{
    int stream_id = (int)(intptr_t)arg;
    for (;;) {
        int slot_i = -1;
        long long base = -1, end = -1;
        pthread_mutex_lock(&g_lock);
        while (g_running && !g_st.cancel && g_st.id == stream_id && g_st.state == ST_STREAMING && g_st.has_ring) {
            evict_old_slots_locked();
            base = next_chunk_base_locked();
            if (base >= 0) {
                for (int i = 0; i < RING_SLOTS; i++) {
                    if (g_st.slots[i].state == SL_FREE) {
                        slot_i = i;
                        break;
                    }
                }
            }
            if (slot_i >= 0) break;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 250000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&g_cond, &g_lock, &ts);
        }
        if (!g_running || g_st.cancel || g_st.id != stream_id || g_st.state != ST_STREAMING || !g_st.has_ring || slot_i < 0) {
            pthread_mutex_unlock(&g_lock);
            break;
        }
        end = base + RING_CHUNK - 1;
        if (end >= g_st.size) end = g_st.size - 1;
        g_st.slots[slot_i].state = SL_FETCHING;
        g_st.slots[slot_i].base = base;
        g_st.slots[slot_i].len = 0;
        unsigned char *dst = g_st.slots[slot_i].buf;
        g_st.active_workers++;
        pthread_mutex_unlock(&g_lock);

        char err[192] = "";
        int ok = fetch_range_exact(stream_id, base, end, dst, err, sizeof(err));

        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) {
            g_st.active_workers--;
            if (ok && g_st.has_ring && g_st.slots[slot_i].base == base) {
                long long got = end - base + 1;
                g_st.slots[slot_i].len = got;
                g_st.slots[slot_i].state = SL_READY;
                g_st.net_bytes += got;
            } else if (g_st.has_ring && g_st.slots[slot_i].base == base) {
                g_st.slots[slot_i].state = SL_FREE;
                g_st.slots[slot_i].base = -1;
                g_st.slots[slot_i].len = 0;
                if (!g_st.cancel && g_st.state == ST_STREAMING) {
                    snprintf(g_st.error, sizeof(g_st.error), "stream fetch failed: %s", err[0] ? err : "connection dropped");
                    g_st.state = ST_FAILED;
                    g_st.can_fallback = 1;
                    log_line("stream %d: failed at offset %lld: %s", stream_id, base, err);
                }
            }
            pthread_cond_broadcast(&g_cond);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* ---------- loopback HTTP server (127.0.0.1:8136) ---------- */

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

static int parse_range_hdr(const char *hdr, size_t len, long long total, long long *start, long long *end)
{
    char val[128];
    if (!http_header(hdr, len, "Range", val, sizeof(val))) return 0;
    const char *p = val;
    if (strncasecmp(p, "bytes=", 6) != 0) return 0;
    p += 6;
    char *q = NULL;
    long long s = strtoll(p, &q, 10);
    if (q == p || s < 0 || s >= total) return -1;
    long long e = total - 1;
    if (*q == '-') {
        q++;
        if (isdigit((unsigned char)*q)) {
            long long req_e = strtoll(q, NULL, 10);
            if (req_e >= s && req_e < total) e = req_e;
        }
    }
    *start = s;
    *end = e;
    return 1;
}

static void serve_client(int fd)
{
    char *head = malloc(8192);
    if (!head) return;
    size_t n = 0;
    char *hdr_end = NULL;
    struct pollfd pfd = { fd, POLLIN, 0 };
    while (n < 8191 && poll(&pfd, 1, 5000) > 0) {
        ssize_t r = read(fd, head + n, 8191 - n);
        if (r <= 0) break;
        n += (size_t)r;
        head[n] = 0;
        if ((hdr_end = strstr(head, "\r\n\r\n")) != NULL) break;
    }
    if (!hdr_end) {
        free(head);
        return;
    }
    char method[8] = "", path[512] = "";
    if (sscanf(head, "%7s %511s", method, path) != 2) {
        free(head);
        return;
    }
    int is_head = !strcmp(method, "HEAD");
    if (!is_head && strcmp(method, "GET") != 0) {
        free(head);
        return;
    }

    int req_id = 0;
    char leaf[64] = "";
    if (sscanf(path, "/stream/%d/%63s", &req_id, leaf) != 2) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(fd, nf, strlen(nf));
        free(head);
        return;
    }

    pthread_mutex_lock(&g_lock);
    int valid = (req_id == g_st.id && g_st.size > 0 && (g_st.state == ST_STREAMING || g_st.state == ST_PROBING));
    long long total = g_st.size;
    pthread_mutex_unlock(&g_lock);
    if (!valid) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(fd, nf, strlen(nf));
        free(head);
        return;
    }

    /* Serve pkg.json manifest */
    if (!strcmp(leaf, "pkg.json")) {
        char body[512], hdr[256];
        int bl = snprintf(body, sizeof(body),
                          "{\"originalFileSize\":%lld,\"packageDigest\":\"\",\"numberOfSplitFiles\":1,"
                          "\"pieces\":[{\"url\":\"http://127.0.0.1:%d/stream/%d/game.pkg\","
                          "\"fileOffset\":0,\"fileSize\":%lld,\"hashValue\":\"\"}]}",
                          total, g_port, req_id, total);
        int hl = snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
                          bl);
        send_all(fd, hdr, (size_t)hl);
        if (!is_head) send_all(fd, body, (size_t)bl);
        free(head);
        return;
    }

    long long start = 0, end = total - 1;
    int rstat = parse_range_hdr(head, (size_t)(hdr_end - head) + 4, total, &start, &end);
    free(head);
    if (rstat < 0) {
        char hdr[160];
        int hl = snprintf(hdr, sizeof(hdr), "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", total);
        send_all(fd, hdr, (size_t)hl);
        return;
    }

    long long clen = end - start + 1;
    char hdr[320];
    int hl;
    if (rstat == 1) {
        hl = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 206 Partial Content\r\nContent-Type: application/octet-stream\r\n"
                      "Accept-Ranges: bytes\r\nContent-Range: bytes %lld-%lld/%lld\r\n"
                      "Content-Length: %lld\r\nConnection: close\r\n\r\n",
                      start, end, total, clen);
    } else {
        hl = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                      "Accept-Ranges: bytes\r\nContent-Length: %lld\r\nConnection: close\r\n\r\n",
                      total);
    }
    if (!send_all(fd, hdr, (size_t)hl) || is_head) return;

    /* Small out-of-window metadata read (e.g. header/footer seeks) without thrashing the ring */
    pthread_mutex_lock(&g_lock);
    long long aligned = (g_st.read_cursor / RING_CHUNK) * RING_CHUNK;
    int out_of_win = (clen <= META_MAX_BYTES && (end < aligned || start >= aligned + (long long)RING_SLOTS * RING_CHUNK));
    pthread_mutex_unlock(&g_lock);
    if (out_of_win && start > 0) {
        unsigned char *tmp = malloc((size_t)clen);
        char err[128] = "";
        if (tmp && fetch_range_exact(req_id, start, end, tmp, err, sizeof(err))) {
            send_all(fd, tmp, (size_t)clen);
        }
        free(tmp);
        return;
    }

    long long cur = start;
    while (cur <= end) {
        long long cbase = (cur / RING_CHUNK) * RING_CHUNK;
        long long coff = cur - cbase;
        int slot_i = -1;
        pthread_mutex_lock(&g_lock);
        if (g_st.id != req_id || g_st.cancel || !g_running || g_st.state != ST_STREAMING) {
            pthread_mutex_unlock(&g_lock);
            break;
        }
        /* Advance sequential cursor so prefetch stays ahead */
        if (cur >= g_st.read_cursor || cur < g_st.read_cursor - (long long)RING_SLOTS * RING_CHUNK) {
            g_st.read_cursor = cur;
            pthread_cond_broadcast(&g_cond);
        }
        while (g_running && !g_st.cancel && g_st.id == req_id && g_st.state == ST_STREAMING && g_st.has_ring) {
            for (int i = 0; i < RING_SLOTS; i++) {
                if (g_st.slots[i].state == SL_READY && g_st.slots[i].base == cbase) {
                    slot_i = i;
                    break;
                }
            }
            if (slot_i >= 0) {
                g_st.slots[slot_i].refs++;
                break;
            }
            pthread_cond_broadcast(&g_cond);
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 250000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&g_cond, &g_lock, &ts);
        }
        if (slot_i < 0) {
            pthread_mutex_unlock(&g_lock);
            break;
        }
        unsigned char *src = g_st.slots[slot_i].buf + coff;
        long long avail = g_st.slots[slot_i].len - coff;
        long long rem = end - cur + 1;
        long long send_n = avail < rem ? avail : rem;
        pthread_mutex_unlock(&g_lock);

        int sent_ok = send_n > 0 && send_all(fd, src, (size_t)send_n);

        pthread_mutex_lock(&g_lock);
        if (g_st.id == req_id && g_st.has_ring) {
            g_st.slots[slot_i].refs--;
            if (cur + send_n > g_st.read_cursor) g_st.read_cursor = cur + send_n;
            evict_old_slots_locked();
            pthread_cond_broadcast(&g_cond);
        }
        pthread_mutex_unlock(&g_lock);

        if (!sent_ok) break;
        cur += send_n;
    }
}

static void *client_thread(void *arg)
{
    client_t *cl = arg;
    serve_client(cl->fd);
    close(cl->fd);
    cl->fd = -1;
    __atomic_store_n(&cl->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void reap_clients(int wait_all)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!g_clients[i].used) continue;
        if (wait_all || __atomic_load_n(&g_clients[i].done, __ATOMIC_ACQUIRE)) {
            if (g_clients[i].started) pthread_join(g_clients[i].th, NULL);
            if (g_clients[i].fd >= 0) close(g_clients[i].fd);
            memset(&g_clients[i], 0, sizeof(g_clients[i]));
            g_clients[i].fd = -1;
        }
    }
}

static void *accept_loop(void *arg)
{
    (void)arg;
    while (g_running) {
        reap_clients(0);
        struct pollfd p = { g_listen_fd, POLLIN, 0 };
        int r = poll(&p, 1, 250);
        if (r <= 0) continue;
        int c = accept(g_listen_fd, NULL, NULL);
        if (c < 0) continue;
        struct timeval tv = { .tv_sec = 15, .tv_usec = 0 };
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        tv.tv_sec = 10;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        int slot = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!g_clients[i].used) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            close(c);
            continue;
        }
        g_clients[slot].used = 1;
        g_clients[slot].fd = c;
        g_clients[slot].done = 0;
        if (!thread_start(&g_clients[slot].th, client_thread, &g_clients[slot], "strm_cli")) {
            close(c);
            g_clients[slot].used = 0;
            g_clients[slot].fd = -1;
        } else {
            g_clients[slot].started = 1;
        }
    }
    reap_clients(1);
    return NULL;
}

/* ---------- stream coordinator ---------- */

static void *coord_thread(void *arg)
{
    int stream_id = (int)(intptr_t)arg;
    char *url = malloc(HTTP_URL_MAX);
    char err[192] = "", cid[49] = "", name[256] = "", uri[256];
    long long size = 0;
    int workers_n = MAX_WORKERS;

    if (!url) {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) {
            snprintf(g_st.error, sizeof(g_st.error), "out of memory");
            g_st.state = ST_FAILED;
            g_st.can_fallback = 1;
        }
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }

    if (!resolve_upstream(stream_id, url, HTTP_URL_MAX, err, sizeof(err))) {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) {
            snprintf(g_st.error, sizeof(g_st.error), "%s", err[0] ? err : "failed to resolve link");
            g_st.state = ST_FAILED;
            g_st.can_fallback = 1;
        }
        pthread_mutex_unlock(&g_lock);
        free(url);
        return NULL;
    }

    pthread_mutex_lock(&g_lock);
    size = g_st.size;
    snprintf(name, sizeof(name), "%s", g_st.name);
    workers_n = g_st.workers_n;
    pthread_mutex_unlock(&g_lock);

    /* Probe file size & range support */
    http_info_t info;
    http_conn_t *pc = http_get(url, 0, 0, 1, NULL, NULL, &info, NULL, 0);
    if (!pc) {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) {
            snprintf(g_st.error, sizeof(g_st.error), "%s", info.error[0] ? info.error : "no answer from server");
            g_st.state = ST_FAILED;
            g_st.can_fallback = 1;
        }
        pthread_mutex_unlock(&g_lock);
        free(url);
        return NULL;
    }
    int ok_range = info.status == 206 && info.range_total > 0;
    if (ok_range) size = info.range_total;
    if (!name[0] && info.filename[0]) fs_clean_name(info.filename, name, sizeof(name));
    http_close(pc);
    free(url);

    if (!ok_range || size <= 0) {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) {
            snprintf(g_st.error, sizeof(g_st.error), "server does not support byte ranges for streaming");
            g_st.state = ST_FAILED;
            g_st.can_fallback = 1;
        }
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }

    pthread_mutex_lock(&g_lock);
    if (g_st.id != stream_id || g_st.cancel) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    g_st.size = size;
    if (name[0]) snprintf(g_st.name, sizeof(g_st.name), "%s", name);
    if (!alloc_ring_locked()) {
        snprintf(g_st.error, sizeof(g_st.error), "not enough RAM for streaming buffer");
        g_st.state = ST_FAILED;
        g_st.can_fallback = 1;
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    g_st.state = ST_STREAMING;
    g_st.started_ms = g_st.spd_t = now_ms();
    g_st.spd_bytes = 0;
    pthread_mutex_unlock(&g_lock);

    memset(g_worker_started, 0, sizeof(g_worker_started));
    for (int i = 0; i < workers_n; i++) {
        char wn[12];
        snprintf(wn, sizeof(wn), "strm_w%d", i + 1);
        g_worker_started[i] = thread_start(&g_worker_th[i], worker_fn, (void *)(intptr_t)stream_id, wn);
    }

    /* Try direct .pkg URI first; if the installer refuses (non-space error), try pkg.json manifest */
    snprintf(uri, sizeof(uri), "http://127.0.0.1:%d/stream/%d/game.pkg", g_port, stream_id);
    int accepted = pkg_install_url(uri, name, size, cid, sizeof(cid), err, sizeof(err));
    if (!accepted && !strstr(err, "space")) {
        log_line("stream %d: direct URI rejected (%s), trying pkg.json manifest", stream_id, err);
        snprintf(uri, sizeof(uri), "http://127.0.0.1:%d/stream/%d/pkg.json", g_port, stream_id);
        accepted = pkg_install_url(uri, name, size, cid, sizeof(cid), err, sizeof(err));
    }

    if (!accepted) {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id && !g_st.cancel) {
            snprintf(g_st.error, sizeof(g_st.error), "%s", err[0] ? err : "installer refused stream");
            g_st.state = ST_FAILED;
            g_st.can_fallback = 1;
        }
        pthread_cond_broadcast(&g_cond);
        pthread_mutex_unlock(&g_lock);
    } else {
        pthread_mutex_lock(&g_lock);
        if (g_st.id == stream_id) snprintf(g_st.content_id, sizeof(g_st.content_id), "%s", cid);
        pthread_mutex_unlock(&g_lock);
        log_line("stream %d: streaming %s (%lld bytes) via %s with %d workers", stream_id, name, size, uri, workers_n);

        for (;;) {
            sleep_ms(POLL_INST_MS);
            pthread_mutex_lock(&g_lock);
            int cur_state = g_st.state;
            int cancel = g_st.cancel || !g_running || g_st.id != stream_id;
            long long now = now_ms();
            long long dt = now - g_st.spd_t;
            if (dt >= 900) {
                double inst = (double)(g_st.net_bytes - g_st.spd_bytes) * 1000.0 / (double)dt;
                g_st.speed = g_st.speed > 0 ? g_st.speed * 0.6 + inst * 0.4 : inst;
                g_st.spd_bytes = g_st.net_bytes;
                g_st.spd_t = now;
            }
            long long elapsed = now - g_st.started_ms;
            if (elapsed > 0) g_st.avg = (double)g_st.net_bytes * 1000.0 / (double)elapsed;
            pthread_mutex_unlock(&g_lock);
            if (cancel || cur_state != ST_STREAMING) break;

            char status[24] = "";
            long long got = 0, total = 0;
            unsigned ecode = 0;
            if (pkg_poll_url(cid, status, sizeof(status), &got, &total, &ecode) != 0) continue;

            pthread_mutex_lock(&g_lock);
            if (g_st.id != stream_id) {
                pthread_mutex_unlock(&g_lock);
                break;
            }
            if (got > g_st.inst_bytes) g_st.inst_bytes = got;
            if (total > 0 && g_st.size <= 0) g_st.size = total;
            if (ecode != 0) {
                snprintf(g_st.error, sizeof(g_st.error), "installer error 0x%08x", ecode);
                g_st.state = ST_FAILED;
                g_st.can_fallback = 1;
                pthread_cond_broadcast(&g_cond);
                pthread_mutex_unlock(&g_lock);
                notify_ps5(ui_text(UI_PKG_FAILED), name);
                break;
            }
            int done = !strcasecmp(status, "completed");
            int playable = !strcasecmp(status, "playable") && total > 0 && got >= total;
            if (playable && !g_st.playable_ms) g_st.playable_ms = now_ms();
            if (done || (playable && now_ms() - g_st.playable_ms >= PLAYABLE_MS)) {
                g_st.state = ST_DONE;
                g_st.inst_bytes = g_st.size > 0 ? g_st.size : got;
                g_st.speed = 0;
                pthread_cond_broadcast(&g_cond);
                pthread_mutex_unlock(&g_lock);
                log_line("stream %d: done (%s)", stream_id, name);
                notify_ps5(ui_text(UI_PKG_DONE), name);
                break;
            }
            pthread_mutex_unlock(&g_lock);
        }
    }

    pthread_mutex_lock(&g_lock);
    if (g_st.id == stream_id && g_st.cancel) g_st.state = ST_CANCELLED;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);

    for (int i = 0; i < workers_n; i++) {
        if (g_worker_started[i]) {
            pthread_join(g_worker_th[i], NULL);
            g_worker_started[i] = 0;
        }
    }
    pthread_mutex_lock(&g_lock);
    free_ring_locked();
    g_st.speed = 0;
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

/* ---------- public API ---------- */

int stream_init(int port)
{
    g_port = port;
    memset(&g_st, 0, sizeof(g_st));
    g_st.next_id = 1;
    for (int i = 0; i < MAX_CLIENTS; i++) g_clients[i].fd = -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)port);
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(fd, 16) != 0) {
        log_line("stream: cannot listen on 127.0.0.1:%d (%s)", port, strerror(errno));
        close(fd);
        return 0;
    }
    g_listen_fd = fd;
    g_running = 1;
    g_accept_started = thread_start(&g_accept_th, accept_loop, NULL, "stream");
    if (!g_accept_started) {
        g_running = 0;
        close(g_listen_fd);
        g_listen_fd = -1;
        return 0;
    }
    log_line("stream: loopback proxy ready on 127.0.0.1:%d", port);
    return 1;
}

static void stop_current_coord(void)
{
    pthread_t th;
    int join = 0;
    pthread_mutex_lock(&g_lock);
    g_st.cancel = 1;
    pthread_cond_broadcast(&g_cond);
    if (g_st.coord_started) {
        th = g_st.coord_th;
        g_st.coord_started = 0;
        join = 1;
    }
    pthread_mutex_unlock(&g_lock);
    if (join) pthread_join(th, NULL);
}

void stream_stop(void)
{
    if (!g_running) return;
    stop_current_coord();
    g_running = 0;
    if (g_accept_started) {
        pthread_join(g_accept_th, NULL);
        g_accept_started = 0;
    }
    if (g_listen_fd >= 0) {
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    pthread_mutex_lock(&g_lock);
    free_ring_locked();
    pthread_mutex_unlock(&g_lock);
}

int stream_start(const char *url, const char *fallback_dir, const char *name, long long known_size, int conns,
                 char *err, size_t errn)
{
    if (!url || !url[0] || (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8))) {
        snprintf(err, errn, "the link must start with http:// or https://");
        return 0;
    }
    if (!g_running) {
        snprintf(err, errn, "streaming proxy is not running");
        return 0;
    }
    if (stream_is_active()) {
        snprintf(err, errn, "another direct streaming install is already running");
        return 0;
    }
    /* Ensure previous finished coordinator is joined cleanly */
    stop_current_coord();

    char clean_name[256] = "";
    if (name && name[0]) fs_clean_name(name, clean_name, sizeof(clean_name));
    else if (http_url_name(url, clean_name, sizeof(clean_name))) fs_clean_name(clean_name, clean_name, sizeof(clean_name));

    int workers = (conns > 0 && conns < MAX_WORKERS) ? conns : MAX_WORKERS;
    pthread_mutex_lock(&g_lock);
    int id = g_st.next_id++;
    g_st.id = id;
    g_st.state = ST_PROBING;
    g_st.cancel = 0;
    g_st.workers_n = workers;
    snprintf(g_st.orig_url, sizeof(g_st.orig_url), "%s", url);
    g_st.active_url[0] = 0;
    snprintf(g_st.dir, sizeof(g_st.dir), "%s", (fallback_dir && fallback_dir[0]) ? fallback_dir : "/data");
    snprintf(g_st.name, sizeof(g_st.name), "%s", clean_name[0] ? clean_name : "package.pkg");
    g_st.content_id[0] = 0;
    g_st.error[0] = 0;
    g_st.can_fallback = 0;
    g_st.size = known_size > 0 ? known_size : 0;
    g_st.read_cursor = 0;
    g_st.net_bytes = 0;
    g_st.inst_bytes = 0;
    g_st.retries = 0;
    g_st.playable_ms = 0;
    g_st.speed = g_st.avg = 0;
    g_st.active_workers = 0;
    g_st.coord_started = thread_start(&g_st.coord_th, coord_thread, (void *)(intptr_t)id, "stream_co");
    int ok = g_st.coord_started;
    if (!ok) {
        g_st.state = ST_FAILED;
        snprintf(g_st.error, sizeof(g_st.error), "could not start streaming thread");
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        snprintf(err, errn, "could not start streaming thread");
        return 0;
    }
    log_line("stream %d: started for %s (%d workers)", id, clean_name[0] ? clean_name : "package.pkg", workers);
    return id;
}

int stream_cancel(char *err, size_t errn)
{
    if (!stream_is_active()) {
        snprintf(err, errn, "no streaming install is running");
        return 0;
    }
    stop_current_coord();
    return 1;
}

int stream_retry(char *err, size_t errn)
{
    char *url = malloc(HTTP_URL_MAX);
    char dir[FS_PATH_MAX], name[256];
    long long size = 0;
    int workers = MAX_WORKERS;
    if (!url) {
        snprintf(err, errn, "out of memory");
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    int ok = (g_st.state == ST_FAILED || g_st.state == ST_CANCELLED) && g_st.orig_url[0];
    if (ok) {
        snprintf(url, HTTP_URL_MAX, "%s", g_st.orig_url);
        snprintf(dir, sizeof(dir), "%s", g_st.dir);
        snprintf(name, sizeof(name), "%s", g_st.name);
        size = g_st.size;
        workers = g_st.workers_n;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        free(url);
        snprintf(err, errn, "nothing to retry");
        return 0;
    }
    int r = stream_start(url, dir, name, size, workers, err, errn);
    free(url);
    return r;
}

int stream_fallback_disk(char *err, size_t errn)
{
    char *url = malloc(HTTP_URL_MAX);
    char dir[FS_PATH_MAX], name[256];
    int workers = 0;
    if (!url) {
        snprintf(err, errn, "out of memory");
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    int ok = g_st.orig_url[0] != 0 && (g_st.state == ST_FAILED || g_st.state == ST_CANCELLED || g_st.state == ST_STREAMING || g_st.state == ST_PROBING);
    if (ok) {
        snprintf(url, HTTP_URL_MAX, "%s", g_st.orig_url);
        snprintf(dir, sizeof(dir), "%s", g_st.dir);
        snprintf(name, sizeof(name), "%s", g_st.name);
        workers = g_st.workers_n;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        free(url);
        snprintf(err, errn, "no stream to move to disk download");
        return 0;
    }
    stop_current_coord();
    int id = dl_add(url, dir, name, DL_CONNS_AUTO, 1, NULL, err, errn);
    free(url);
    if (!id) return 0;
    (void)workers;
    pthread_mutex_lock(&g_lock);
    g_st.state = ST_NONE;
    g_st.orig_url[0] = 0;
    pthread_mutex_unlock(&g_lock);
    log_line("stream: fell back to disk download %d", id);
    return 1;
}

int stream_is_active(void)
{
    pthread_mutex_lock(&g_lock);
    int a = g_st.state == ST_PROBING || g_st.state == ST_STREAMING;
    pthread_mutex_unlock(&g_lock);
    return a;
}

void stream_json(jb_t *b)
{
    pthread_mutex_lock(&g_lock);
    if (g_st.state == ST_NONE) {
        jb_printf(b, "\"stream\":null");
        pthread_mutex_unlock(&g_lock);
        return;
    }
    long long eta = -1;
    if (g_st.state == ST_STREAMING && g_st.size > 0 && g_st.speed > 0 && g_st.net_bytes < g_st.size)
        eta = (long long)((double)(g_st.size - g_st.net_bytes) / g_st.speed);
    jb_printf(b, "\"stream\":{\"id\":%d,\"name\":", g_st.id);
    jb_str(b, g_st.name);
    jb_printf(b, ",\"state\":\"%s\",\"size\":%lld,\"net_bytes\":%lld,\"inst_bytes\":%lld,\"speed\":%.0f,\"avg\":%.0f,\"eta\":%lld,\"conns\":%d,\"active\":%d,\"retries\":%lld,\"can_fallback\":%s,\"error\":",
              k_state[g_st.state], g_st.size, g_st.net_bytes, g_st.inst_bytes, g_st.speed, g_st.avg, eta,
              g_st.workers_n, g_st.active_workers, g_st.retries, g_st.can_fallback ? "true" : "false");
    jb_str(b, g_st.error);
    jb_printf(b, "}");
    pthread_mutex_unlock(&g_lock);
}
