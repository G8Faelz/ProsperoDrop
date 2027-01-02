#include "premiumize.h"
#include "dl.h"
#include "fs.h"
#include "http.h"
#include "log.h"
#include "settings.h"
#include "stream.h"
#include "ui_text.h"
#include "util.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* Premiumize.me integration (REST API v1):
 * API key authentication (Authorization: Bearer <key>),
 * instant hoster & cached magnet directdl (1x direct streaming for PKG/FPKG),
 * magnet & .torrent cloud transfer queue with polling, recursive folder browsing,
 * live supported services cache, and account cloud library.
 * Only www.premiumize.me and the CDN links it returns are contacted.
 * Implemented with community testing support from Reddit user u/xxiijm. */

#define PM_API           "https://www.premiumize.me/api"
#define PM_SENTINEL      "https://www.premiumize.me/api/psdm_directdl?src="
#define PM_ITEM_SENTINEL "https://www.premiumize.me/api/psdm_item?id="
#define MAX_JOBS         16
#define LINK_MAX         4096
#define POLL_MS          2500
#define RETRY_MS         10000
#define MAX_TRIES        3
#define ANSWER_MAX       (512 * 1024)
#define SMALL_MAX        (128 * 1024)
#define MAX_HANDOFF      32

enum { J_ADDING, J_WAITING, J_CHOOSE, J_FAILED };
static const char *const k_state[] = { "adding", "waiting", "choose", "failed" };

typedef struct {
    int used, id, state, tries, conns;
    int stream_mode;             /* -1 = follow setting, 0 = disk download, 1 = direct stream */
    int managed;                 /* 1 when orchestrated by Easy Setup */
    int web;                     /* 1 = hoster link (directdl), 0 = magnet / .torrent */
    int need_password;           /* 1 when Premiumize reported password needed */
    int notified_proc;
    char transfer_id[96];
    char pm_state[32];
    char name[256], dir[FS_PATH_MAX], link[LINK_MAX], orig_link[LINK_MAX], password[256], error[192];
    double progress;             /* 0 to 1 */
    long long size, speed, next;
    int seeds;
    pm_file_t file[PM_MAX_FILES];
    int nfile;
} pm_job_t;

typedef struct {
    int id, dl_id, used_stream;
} pm_handoff_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pm_job_t g_job[MAX_JOBS];
static int g_next_id = 1;
static char g_file[FS_PATH_MAX + 24];
static volatile int g_running;
static pthread_t g_thread;
static int g_insecure;
static pm_handoff_t g_handoff[MAX_HANDOFF];
static int g_handoff_pos;

/* Hosters 30-min cache */
static char *g_hosters_json;
static long long g_hosters_at;

/* ---------- small helpers ---------- */

static void record_handoff(int job_id, int dl_id, int used_stream)
{
    if (job_id <= 0) return;
    pthread_mutex_lock(&g_lock);
    pm_handoff_t *h = &g_handoff[g_handoff_pos++ % MAX_HANDOFF];
    h->id = job_id;
    h->dl_id = dl_id;
    h->used_stream = used_stream;
    pthread_mutex_unlock(&g_lock);
}

static int is_magnet(const char *s)
{
    return s && !strncasecmp(s, "magnet:?", 8);
}

static int is_pkg_name(const char *name)
{
    if (!name) return 0;
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".pkg") || !strcasecmp(dot, ".fpkg"));
}

static int is_archive_name(const char *name)
{
    if (!name) return 0;
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".rar") || !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".7z"));
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_encode(const char *in, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; in && *in && o + 4 < n; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    if (n) out[o] = 0;
}

static void url_decode(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (; in && *in && o + 1 < n; in++) {
        if (*in == '%' && hex_val(in[1]) >= 0 && hex_val(in[2]) >= 0) {
            out[o++] = (char)((hex_val(in[1]) << 4) | hex_val(in[2]));
            in += 2;
        } else if (*in == '+') {
            out[o++] = ' ';
        } else {
            out[o++] = *in;
        }
    }
    if (n) out[o] = 0;
}

static double json_double(const char *obj, const char *key, double def)
{
    const char *v = json_get(obj, key);
    if (!v) return def;
    char *end = NULL;
    double d = strtod(v, &end);
    return end && end != v ? d : def;
}

static int strcasestr_bool(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (!strncasecmp(p, needle, nl)) return 1;
    }
    return 0;
}

static void make_directdl_sentinel(const char *orig_link, const char *password, char *out, size_t n)
{
    char *enc_l = malloc(LINK_MAX * 2);
    char enc_p[768];
    if (!enc_l) {
        if (n) out[0] = 0;
        return;
    }
    url_encode(orig_link, enc_l, LINK_MAX * 2);
    if (password && password[0]) {
        url_encode(password, enc_p, sizeof(enc_p));
        snprintf(out, n, "%s%s&pw=%s", PM_SENTINEL, enc_l, enc_p);
    } else {
        snprintf(out, n, "%s%s", PM_SENTINEL, enc_l);
    }
    free(enc_l);
}

static void make_item_sentinel(const char *item_id, char *out, size_t n)
{
    char enc[256];
    url_encode(item_id, enc, sizeof(enc));
    snprintf(out, n, "%s%s", PM_ITEM_SENTINEL, enc);
}

static int parse_directdl_sentinel(const char *url, char *orig_out, size_t on, char *pw_out, size_t pn)
{
    size_t plen = strlen(PM_SENTINEL);
    if (!url || strncmp(url, PM_SENTINEL, plen) != 0) return 0;
    const char *q = url + plen;
    const char *amp = strstr(q, "&pw=");
    if (amp) {
        size_t l = (size_t)(amp - q);
        char *tmp = malloc(l + 1);
        if (!tmp) return 0;
        memcpy(tmp, q, l);
        tmp[l] = 0;
        url_decode(tmp, orig_out, on);
        free(tmp);
        if (pw_out && pn) url_decode(amp + 4, pw_out, pn);
    } else {
        url_decode(q, orig_out, on);
        if (pw_out && pn) pw_out[0] = 0;
    }
    return orig_out[0] != 0;
}

static int parse_item_sentinel(const char *url, char *id_out, size_t n)
{
    size_t plen = strlen(PM_ITEM_SENTINEL);
    if (!url || strncmp(url, PM_ITEM_SENTINEL, plen) != 0) return 0;
    url_decode(url + plen, id_out, n);
    return id_out[0] != 0;
}

static void sanitize_name(const char *in, char *out, size_t n)
{
    const char *s = in ? in : "";
    const char *sl = strrchr(s, '/');
    const char *bs = strrchr(s, '\\');
    if (sl && sl[1]) s = sl + 1;
    if (bs && bs > s && bs[1]) s = bs + 1;
    size_t o = 0;
    for (; *s && o + 1 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            out[o++] = '_';
        else
            out[o++] = (char)c;
    }
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) o--;
    out[o] = 0;
    if (!out[0]) snprintf(out, n, "download.bin");
}

static void host_of_url(const char *url, char *out, size_t n)
{
    out[0] = 0;
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t i = 0;
    while (p[i] && p[i] != '/' && p[i] != '?' && p[i] != '#' && p[i] != ':' && i + 1 < n) {
        out[i] = (char)tolower((unsigned char)p[i]);
        i++;
    }
    out[i] = 0;
}

/* ---------- HTTP wrapper ---------- */

static int pm_http(const char *method, const char *url, const char *key,
                   const char *ctype, const char *body, size_t body_len,
                   char *out, size_t out_n, int *status, char *err, size_t errn)
{
    char auth[SETTINGS_KEY_MAX + 16];
    const char *authp = NULL;
    if (key && key[0]) {
        snprintf(auth, sizeof(auth), "Bearer %s", key);
        authp = auth;
    }
    int ok = http_call(method, url, g_insecure, authp, ctype, body, body_len, out, out_n, status, err, errn);
    if (!ok && !g_insecure && err && (strstr(err, "certificate") || strstr(err, "cert") || strstr(err, "SSL"))) {
        g_insecure = 1;
        log_line("premiumize: TLS fallback enabled for www.premiumize.me");
        ok = http_call(method, url, g_insecure, authp, ctype, body, body_len, out, out_n, status, err, errn);
    }
    /* Compatibility fallback: if Bearer auth is rejected with 401 / "Not logged in", retry once with ?apikey= */
    if (ok && key && key[0] && ((status && *status == 401) || (out && strcasestr_bool(out, "Not logged in")))) {
        char enc_key[SETTINGS_KEY_MAX * 2];
        url_encode(key, enc_key, sizeof(enc_key));
        size_t ulen = strlen(url) + strlen(enc_key) + 16;
        char *fb_url = malloc(ulen);
        if (fb_url) {
            snprintf(fb_url, ulen, "%s%capikey=%s", url, strchr(url, '?') ? '&' : '?', enc_key);
            log_line("premiumize: Bearer auth rejected (HTTP %d), retrying with apikey fallback", status ? *status : 0);
            ok = http_call(method, fb_url, g_insecure, NULL, ctype, body, body_len, out, out_n, status, err, errn);
            memset(fb_url, 0, ulen);
            free(fb_url);
        }
        memset(enc_key, 0, sizeof(enc_key));
    }
    memset(auth, 0, sizeof(auth));
    return ok;
}

static void pm_prefix_err(const char *raw, char *out, size_t outn)
{
    if (!out || outn == 0) return;
    const char *m = (raw && raw[0]) ? raw : "error";
    if (!strncasecmp(m, "Premiumize", 10)) snprintf(out, outn, "%s", m);
    else snprintf(out, outn, "Premiumize: %s", m);
}

static int pm_err_from_json(const char *body, char *msg_out, size_t mn)
{
    if (msg_out && mn) msg_out[0] = 0;
    const char *p = body ? strchr(body, '{') : NULL;
    if (!p) {
        pm_prefix_err("unexpected response", msg_out, mn);
        return 1;
    }
    char st[32] = "";
    json_str(p, "status", st, sizeof(st));
    if (!strcmp(st, "success")) return 0;
    if (msg_out && mn) {
        char raw[160] = "";
        if (json_str(p, "message", raw, sizeof(raw)) && raw[0])
            pm_prefix_err(raw, msg_out, mn);
        else
            pm_prefix_err("request failed", msg_out, mn);
    }
    return 1;
}

/* ---------- persistence ---------- */

static void save_locked(void)
{
    if (!g_file[0]) return;
    jb_t b;
    char tmp[FS_PATH_MAX + 32];
    jb_init(&b);
    jb_printf(&b, "{\"next_id\":%d,\"jobs\":[", g_next_id);
    int first = 1;
    for (int i = 0; i < MAX_JOBS; i++) {
        const pm_job_t *j = &g_job[i];
        if (!j->used || j->state == J_FAILED) continue;
        jb_printf(&b, "%s{\"id\":%d,\"state\":\"%s\",\"web\":%s,\"managed\":%s,\"stream_mode\":%d,\"conns\":%d,\"transfer_id\":",
                  first ? "" : ",", j->id, k_state[j->state], j->web ? "true" : "false",
                  j->managed ? "true" : "false", j->stream_mode, j->conns);
        jb_str(&b, j->transfer_id);
        jb_printf(&b, ",\"dir\":"); jb_str(&b, j->dir);
        jb_printf(&b, ",\"name\":"); jb_str(&b, j->name);
        jb_printf(&b, ",\"link\":"); jb_str(&b, j->link);
        jb_printf(&b, ",\"orig_link\":"); jb_str(&b, j->orig_link);
        jb_printf(&b, ",\"pm_state\":"); jb_str(&b, j->pm_state);
        jb_printf(&b, ",\"size\":%lld,\"progress\":%.4f,\"seeds\":%d,\"speed\":%lld,\"files\":[",
                  j->size, j->progress, j->seeds, j->speed);
        for (int k = 0; k < j->nfile; k++) {
            jb_printf(&b, "%s{\"id\":%d,\"size\":%lld,\"name\":", k ? "," : "", j->file[k].id, j->file[k].size);
            jb_str(&b, j->file[k].name);
            jb_printf(&b, ",\"link\":"); jb_str(&b, j->file[k].link);
            jb_printf(&b, ",\"item_id\":"); jb_str(&b, j->file[k].item_id);
            jb_printf(&b, "}");
        }
        jb_printf(&b, "]}");
        first = 0;
    }
    jb_printf(&b, "]}\n");
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_file);
    FILE *f = b.failed ? NULL : fopen(tmp, "wb");
    int ok = f && fwrite(b.buf, 1, b.len, f) == b.len;
    if (f && fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, g_file) != 0) log_line("premiumize: failed to save state");
    jb_free(&b);
}

static void load_locked(void)
{
    FILE *f = fopen(g_file, "rb");
    if (!f) return;
    char *s = calloc(1, ANSWER_MAX);
    if (!s) { fclose(f); return; }
    size_t got = fread(s, 1, ANSWER_MAX - 1, f);
    fclose(f);
    if (got == 0) { free(s); return; }
    g_next_id = (int)json_num(s, "next_id", 1);
    if (g_next_id < 1) g_next_id = 1;
    const char *p = json_get(s, "jobs"), *item;
    int idx = 0, loaded = 0;
    while (p && idx < MAX_JOBS && (p = json_next(p, &item)) != NULL) {
        pm_job_t *j = &g_job[idx++];
        memset(j, 0, sizeof(*j));
        j->used = 1;
        j->id = (int)json_num(item, "id", g_next_id++);
        char st[16] = "";
        json_str(item, "state", st, sizeof(st));
        j->state = J_WAITING;
        for (int k = 0; k < 4; k++)
            if (!strcmp(st, k_state[k])) j->state = k;
        j->web = json_bool(item, "web", 0);
        j->managed = json_bool(item, "managed", 0);
        j->stream_mode = (int)json_num(item, "stream_mode", -1);
        j->conns = (int)json_num(item, "conns", 0);
        json_str(item, "transfer_id", j->transfer_id, sizeof(j->transfer_id));
        json_str(item, "dir", j->dir, sizeof(j->dir));
        json_str(item, "name", j->name, sizeof(j->name));
        json_str(item, "link", j->link, sizeof(j->link));
        json_str(item, "orig_link", j->orig_link, sizeof(j->orig_link));
        json_str(item, "pm_state", j->pm_state, sizeof(j->pm_state));
        j->size = json_num(item, "size", 0);
        j->progress = json_double(item, "progress", 0.0);
        j->seeds = (int)json_num(item, "seeds", 0);
        j->speed = json_num(item, "speed", 0);
        const char *fp = json_get(item, "files"), *fi;
        while (fp && j->nfile < PM_MAX_FILES && (fp = json_next(fp, &fi)) != NULL) {
            pm_file_t *pf = &j->file[j->nfile++];
            pf->id = (int)json_num(fi, "id", j->nfile);
            pf->size = json_num(fi, "size", 0);
            json_str(fi, "name", pf->name, sizeof(pf->name));
            json_str(fi, "link", pf->link, sizeof(pf->link));
            json_str(fi, "item_id", pf->item_id, sizeof(pf->item_id));
        }
        if (j->id >= g_next_id) g_next_id = j->id + 1;
        loaded++;
    }
    free(s);
    log_line("premiumize: %d link(s) in the list", loaded);
}

static pm_job_t *find_locked(int id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (g_job[i].used && g_job[i].id == id) return &g_job[i];
    return NULL;
}

static void fail_locked(pm_job_t *j, const char *err)
{
    j->state = J_FAILED;
    pm_prefix_err(err && err[0] ? err : "request failed", j->error, sizeof(j->error));
    memset(j->password, 0, sizeof(j->password));
    log_line("premiumize %d: failed: %s", j->id, j->error);
    save_locked();
}

/* ---------- handoff to stream or disk download ---------- */

static int handoff_file(int job_id, const char *sentinel, const char *orig_link, const char *name,
                        long long size, const char *dir, int conns, int stream_mode, int managed,
                        char *err, size_t errn)
{
    char safe[256];
    sanitize_name(name, safe, sizeof(safe));
    int want_stream = (stream_mode == 1) || (stream_mode < 0 && settings_pkg_stream_install());

    if (want_stream && is_pkg_name(safe)) {
        if (stream_start(sentinel, dir, safe, size, conns == DL_CONNS_AUTO ? 0 : conns, err, errn)) {
            record_handoff(job_id, 0, 1);
            log_line("premiumize %d: started direct streaming install for %s", job_id, safe);
            return 1;
        }
        log_line("premiumize %d: direct stream unavailable (%s), falling back to disk", job_id, err);
    }

    int use_conns = conns > 0 ? conns : DL_CONNS_AUTO;
    int dl_id = dl_add_sized(sentinel, dir, safe, size > 0 ? size : 0, use_conns, 1, NULL, err, errn);
    if (dl_id <= 0) return 0;
    dl_set_origin(dl_id, orig_link, "premiumize");
    if (managed) dl_set_managed(dl_id, 1);
    record_handoff(job_id, dl_id, 0);
    log_line("premiumize %d: queued download %d for %s (%lld bytes)", job_id, dl_id, safe, size);
    return dl_id;
}

static int pick_best_managed_file(const pm_file_t *files, int nf)
{
    int best_pkg = -1, best_arc = -1, best_any = 0;
    long long sz_pkg = -1, sz_arc = -1, sz_any = -1;
    for (int i = 0; i < nf; i++) {
        if (is_pkg_name(files[i].name) && files[i].size > sz_pkg) {
            best_pkg = i;
            sz_pkg = files[i].size;
        }
        if (is_archive_name(files[i].name) && files[i].size > sz_arc) {
            best_arc = i;
            sz_arc = files[i].size;
        }
        if (files[i].size > sz_any) {
            best_any = i;
            sz_any = files[i].size;
        }
    }
    if (best_pkg >= 0) return best_pkg;
    if (best_arc >= 0) return best_arc;
    return best_any;
}

/* ---------- directdl & item details ---------- */

static int item_details_call(const char *key, const char *item_id,
                             char *dl_url, size_t un, char *name_out, size_t nn, long long *size_out,
                             char *err, size_t errn)
{
    if (dl_url && un) dl_url[0] = 0;
    if (name_out && nn) name_out[0] = 0;
    if (size_out) *size_out = 0;
    char enc[256], url[512];
    url_encode(item_id, enc, sizeof(enc));
    snprintf(url, sizeof(url), PM_API "/item/details?id=%s", enc);
    char *resp = malloc(SMALL_MAX);
    if (!resp) { snprintf(err, errn, "out of memory"); return 0; }
    int st = 0;
    int ok = pm_http("GET", url, key, NULL, NULL, 0, resp, SMALL_MAX, &st, err, errn);
    if (!ok) { free(resp); return 0; }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        /* Note: /item/details on Premiumize returns the item fields directly (no "status" key on success). */
        char chk[1024] = "";
        if ((!json_str(resp, "link", chk, sizeof(chk)) || !chk[0]) &&
            (!json_str(resp, "stream_link", chk, sizeof(chk)) || !chk[0])) {
            snprintf(err, errn, "%s", emsg[0] ? emsg : "Premiumize: item details failed");
            free(resp);
            return 0;
        }
    }
    if (dl_url && un) {
        if (!json_str(resp, "link", dl_url, un) || !dl_url[0])
            json_str(resp, "stream_link", dl_url, un);
    }
    if (name_out && nn) json_str(resp, "name", name_out, nn);
    if (size_out) *size_out = json_num(resp, "size", 0);
    free(resp);
    if (dl_url && un && !dl_url[0]) {
        snprintf(err, errn, "Premiumize returned no download link");
        return 0;
    }
    return 1;
}

/* Calls POST /transfer/directdl. Populates files[0..*cnt) when files!=NULL,
 * or fills dl_url/name_out/size_out with the primary file. Returns 1 on success. */
static int directdl_call(const char *key, const char *src, const char *password,
                         pm_file_t *files, int *cnt,
                         char *dl_url, size_t un, char *name_out, size_t nn, long long *size_out,
                         int *need_pw, char *err, size_t errn)
{
    if (cnt) *cnt = 0;
    if (need_pw) *need_pw = 0;
    if (dl_url && un) dl_url[0] = 0;
    if (name_out && nn) name_out[0] = 0;
    if (size_out) *size_out = 0;

    char *enc_s = malloc(LINK_MAX * 2);
    if (!enc_s) { snprintf(err, errn, "out of memory"); return 0; }
    char enc_p[768];
    url_encode(src, enc_s, LINK_MAX * 2);
    size_t body_cap = strlen(enc_s) + 1024;
    char *body = malloc(body_cap);
    char *resp = malloc(ANSWER_MAX);
    if (!body || !resp) {
        free(enc_s); free(body); free(resp);
        snprintf(err, errn, "out of memory");
        return 0;
    }
    if (password && password[0]) {
        url_encode(password, enc_p, sizeof(enc_p));
        snprintf(body, body_cap, "src=%s&password=%s", enc_s, enc_p);
    } else {
        snprintf(body, body_cap, "src=%s", enc_s);
    }
    free(enc_s);

    int st = 0;
    int ok = pm_http("POST", PM_API "/transfer/directdl", key, "application/x-www-form-urlencoded",
                     body, strlen(body), resp, ANSWER_MAX, &st, err, errn);
    free(body);
    if (!ok) { free(resp); return 0; }

    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        if (need_pw && (strcasestr_bool(emsg, "password") || strcasestr_bool(emsg, "passphrase")))
            *need_pw = 1;
        snprintf(err, errn, "%s", emsg[0] ? emsg : "Premiumize directdl failed");
        free(resp);
        return 0;
    }

    char loc[1024] = "", fn[256] = "";
    long long fs = json_num(resp, "filesize", 0);
    json_str(resp, "location", loc, sizeof(loc));
    json_str(resp, "filename", fn, sizeof(fn));

    const char *carr = json_get(resp, "content"), *ci;
    int n = 0;
    if (carr && *carr == '[' && files && cnt) {
        while (n < PM_MAX_FILES && (carr = json_next(carr, &ci)) != NULL) {
            if (*ci != '{') continue;
            char lnk[1024] = "", path[256] = "";
            if (!json_str(ci, "link", lnk, sizeof(lnk)) || !lnk[0])
                json_str(ci, "stream_link", lnk, sizeof(lnk));
            if (!lnk[0]) continue;
            json_str(ci, "path", path, sizeof(path));
            if (!path[0]) json_str(ci, "name", path, sizeof(path));
            pm_file_t *pf = &files[n];
            memset(pf, 0, sizeof(*pf));
            pf->id = n + 1;
            pf->size = json_num(ci, "size", 0);
            snprintf(pf->name, sizeof(pf->name), "%s", path[0] ? path : "file");
            snprintf(pf->link, sizeof(pf->link), "%s", lnk);
            n++;
        }
        *cnt = n;
    }

    if (n == 0 && loc[0]) {
        if (files && cnt) {
            pm_file_t *pf = &files[0];
            memset(pf, 0, sizeof(*pf));
            pf->id = 1;
            pf->size = fs;
            snprintf(pf->name, sizeof(pf->name), "%s", fn[0] ? fn : "download.bin");
            snprintf(pf->link, sizeof(pf->link), "%s", loc);
            *cnt = 1;
            n = 1;
        }
        if (dl_url && un) snprintf(dl_url, un, "%s", loc);
        if (name_out && nn) snprintf(name_out, nn, "%s", fn);
        if (size_out) *size_out = fs;
    } else if (!loc[0] && carr && *carr == '[' && (dl_url || name_out || size_out)) {
        const char *scan = carr, *ci2;
        char best_pkg_url[1024] = "", best_pkg_nm[256] = "";
        char best_arc_url[1024] = "", best_arc_nm[256] = "";
        char best_any_url[1024] = "", best_any_nm[256] = "";
        long long best_pkg_sz = -1, best_arc_sz = -1, best_any_sz = -1;
        while ((scan = json_next(scan, &ci2)) != NULL) {
            if (*ci2 != '{') continue;
            char lnk[1024] = "", path[256] = "";
            if (!json_str(ci2, "link", lnk, sizeof(lnk)) || !lnk[0])
                json_str(ci2, "stream_link", lnk, sizeof(lnk));
            if (!lnk[0]) continue;
            json_str(ci2, "path", path, sizeof(path));
            if (!path[0]) json_str(ci2, "name", path, sizeof(path));
            long long sz = json_num(ci2, "size", 0);
            if (is_pkg_name(path) && sz > best_pkg_sz) {
                best_pkg_sz = sz;
                snprintf(best_pkg_url, sizeof(best_pkg_url), "%s", lnk);
                snprintf(best_pkg_nm, sizeof(best_pkg_nm), "%s", path);
            }
            if (is_archive_name(path) && sz > best_arc_sz) {
                best_arc_sz = sz;
                snprintf(best_arc_url, sizeof(best_arc_url), "%s", lnk);
                snprintf(best_arc_nm, sizeof(best_arc_nm), "%s", path);
            }
            if (sz > best_any_sz) {
                best_any_sz = sz;
                snprintf(best_any_url, sizeof(best_any_url), "%s", lnk);
                snprintf(best_any_nm, sizeof(best_any_nm), "%s", path);
            }
        }
        const char *pick_url = best_pkg_sz >= 0 ? best_pkg_url : (best_arc_sz >= 0 ? best_arc_url : best_any_url);
        const char *pick_nm = best_pkg_sz >= 0 ? best_pkg_nm : (best_arc_sz >= 0 ? best_arc_nm : best_any_nm);
        long long pick_sz = best_pkg_sz >= 0 ? best_pkg_sz : (best_arc_sz >= 0 ? best_arc_sz : (best_any_sz >= 0 ? best_any_sz : 0));
        if (dl_url && un && pick_url[0]) snprintf(dl_url, un, "%s", pick_url);
        if (name_out && nn && pick_nm[0]) snprintf(name_out, nn, "%s", pick_nm);
        if (size_out) *size_out = pick_sz;
    }

    free(resp);
    if (files && cnt && *cnt == 0) {
        snprintf(err, errn, "Premiumize returned no downloadable files");
        return 0;
    }
    if (dl_url && un && !dl_url[0]) {
        snprintf(err, errn, "Premiumize returned no download link");
        return 0;
    }
    return 1;
}

int pm_file_link(const char *url, char *out, size_t n, char *err, size_t errn)
{
    char orig[LINK_MAX], pw[256], item_id[128], key[SETTINGS_KEY_MAX];
    int is_item = parse_item_sentinel(url, item_id, sizeof(item_id));
    int is_dl = !is_item && parse_directdl_sentinel(url, orig, sizeof(orig), pw, sizeof(pw));
    if (!is_item && !is_dl) return 0;
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        memset(pw, 0, sizeof(pw));
        return -1;
    }
    int ok = 0;
    if (is_item) {
        ok = item_details_call(key, item_id, out, n, NULL, 0, NULL, err, errn);
    } else {
        ok = directdl_call(key, orig, pw, NULL, NULL, out, n, NULL, 0, NULL, NULL, err, errn);
    }
    memset(key, 0, sizeof(key));
    memset(pw, 0, sizeof(pw));
    if (!ok) return -1;
    char h[128];
    host_of_url(out, h, sizeof(h));
    log_line("premiumize: a file link was given (%s)", h[0] ? h : "?");
    return 1;
}

int pm_resolve_direct(const char *link, const char *password, char *out_url, size_t un, long long *out_size,
                      char *err, size_t errn)
{
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    if (!settings_pm_licensed()) {
        memset(key, 0, sizeof(key));
        snprintf(err, errn, "Premiumize free/expired plan cannot unlock links");
        return 0;
    }
    int ok = directdl_call(key, link, password, NULL, NULL, out_url, un, NULL, 0, out_size, NULL, err, errn);
    memset(key, 0, sizeof(key));
    return ok;
}

/* ---------- recursive folder listing ---------- */

static int fetch_folder_files_rec(const char *key, const char *folder_id, int depth,
                                  pm_file_t *out, int *cnt, char *err, size_t errn)
{
    if (depth > 3 || *cnt >= PM_MAX_FILES) return 1;
    char url[512];
    if (folder_id && folder_id[0]) {
        char enc[256];
        url_encode(folder_id, enc, sizeof(enc));
        snprintf(url, sizeof(url), PM_API "/folder/list?id=%s", enc);
    } else {
        snprintf(url, sizeof(url), PM_API "/folder/list");
    }
    char *resp = malloc(ANSWER_MAX);
    if (!resp) { snprintf(err, errn, "out of memory"); return 0; }
    int st = 0;
    int ok = pm_http("GET", url, key, NULL, NULL, 0, resp, ANSWER_MAX, &st, err, errn);
    if (!ok) { free(resp); return 0; }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        snprintf(err, errn, "%s", emsg[0] ? emsg : "failed to list Premiumize folder");
        free(resp);
        return 0;
    }
    /* Copy subfolder IDs before recursing so we don't hold resp during recursion */
    char (*sub_ids)[96] = calloc(32, 96);
    int n_sub = 0;
    const char *arr = json_get(resp, "content"), *ci;
    if (arr && *arr == '[') {
        while ((arr = json_next(arr, &ci)) != NULL) {
            if (*ci != '{') continue;
            char typ[32] = "", id[96] = "", nm[256] = "", lnk[1024] = "";
            json_str(ci, "type", typ, sizeof(typ));
            json_str(ci, "id", id, sizeof(id));
            json_str(ci, "name", nm, sizeof(nm));
            if (!strcmp(typ, "folder") && id[0]) {
                if (sub_ids && n_sub < 32) snprintf(sub_ids[n_sub++], 96, "%s", id);
            } else if (!strcmp(typ, "file") && *cnt < PM_MAX_FILES) {
                if (!json_str(ci, "link", lnk, sizeof(lnk)) || !lnk[0])
                    json_str(ci, "stream_link", lnk, sizeof(lnk));
                pm_file_t *pf = &out[*cnt];
                memset(pf, 0, sizeof(*pf));
                pf->id = *cnt + 1;
                pf->size = json_num(ci, "size", 0);
                snprintf(pf->name, sizeof(pf->name), "%s", nm[0] ? nm : "file");
                snprintf(pf->link, sizeof(pf->link), "%s", lnk);
                snprintf(pf->item_id, sizeof(pf->item_id), "%s", id);
                (*cnt)++;
            }
        }
    }
    free(resp);
    for (int i = 0; i < n_sub && *cnt < PM_MAX_FILES; i++) {
        (void)fetch_folder_files_rec(key, sub_ids[i], depth + 1, out, cnt, err, errn);
    }
    free(sub_ids);
    return 1;
}

/* ---------- user key check ---------- */

int pm_check_key(const char *key, char *err, size_t errn)
{
    if (!key || !key[0]) { snprintf(err, errn, "API key is required"); return 0; }
    char *resp = malloc(SMALL_MAX);
    if (!resp) { snprintf(err, errn, "out of memory"); return 0; }
    int st = 0;
    int ok = pm_http("GET", PM_API "/account/info", key, NULL, NULL, 0, resp, SMALL_MAX, &st, err, errn);
    if (!ok) { free(resp); return 0; }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        snprintf(err, errn, "%s", emsg[0] ? emsg : "invalid Premiumize API key");
        free(resp);
        return 0;
    }
    char user[64] = "";
    if (!json_str(resp, "customer_id", user, sizeof(user)) || !user[0]) {
        long long cid = json_num(resp, "customer_id", 0);
        if (cid > 0) snprintf(user, sizeof(user), "ID %lld", cid);
    }
    long long until = json_num(resp, "premium_until", 0);
    long long now_s = (long long)time(NULL);
    int prem = until > now_s;
    int days = prem ? (int)((until - now_s + 86399) / 86400) : 0;
    free(resp);
    char saved[SETTINGS_KEY_MAX];
    if (settings_pm_key(saved, sizeof(saved)) && !strcmp(saved, key))
        settings_set_pm_license(prem, days, user);
    log_line("premiumize: user=%s premium=%d days=%d (HTTP %d)", user[0] ? user : "?", prem, days, st);
    return 1;
}

/* ---------- live hosters (30 min cache) ---------- */

static void append_host_unique(jb_t *b, int *first, const char *dom, char (*seen)[64], int *seen_n, int seen_max)
{
    if (!dom || !dom[0]) return;
    while (*dom == '*' || *dom == '.' || isspace((unsigned char)*dom)) dom++;
    if (!strncasecmp(dom, "www.", 4)) dom += 4;
    char clean[64];
    size_t o = 0;
    for (const char *p = dom; *p && o + 1 < sizeof(clean); p++) {
        char c = (char)tolower((unsigned char)*p);
        if (isalnum((unsigned char)c) || c == '.' || c == '-') clean[o++] = c;
    }
    clean[o] = 0;
    if (!clean[0] || !strchr(clean, '.')) return;
    for (int i = 0; i < *seen_n; i++)
        if (!strcmp(seen[i], clean)) return;
    if (*seen_n < seen_max) snprintf(seen[(*seen_n)++], 64, "%s", clean);
    if (!*first) jb_printf(b, ",");
    *first = 0;
    jb_str(b, clean);
}

static void collect_str_array(const char *arr, jb_t *up, int *f_up, char (*seen)[64], int *n_up, int max_seen)
{
    if (!arr || *arr != '[') return;
    const char *p = arr, *item;
    char dom[64];
    while ((p = json_next(p, &item)) != NULL) {
        if (json_str_at(item, dom, sizeof(dom)) && dom[0])
            append_host_unique(up, f_up, dom, seen, n_up, max_seen);
    }
}

static const char *skip_json_val(const char *p)
{
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        if (*p == '"') p++;
        return p;
    }
    if (*p == '[' || *p == '{') {
        char open = *p, close = (open == '[') ? ']' : '}';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p++;
                while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
                if (*p == '"') p++;
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static void collect_obj_hosts(const char *obj, int include_values, jb_t *up, int *f_up, char (*seen)[64], int *n_up, int max_seen)
{
    if (!obj || *obj != '{') return;
    const char *p = obj + 1;
    while (*p && *p != '}') {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')) p++;
        if (*p != '"') break;
        const char *kstart = p + 1;
        p++;
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        char key[64];
        size_t kl = (size_t)(p - kstart);
        if (kl >= sizeof(key)) kl = sizeof(key) - 1;
        memcpy(key, kstart, kl);
        key[kl] = 0;
        if (*p == '"') p++;
        append_host_unique(up, f_up, key, seen, n_up, max_seen);
        while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ':')) p++;
        if (include_values) {
            if (*p == '"') {
                char val[64];
                if (json_str_at(p, val, sizeof(val)) && val[0])
                    append_host_unique(up, f_up, val, seen, n_up, max_seen);
            } else if (*p == '[') {
                collect_str_array(p, up, f_up, seen, n_up, max_seen);
            }
        }
        p = skip_json_val(p);
    }
}

void pm_hosters_json(jb_t *b, int force_refresh)
{
    long long now = now_ms();
    pthread_mutex_lock(&g_lock);
    if (!force_refresh && g_hosters_json && now - g_hosters_at < 30LL * 60 * 1000) {
        jb_printf(b, "%s", g_hosters_json);
        pthread_mutex_unlock(&g_lock);
        return;
    }
    pthread_mutex_unlock(&g_lock);

    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        pthread_mutex_lock(&g_lock);
        if (g_hosters_json) jb_printf(b, "%s", g_hosters_json);
        else jb_printf(b, "{\"live\":false,\"up\":[],\"down\":[]}");
        pthread_mutex_unlock(&g_lock);
        return;
    }

    char *resp = malloc(ANSWER_MAX);
    char err[128] = "";
    int st = 0;
    int ok = resp && pm_http("GET", PM_API "/services/list", key, NULL, NULL, 0, resp, ANSWER_MAX, &st, err, sizeof(err));
    memset(key, 0, sizeof(key));
    if (!ok || st != 200) {
        free(resp);
        pthread_mutex_lock(&g_lock);
        if (g_hosters_json) jb_printf(b, "%s", g_hosters_json);
        else jb_printf(b, "{\"live\":false,\"up\":[],\"down\":[]}");
        pthread_mutex_unlock(&g_lock);
        return;
    }

    jb_t up;
    jb_init(&up);
    int f_up = 1, n_up = 0;
    const int MAX_SEEN = 1024;
    char (*seen_up)[64] = calloc((size_t)MAX_SEEN, 64);
    if (seen_up) {
        collect_str_array(json_get(resp, "directdl"), &up, &f_up, seen_up, &n_up, MAX_SEEN);
        collect_str_array(json_get(resp, "queue"), &up, &f_up, seen_up, &n_up, MAX_SEEN);
        collect_str_array(json_get(resp, "cache"), &up, &f_up, seen_up, &n_up, MAX_SEEN);
        collect_str_array(json_get(resp, "services"), &up, &f_up, seen_up, &n_up, MAX_SEEN);
        collect_obj_hosts(json_get(resp, "aliases"), 1, &up, &f_up, seen_up, &n_up, MAX_SEEN);
        collect_obj_hosts(json_get(resp, "fairusefactor"), 0, &up, &f_up, seen_up, &n_up, MAX_SEEN);
    }
    free(seen_up);
    free(resp);

    jb_t out;
    jb_init(&out);
    jb_printf(&out, "{\"live\":true,\"up\":[%s],\"down\":[]}", up.buf ? up.buf : "");
    jb_free(&up);
    if (!out.failed && out.buf) {
        pthread_mutex_lock(&g_lock);
        free(g_hosters_json);
        g_hosters_json = strdup(out.buf);
        g_hosters_at = now;
        pthread_mutex_unlock(&g_lock);
        jb_printf(b, "%s", out.buf);
        log_line("premiumize: hosters refreshed (%d up)", n_up);
    } else {
        jb_printf(b, "{\"live\":false,\"up\":[],\"down\":[]}");
    }
    jb_free(&out);
}

/* ---------- job worker steps ---------- */

static void finish_file_list(const pm_job_t *copy, pm_file_t *files, int nf, const char *fallback_name)
{
    char err[192] = "";
    if (nf <= 0) {
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, "Premiumize returned no downloadable files");
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (nf == 1 || copy->managed) {
        int pick = (nf == 1) ? 0 : pick_best_managed_file(files, nf);
        char sentinel[HTTP_URL_MAX];
        if (files[pick].item_id[0]) make_item_sentinel(files[pick].item_id, sentinel, sizeof(sentinel));
        else if (copy->web || nf == 1) make_directdl_sentinel(copy->link, copy->password, sentinel, sizeof(sentinel));
        else snprintf(sentinel, sizeof(sentinel), "%s", files[pick].link);
        int handed = handoff_file(copy->id, sentinel, copy->orig_link[0] ? copy->orig_link : files[pick].link,
                                  files[pick].name[0] ? files[pick].name : fallback_name,
                                  files[pick].size, copy->dir, copy->conns, copy->stream_mode, copy->managed,
                                  err, sizeof(err));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) {
            if (handed > 0) {
                memset(j->password, 0, sizeof(j->password));
                j->used = 0;
                save_locked();
            } else {
                fail_locked(j, err[0] ? err : "could not start download");
            }
        }
        pthread_mutex_unlock(&g_lock);
        return;
    }
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(copy->id);
    if (j) {
        j->state = J_CHOOSE;
        j->progress = 1.0;
        j->nfile = nf;
        long long total = 0;
        for (int k = 0; k < nf; k++) {
            j->file[k] = files[k];
            if (files[k].size > 0) total += files[k].size;
        }
        if (fallback_name && fallback_name[0]) snprintf(j->name, sizeof(j->name), "%s", fallback_name);
        if (total > 0) j->size = total;
        snprintf(j->pm_state, sizeof(j->pm_state), "ready");
        save_locked();
    }
    pthread_mutex_unlock(&g_lock);
}

static void step_add(const pm_job_t *copy)
{
    char key[SETTINGS_KEY_MAX], err[192] = "";
    if (!settings_pm_key(key, sizeof(key))) {
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, "no Premiumize API key saved");
        pthread_mutex_unlock(&g_lock);
        return;
    }

    /* Try directdl first for both web links AND cached magnets */
    pm_file_t *files = calloc(PM_MAX_FILES, sizeof(*files));
    int nf = 0, need_pw = 0;
    if (files && directdl_call(key, copy->link, copy->password, files, &nf, NULL, 0, NULL, 0, NULL,
                               &need_pw, err, sizeof(err)) && nf > 0) {
        memset(key, 0, sizeof(key));
        finish_file_list(copy, files, nf, copy->name);
        free(files);
        return;
    }
    free(files);

    if (copy->web) {
        memset(key, 0, sizeof(key));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) {
            j->need_password = need_pw;
            fail_locked(j, err[0] ? err : "Premiumize directdl failed");
        }
        pthread_mutex_unlock(&g_lock);
        return;
    }

    /* Uncached magnet: queue cloud transfer via POST /transfer/create */
    char *enc_m = malloc(LINK_MAX * 2);
    if (!enc_m) { memset(key, 0, sizeof(key)); return; }
    url_encode(copy->link, enc_m, LINK_MAX * 2);
    size_t body_cap = strlen(enc_m) + 128;
    char *body = malloc(body_cap);
    char *resp = malloc(SMALL_MAX);
    if (!body || !resp) {
        free(enc_m); free(body); free(resp); memset(key, 0, sizeof(key));
        return;
    }
    snprintf(body, body_cap, "src=%s", enc_m);
    free(enc_m);
    int st = 0;
    int ok = pm_http("POST", PM_API "/transfer/create", key, "application/x-www-form-urlencoded",
                     body, strlen(body), resp, SMALL_MAX, &st, err, sizeof(err));
    free(body);
    memset(key, 0, sizeof(key));
    if (!ok) {
        free(resp);
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j && ++j->tries >= MAX_TRIES) fail_locked(j, err);
        else if (j) j->next = now_ms() + RETRY_MS;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        free(resp);
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, emsg[0] ? emsg : "magnet rejected by Premiumize");
        pthread_mutex_unlock(&g_lock);
        return;
    }
    char tid[96] = "", tname[256] = "";
    json_str(resp, "id", tid, sizeof(tid));
    json_str(resp, "name", tname, sizeof(tname));
    free(resp);
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(copy->id);
    if (j) {
        if (tid[0]) {
            snprintf(j->transfer_id, sizeof(j->transfer_id), "%s", tid);
            j->state = J_WAITING;
            j->next = now_ms() + 1000;
            snprintf(j->pm_state, sizeof(j->pm_state), "queued");
            if (tname[0]) snprintf(j->name, sizeof(j->name), "%s", tname);
            log_line("premiumize %d: transfer accepted (id=%s)", j->id, tid);
            save_locked();
        } else {
            fail_locked(j, "Premiumize returned no transfer id");
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static void step_follow(const pm_job_t *copy)
{
    char key[SETTINGS_KEY_MAX], err[192] = "";
    if (!settings_pm_key(key, sizeof(key))) return;
    char *resp = malloc(ANSWER_MAX);
    if (!resp) { memset(key, 0, sizeof(key)); return; }
    int st = 0;
    int ok = pm_http("GET", PM_API "/transfer/list", key, NULL, NULL, 0, resp, ANSWER_MAX, &st, err, sizeof(err));
    if (!ok) {
        free(resp); memset(key, 0, sizeof(key));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) j->next = now_ms() + RETRY_MS;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        free(resp); memset(key, 0, sizeof(key));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, emsg[0] ? emsg : "transfer status failed");
        pthread_mutex_unlock(&g_lock);
        return;
    }

    const char *arr = json_get(resp, "transfers"), *item;
    int found = 0;
    char tstat[32] = "", tname[256] = "", tmsg[192] = "", fid[96] = "", folid[96] = "";
    double prog = 0.0;
    if (arr && *arr == '[') {
        while ((arr = json_next(arr, &item)) != NULL) {
            char tid[96] = "";
            if (json_str(item, "id", tid, sizeof(tid)) && !strcmp(tid, copy->transfer_id)) {
                found = 1;
                json_str(item, "status", tstat, sizeof(tstat));
                json_str(item, "name", tname, sizeof(tname));
                json_str(item, "message", tmsg, sizeof(tmsg));
                json_str(item, "file_id", fid, sizeof(fid));
                json_str(item, "folder_id", folid, sizeof(folid));
                prog = json_double(item, "progress", 0.0);
                break;
            }
        }
    }
    free(resp);

    if (!found) {
        memset(key, 0, sizeof(key));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, "transfer not found in Premiumize queue");
        pthread_mutex_unlock(&g_lock);
        return;
    }

    if (!strcasecmp(tstat, "error") || !strcasecmp(tstat, "deleted") || !strcasecmp(tstat, "timeout")) {
        memset(key, 0, sizeof(key));
        pthread_mutex_lock(&g_lock);
        pm_job_t *j = find_locked(copy->id);
        if (j) fail_locked(j, tmsg[0] ? tmsg : (tstat[0] ? tstat : "Premiumize transfer error"));
        pthread_mutex_unlock(&g_lock);
        return;
    }

    if (!strcasecmp(tstat, "finished") || !strcasecmp(tstat, "seeding")) {
        if (fid[0]) {
            char dl_url[1024] = "", fn[256] = "";
            long long sz = 0;
            int gotd = item_details_call(key, fid, dl_url, sizeof(dl_url), fn, sizeof(fn), &sz, err, sizeof(err));
            memset(key, 0, sizeof(key));
            if (!gotd) {
                pthread_mutex_lock(&g_lock);
                pm_job_t *j = find_locked(copy->id);
                if (j) fail_locked(j, err[0] ? err : "Premiumize item details failed");
                pthread_mutex_unlock(&g_lock);
                return;
            }
            char sentinel[HTTP_URL_MAX];
            make_item_sentinel(fid, sentinel, sizeof(sentinel));
            int handed = handoff_file(copy->id, sentinel, copy->orig_link[0] ? copy->orig_link : dl_url,
                                      fn[0] ? fn : (tname[0] ? tname : copy->name), sz,
                                      copy->dir, copy->conns, copy->stream_mode, copy->managed, err, sizeof(err));
            pthread_mutex_lock(&g_lock);
            pm_job_t *j = find_locked(copy->id);
            if (j) {
                if (handed > 0) { j->used = 0; save_locked(); }
                else fail_locked(j, err);
            }
            pthread_mutex_unlock(&g_lock);
            return;
        }
        if (folid[0]) {
            pm_file_t *files = calloc(PM_MAX_FILES, sizeof(*files));
            int nf = 0;
            int gotf = files && fetch_folder_files_rec(key, folid, 0, files, &nf, err, sizeof(err));
            memset(key, 0, sizeof(key));
            if (!gotf || nf <= 0) {
                free(files);
                pthread_mutex_lock(&g_lock);
                pm_job_t *j = find_locked(copy->id);
                if (j) fail_locked(j, err[0] ? err : "transfer folder has no downloadable files");
                pthread_mutex_unlock(&g_lock);
                return;
            }
            finish_file_list(copy, files, nf, tname[0] ? tname : copy->name);
            free(files);
            return;
        }
        if (copy->link[0]) {
            pm_file_t *files = calloc(PM_MAX_FILES, sizeof(*files));
            int nf = 0, need_pw = 0;
            int gotd = files && directdl_call(key, copy->link, copy->password, files, &nf,
                                              NULL, 0, NULL, 0, NULL, &need_pw, err, sizeof(err)) && nf > 0;
            memset(key, 0, sizeof(key));
            if (gotd) {
                finish_file_list(copy, files, nf, tname[0] ? tname : copy->name);
                free(files);
                return;
            }
            free(files);
            pthread_mutex_lock(&g_lock);
            pm_job_t *j = find_locked(copy->id);
            if (j) fail_locked(j, err[0] ? err : "transfer completed with no downloadable files");
            pthread_mutex_unlock(&g_lock);
            return;
        }
    }

    memset(key, 0, sizeof(key));
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(copy->id);
    if (j) {
        if (tname[0]) snprintf(j->name, sizeof(j->name), "%s", tname);
        j->progress = prog < 0.0 ? 0.0 : (prog > 1.0 ? 1.0 : prog);
        snprintf(j->pm_state, sizeof(j->pm_state), "%s", tstat[0] ? tstat : "running");
        if (!j->notified_proc && !strcasecmp(tstat, "running")) {
            j->notified_proc = 1;
            notify_ps5(ui_text(UI_PM_PROCESSING), j->name[0] ? j->name : "torrent");
        }
        j->next = now_ms() + POLL_MS;
    }
    pthread_mutex_unlock(&g_lock);
}

static void *worker(void *arg)
{
    static pm_job_t copy;
    (void)arg;
    while (g_running) {
        int have = 0, adding = 0;
        long long now = now_ms();
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < MAX_JOBS; i++) {
            pm_job_t *j = &g_job[i];
            if (!j->used || (j->state != J_ADDING && j->state != J_WAITING) || now < j->next) continue;
            copy = *j;
            adding = (j->state == J_ADDING);
            j->next = now + POLL_MS;
            have = 1;
            break;
        }
        pthread_mutex_unlock(&g_lock);
        if (have) {
            if (adding) step_add(&copy);
            else step_follow(&copy);
        } else {
            sleep_ms(500);
        }
    }
    return NULL;
}

/* ---------- public API ---------- */

int pm_init(const char *state_dir)
{
    pthread_mutex_lock(&g_lock);
    snprintf(g_file, sizeof(g_file), "%s/premiumize.json", state_dir);
    load_locked();
    pthread_mutex_unlock(&g_lock);
    char key[SETTINGS_KEY_MAX], err[128] = "";
    if (settings_pm_key(key, sizeof(key))) {
        pm_check_key(key, err, sizeof(err));
        memset(key, 0, sizeof(key));
    }
    g_running = 1;
    if (thread_start(&g_thread, worker, NULL, "premiumize")) return 1;
    g_running = 0;
    return 0;
}

void pm_stop(void)
{
    if (!g_running) return;
    g_running = 0;
    pthread_join(g_thread, NULL);
    pthread_mutex_lock(&g_lock);
    save_locked();
    free(g_hosters_json);
    g_hosters_json = NULL;
    pthread_mutex_unlock(&g_lock);
}

int pm_add_managed(const char *link, const char *dir, int conns, const char *password, int stream_mode, char *err, size_t errn)
{
    if (!link || !link[0]) { snprintf(err, errn, "link is required"); return 0; }
    if (!is_magnet(link) && strncmp(link, "http://", 7) && strncmp(link, "https://", 8)) {
        snprintf(err, errn, "unsupported link for Premiumize");
        return 0;
    }
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    memset(key, 0, sizeof(key));
    char real[FS_PATH_MAX];
    if (!fs_resolve(dir, real, sizeof(real))) {
        snprintf(err, errn, "the folder is outside the allowed drives");
        return 0;
    }
    int web = !is_magnet(link);
    pthread_mutex_lock(&g_lock);
    int slot = -1;
    for (int i = 0; i < MAX_JOBS; i++)
        if (!g_job[i].used) { slot = i; break; }
    if (slot < 0) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "Premiumize queue is full");
        return 0;
    }
    pm_job_t *j = &g_job[slot];
    memset(j, 0, sizeof(*j));
    j->used = 1;
    j->id = g_next_id++;
    j->state = J_ADDING;
    j->web = web;
    j->managed = 1;
    j->stream_mode = stream_mode;
    j->conns = conns;
    snprintf(j->dir, sizeof(j->dir), "%s", real);
    snprintf(j->link, sizeof(j->link), "%s", link);
    snprintf(j->orig_link, sizeof(j->orig_link), "%s", link);
    if (password && password[0]) snprintf(j->password, sizeof(j->password), "%s", password);
    char guess[256] = "";
    if (web && http_url_name(link, guess, sizeof(guess)) && guess[0])
        snprintf(j->name, sizeof(j->name), "%s", guess);
    else
        snprintf(j->name, sizeof(j->name), "%s", web ? "Premiumize link" : "Premiumize magnet");
    j->next = now_ms();
    int id = j->id;
    save_locked();
    pthread_mutex_unlock(&g_lock);
    log_line("premiumize %d: %s added, to %s", id, web ? "hoster link" : "magnet", real);
    return id;
}

int pm_add_mode(const char *link, const char *dir, int conns, const char *password, int stream_mode, char *err, size_t errn)
{
    int id = pm_add_managed(link, dir, conns, password, stream_mode, err, errn);
    if (id > 0) pm_set_managed(id, 0);
    return id;
}

int pm_add(const char *link, const char *dir, int conns, const char *password, char *err, size_t errn)
{
    return pm_add_mode(link, dir, conns, password, -1, err, errn);
}

void pm_set_managed(int id, int managed)
{
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    if (j) {
        j->managed = managed ? 1 : 0;
        save_locked();
    }
    pthread_mutex_unlock(&g_lock);
}

int pm_add_torrent_file(const char *name, const unsigned char *data, size_t len, const char *dir, int conns,
                        int stream_mode, char *err, size_t errn)
{
    if (!data || len == 0 || len > 4 * 1024 * 1024) {
        snprintf(err, errn, "invalid torrent file size");
        return 0;
    }
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    char real[FS_PATH_MAX];
    if (!fs_resolve(dir, real, sizeof(real))) {
        memset(key, 0, sizeof(key));
        snprintf(err, errn, "the folder is outside the allowed drives");
        return 0;
    }
    const char *boundary = "----PSDMPremiumizeBoundary9c2b";
    char head[512], tail[64], safe[256];
    sanitize_name(name && name[0] ? name : "upload.torrent", safe, sizeof(safe));
    int hn = snprintf(head, sizeof(head),
                      "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                      "Content-Type: application/x-bittorrent\r\n\r\n",
                      boundary, safe);
    int tn = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);
    size_t body_len = (size_t)hn + len + (size_t)tn;
    char *body = malloc(body_len);
    char *resp = malloc(SMALL_MAX);
    if (!body || !resp) {
        free(body); free(resp); memset(key, 0, sizeof(key));
        snprintf(err, errn, "out of memory");
        return 0;
    }
    memcpy(body, head, (size_t)hn);
    memcpy(body + hn, data, len);
    memcpy(body + hn + len, tail, (size_t)tn);
    char ctype[128];
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);
    int st = 0;
    int ok = pm_http("POST", PM_API "/transfer/create", key, ctype, body, body_len, resp, SMALL_MAX, &st, err, errn);
    free(body);
    memset(key, 0, sizeof(key));
    if (!ok) { free(resp); return 0; }

    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        snprintf(err, errn, "%s", emsg[0] ? emsg : "torrent upload failed");
        free(resp);
        return 0;
    }
    char tid[96] = "", tname[256] = "";
    json_str(resp, "id", tid, sizeof(tid));
    json_str(resp, "name", tname, sizeof(tname));
    free(resp);
    if (!tid[0]) {
        snprintf(err, errn, "Premiumize returned no transfer id");
        return 0;
    }
    pthread_mutex_lock(&g_lock);
    int slot = -1;
    for (int i = 0; i < MAX_JOBS; i++)
        if (!g_job[i].used) { slot = i; break; }
    if (slot < 0) {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, errn, "Premiumize queue is full");
        return 0;
    }
    pm_job_t *j = &g_job[slot];
    memset(j, 0, sizeof(*j));
    j->used = 1;
    j->id = g_next_id++;
    j->state = J_WAITING;
    snprintf(j->transfer_id, sizeof(j->transfer_id), "%s", tid);
    j->stream_mode = stream_mode;
    j->conns = conns;
    snprintf(j->dir, sizeof(j->dir), "%s", real);
    snprintf(j->name, sizeof(j->name), "%s", tname[0] ? tname : safe);
    snprintf(j->pm_state, sizeof(j->pm_state), "queued");
    j->next = now_ms() + 1000;
    int id = j->id;
    save_locked();
    pthread_mutex_unlock(&g_lock);
    log_line("premiumize %d: .torrent uploaded (id=%s)", id, tid);
    return id;
}

int pm_pick(int id, const int *ids, int n, char *err, size_t errn)
{
    if (!ids || n <= 0) { snprintf(err, errn, "select at least one file"); return 0; }
    pm_job_t *copy = malloc(sizeof(*copy));
    if (!copy) { snprintf(err, errn, "out of memory"); return 0; }
    int found = 0;
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    if (j && j->state == J_CHOOSE) { *copy = *j; found = 1; }
    pthread_mutex_unlock(&g_lock);
    if (!found) { free(copy); snprintf(err, errn, "job is not waiting for selection"); return 0; }

    int added = 0;
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < copy->nfile; i++) {
            if (copy->file[i].id != ids[k]) continue;
            char sentinel[HTTP_URL_MAX];
            if (copy->file[i].item_id[0]) make_item_sentinel(copy->file[i].item_id, sentinel, sizeof(sentinel));
            else snprintf(sentinel, sizeof(sentinel), "%s", copy->file[i].link);
            if (handoff_file(copy->id, sentinel, copy->file[i].link, copy->file[i].name, copy->file[i].size,
                             copy->dir, copy->conns, copy->stream_mode, copy->managed, err, errn) > 0)
                added++;
            break;
        }
    }
    free(copy);
    if (added == 0) return 0;
    pthread_mutex_lock(&g_lock);
    j = find_locked(id);
    if (j) { j->used = 0; save_locked(); }
    pthread_mutex_unlock(&g_lock);
    return 1;
}

int pm_retry_password(int id, const char *password, char *err, size_t errn)
{
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    int ok = j && j->used && j->web && j->state == J_FAILED;
    if (ok) {
        j->state = J_ADDING;
        j->need_password = 0;
        j->error[0] = 0;
        j->tries = 0;
        snprintf(j->password, sizeof(j->password), "%s", password ? password : "");
        j->next = now_ms();
        save_locked();
    } else {
        snprintf(err, errn, "no such failed link");
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int pm_fallback_direct(int id, char *err, size_t errn)
{
    char *lnk = malloc(LINK_MAX);
    char dir[FS_PATH_MAX] = "";
    int conns = 0, ok = 0;
    if (!lnk) { snprintf(err, errn, "out of memory"); return 0; }
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    if (j && j->used && j->web && j->link[0]) {
        snprintf(lnk, LINK_MAX, "%s", j->link);
        snprintf(dir, sizeof(dir), "%s", j->dir);
        conns = j->conns;
        ok = 1;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) { free(lnk); snprintf(err, errn, "no such web link"); return 0; }
    int dl_id = dl_add(lnk, dir, "", conns > 0 ? conns : DL_CONNS_AUTO, 1, NULL, err, errn);
    free(lnk);
    if (dl_id <= 0) return 0;
    pthread_mutex_lock(&g_lock);
    j = find_locked(id);
    if (j) { j->used = 0; save_locked(); }
    pthread_mutex_unlock(&g_lock);
    return 1;
}

int pm_remove(int id)
{
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    int ok = j != NULL;
    if (ok) { j->used = 0; memset(j->password, 0, sizeof(j->password)); save_locked(); }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

int pm_is_active(void)
{
    int on = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_JOBS; i++)
        if (g_job[i].used && (g_job[i].state == J_ADDING || g_job[i].state == J_WAITING)) { on = 1; break; }
    pthread_mutex_unlock(&g_lock);
    return on;
}

int pm_get_status(int id, char *state_out, size_t sn, int *dl_id_out, int *stream_out, char *err_out, size_t en)
{
    int found = 0;
    if (state_out && sn) state_out[0] = 0;
    if (dl_id_out) *dl_id_out = 0;
    if (stream_out) *stream_out = 0;
    if (err_out && en) err_out[0] = 0;
    pthread_mutex_lock(&g_lock);
    pm_job_t *j = find_locked(id);
    if (j) {
        found = 1;
        if (state_out && sn) snprintf(state_out, sn, "%s", k_state[j->state]);
        if (err_out && en) snprintf(err_out, en, "%s", j->state == J_FAILED ? j->error : "");
    } else {
        for (int i = 0; i < MAX_HANDOFF; i++) {
            if (g_handoff[i].id == id) {
                found = 1;
                if (state_out && sn) snprintf(state_out, sn, "handed_off");
                if (dl_id_out) *dl_id_out = g_handoff[i].dl_id;
                if (stream_out) *stream_out = g_handoff[i].used_stream;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

void pm_json(jb_t *b)
{
    pthread_mutex_lock(&g_lock);
    jb_printf(b, "\"premiumize\":[");
    int first = 1;
    for (int i = 0; i < MAX_JOBS; i++) {
        const pm_job_t *j = &g_job[i];
        if (!j->used) continue;
        jb_printf(b, "%s{\"id\":%d,\"state\":\"%s\",\"pm_state\":", first ? "" : ",", j->id, k_state[j->state]);
        jb_str(b, j->pm_state);
        jb_printf(b, ",\"name\":"); jb_str(b, j->name);
        jb_printf(b, ",\"dir\":"); jb_str(b, j->dir);
        jb_printf(b, ",\"web\":%s,\"managed\":%s,\"need_password\":%s,\"size\":%lld,\"progress\":%.4f,\"speed\":%lld,\"seeds\":%d,\"error\":",
                  j->web ? "true" : "false", j->managed ? "true" : "false",
                  j->need_password ? "true" : "false", j->size, j->progress, j->speed, j->seeds);
        jb_str(b, j->error);
        jb_printf(b, ",\"files\":[");
        for (int k = 0; k < j->nfile; k++) {
            jb_printf(b, "%s{\"id\":%d,\"size\":%lld,\"name\":", k ? "," : "", j->file[k].id, j->file[k].size);
            jb_str(b, j->file[k].name);
            jb_printf(b, "}");
        }
        jb_printf(b, "]}");
        first = 0;
    }
    jb_printf(b, "]");
    pthread_mutex_unlock(&g_lock);
}

/* ---------- library ---------- */

int pm_library_json(jb_t *b, char *err, size_t errn)
{
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    char *resp = malloc(ANSWER_MAX);
    if (!resp) { memset(key, 0, sizeof(key)); snprintf(err, errn, "out of memory"); return 0; }
    int st = 0;
    int ok = pm_http("GET", PM_API "/folder/list", key, NULL, NULL, 0, resp, ANSWER_MAX, &st, err, errn);
    memset(key, 0, sizeof(key));
    if (!ok) { free(resp); return 0; }
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        snprintf(err, errn, "%s", emsg[0] ? emsg : "failed to load Premiumize library");
        free(resp);
        return 0;
    }
    jb_printf(b, "{\"ok\":true,\"items\":[");
    int first = 1;
    const char *arr = json_get(resp, "content"), *ci;
    if (arr && *arr == '[') {
        while ((arr = json_next(arr, &ci)) != NULL) {
            if (*ci != '{') continue;
            char typ[32] = "", id[96] = "", nm[256] = "";
            json_str(ci, "type", typ, sizeof(typ));
            json_str(ci, "id", id, sizeof(id));
            json_str(ci, "name", nm, sizeof(nm));
            if (!id[0] || (strcmp(typ, "folder") && strcmp(typ, "file"))) continue;
            long long sz = json_num(ci, "size", 0);
            long long dt = json_num(ci, "created_at", 0);
            jb_printf(b, "%s{\"kind\":", first ? "" : ",");
            jb_str(b, typ);
            jb_printf(b, ",\"id\":");
            jb_str(b, id);
            jb_printf(b, ",\"name\":");
            jb_str(b, nm[0] ? nm : id);
            jb_printf(b, ",\"size\":%lld,\"time\":%lld}", sz, dt);
            first = 0;
        }
    }
    free(resp);
    jb_printf(b, "]}");
    return 1;
}

int pm_library_download(const char *kind, const char *item_id, const char *dir, int conns, int stream_mode, char *err, size_t errn)
{
    if (!kind || !item_id || !item_id[0]) { snprintf(err, errn, "kind and id are required"); return 0; }
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    char real[FS_PATH_MAX];
    if (!fs_resolve(dir, real, sizeof(real))) {
        memset(key, 0, sizeof(key));
        snprintf(err, errn, "the folder is outside the allowed drives");
        return 0;
    }

    if (!strcmp(kind, "file")) {
        char dl_url[1024] = "", name[256] = "";
        long long size = 0;
        int ok = item_details_call(key, item_id, dl_url, sizeof(dl_url), name, sizeof(name), &size, err, errn);
        memset(key, 0, sizeof(key));
        if (!ok) return 0;
        char sentinel[HTTP_URL_MAX];
        make_item_sentinel(item_id, sentinel, sizeof(sentinel));
        return handoff_file(0, sentinel, dl_url, name[0] ? name : "download.bin", size, real, conns, stream_mode, 0, err, errn) > 0 ? 1 : 0;
    }

    pm_file_t *files = calloc(PM_MAX_FILES, sizeof(*files));
    int nf = 0;
    int gotf = files && fetch_folder_files_rec(key, item_id, 0, files, &nf, err, errn);
    memset(key, 0, sizeof(key));
    if (!gotf || nf <= 0) { free(files); return 0; }
    int added = 0;
    for (int i = 0; i < nf; i++) {
        char sentinel[HTTP_URL_MAX];
        if (files[i].item_id[0]) make_item_sentinel(files[i].item_id, sentinel, sizeof(sentinel));
        else snprintf(sentinel, sizeof(sentinel), "%s", files[i].link);
        if (handoff_file(0, sentinel, files[i].link, files[i].name, files[i].size, real, conns, stream_mode, 0, err, errn) > 0)
            added++;
    }
    free(files);
    return added;
}

int pm_library_delete(const char *kind, const char *item_id, char *err, size_t errn)
{
    if (!kind || !item_id || !item_id[0]) { snprintf(err, errn, "kind and id are required"); return 0; }
    char key[SETTINGS_KEY_MAX];
    if (!settings_pm_key(key, sizeof(key))) {
        snprintf(err, errn, "no Premiumize API key saved");
        return 0;
    }
    const char *endpoint = !strcmp(kind, "folder") ? "/folder/delete"
                         : (!strcmp(kind, "transfer") ? "/transfer/delete" : "/item/delete");
    char url[256], enc[256], body[320], resp[4096];
    snprintf(url, sizeof(url), "%s%s", PM_API, endpoint);
    url_encode(item_id, enc, sizeof(enc));
    snprintf(body, sizeof(body), "id=%s", enc);
    int st = 0;
    int ok = pm_http("POST", url, key, "application/x-www-form-urlencoded",
                     body, strlen(body), resp, sizeof(resp), &st, err, errn);
    memset(key, 0, sizeof(key));
    if (!ok) return 0;
    char emsg[160] = "";
    if (pm_err_from_json(resp, emsg, sizeof(emsg))) {
        snprintf(err, errn, "%s", emsg[0] ? emsg : "delete failed");
        return 0;
    }
    log_line("premiumize: deleted library %s %s", kind, item_id);
    return 1;
}
