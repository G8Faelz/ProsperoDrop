#include "resolve.h"
#include "http.h"
#include "json.h"
#include "log.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* MediaFire's page is 317 KB and the button is near its end (2 Dec) */
#define PAGE_MAX_BYTES (2 * 1024 * 1024)
#define API_MAX_BYTES  (256 * 1024)

/* Splits url: its host in lower case without "www.", and where its path starts. Returns 0 for a
 * URL of another kind. */
static int split(const char *url, char *host, size_t n, const char **path)
{
    const char *s = !strncasecmp(url, "https://", 8) ? url + 8 : !strncasecmp(url, "http://", 7) ? url + 7 : NULL;
    if (!s) return 0;
    if (!strncasecmp(s, "www.", 4)) s += 4;
    size_t len = strcspn(s, "/?#");
    if (len == 0 || len >= n) return 0;
    for (size_t i = 0; i < len; i++) host[i] = (char)tolower((unsigned char)s[i]);
    host[len] = 0;
    *path = s + len;
    return 1;
}

static int ends_with(const char *s, const char *end)
{
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !strcmp(s + a - b, end);
}

/* The id at p: letters, digits, '-' and '_' */
static int take_id(const char *p, char *out, size_t n)
{
    size_t k = 0;
    while (isalnum((unsigned char)p[k]) || p[k] == '-' || p[k] == '_') k++;
    if (k == 0 || k >= n) return 0;
    snprintf(out, n, "%.*s", (int)k, p);
    return 1;
}

/* The value of key in the query of path */
static int query_id(const char *path, const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    const char *p = strchr(path, '?');
    while (p) {
        p++;
        if (!strncmp(p, key, klen) && p[klen] == '=') return take_id(p + klen + 1, out, n);
        p = strchr(p, '&');
    }
    return 0;
}

static int fits(int k, size_t n)
{
    return k > 0 && (size_t)k < n;
}

static int safe_http_url(const char *link)
{
    if (!link || (strncasecmp(link, "https://", 8) && strncasecmp(link, "http://", 7))) return 0;
    for (const char *c = link; *c; c++)
        if ((unsigned char)*c <= ' ' || *c == 127) return 0;
    return 1;
}

static int drive(const char *path, char *out, size_t n)
{
    char id[128], key[128] = "";
    const char *p;
    int found = 0;
    if (!strncmp(path, "/file/", 6) && (p = strstr(path, "/d/")) != NULL) found = take_id(p + 3, id, sizeof(id));
    else if (!strncmp(path, "/open", 5) || !strncmp(path, "/uc", 3)) found = query_id(path, "id", id, sizeof(id));
    if (!found) return 0;
    query_id(path, "resourcekey", key, sizeof(key));
    return fits(snprintf(out, n, "https://drive.usercontent.google.com/download?id=%s&export=download&confirm=t%s%s", id,
                         key[0] ? "&resourcekey=" : "", key), n);
}

/* The same link with dl=1, which sends the file and not the page */
static int dropbox(const char *url, const char *path, char *out, size_t n)
{
    if (strncmp(path, "/s/", 3) && strncmp(path, "/scl/", 5) && strncmp(path, "/sh/", 4)) return 0;
    size_t len = strcspn(url, "#"), base = strcspn(url, "?#"), o;
    if (base >= n) return 0;
    memcpy(out, url, base);
    o = base;
    char sep = '?';
    for (size_t i = base; i < len;) {
        const char *arg = url + i + 1;
        size_t k = strcspn(arg, "&#");
        if (k > 0 && strncmp(arg, "dl=", 3) && strncmp(arg, "raw=", 4)) {
            if (o + k + 1 >= n) return 0;
            out[o++] = sep;
            memcpy(out + o, arg, k);
            o += k;
            sep = '&';
        }
        i += k + 1;
    }
    return fits(snprintf(out + o, n - o, "%cdl=1", sep), n - o);
}

/* /owner/repo/blob/branch/file: /raw/ is GitHub's own link to the file, also for LFS */
static int github(const char *path, char *out, size_t n)
{
    const char *p = path[0] == '/' ? strchr(path + 1, '/') : NULL;
    if (p) p = strchr(p + 1, '/');
    if (!p || strncmp(p, "/blob/", 6)) return 0;
    return fits(snprintf(out, n, "https://github.com%.*s/raw/%.*s", (int)(p - path), path, (int)strcspn(p + 6, "?#"), p + 6), n);
}

/* /owner/repo/blob/rev/file -> /resolve/rev/file */
static int huggingface(const char *path, char *out, size_t n)
{
    const char *p = path[0] == '/' ? strchr(path + 1, '/') : NULL;
    if (p) p = strchr(p + 1, '/');
    if (!p || strncmp(p, "/blob/", 6)) return 0;
    return fits(snprintf(out, n, "https://huggingface.co%.*s/resolve/%.*s", (int)(p - path), path, (int)strcspn(p + 6, "?#"), p + 6), n);
}

static int is_pixeldrain(const char *host)
{
    return !strcmp(host, "pixeldrain.com") || !strcmp(host, "pixeldrain.dev") || !strcmp(host, "pixeldrain.net");
}

static int is_buzzheavier(const char *host)
{
    return !strcmp(host, "buzzheavier.com") || !strcmp(host, "bzzhr.to") || !strcmp(host, "bzzhr.co");
}

int resolve_rewrite(const char *url, char *out, size_t n)
{
    char host[128], id[128];
    const char *path;
    if (!split(url, host, sizeof(host), &path)) return 0;
    if (is_pixeldrain(host) && !strncmp(path, "/u/", 3) && take_id(path + 3, id, sizeof(id)))
        return fits(snprintf(out, n, "https://%s/api/file/%s?download", host, id), n);
    if (!strcmp(host, "drive.google.com") || !strcmp(host, "docs.google.com")) return drive(path, out, n);
    if (!strcmp(host, "dropbox.com")) return dropbox(url, path, out, n);
    if (!strcmp(host, "github.com")) return github(path, out, n);
    if (!strcmp(host, "huggingface.co")) return huggingface(path, out, n);
    return 0;
}

/* Copies an attribute's value (s is after its opening quote), with &amp; as &. */
static int attr_value(const char *s, char *out, size_t n)
{
    size_t o = 0;
    for (; *s && *s != '"' && o + 1 < n; s++) {
        out[o++] = *s;
        if (!strncmp(s, "&amp;", 5)) s += 4;
    }
    out[o] = 0;
    return *s == '"' && o > 0;
}

static int b64_decode(const char *in, char *out, size_t n)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned acc = 0, bits = 0;
    size_t o = 0;
    for (; *in && *in != '='; in++) {
        const char *c = strchr(abc, *in);
        if (!c || o + 1 >= n) return 0;
        acc = (acc << 6) | (unsigned)(c - abc);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (char)((acc >> bits) & 0xFF);
        }
    }
    out[o] = 0;
    return o > 0;
}

/* Only a link to MediaFire itself is taken from its page */
static int mediafire_file(const char *link)
{
    char host[128];
    const char *path;
    if (!safe_http_url(link)) return 0;
    return split(link, host, sizeof(host), &path) && ends_with(host, ".mediafire.com") && path[0] == '/';
}

int resolve_mediafire_page(const char *html, char *out, size_t n)
{
    for (const char *id = html; (id = strstr(id, "id=\"downloadButton\"")) != NULL; id++) {
        /* The tag it is in, as the attributes come in any order */
        const char *tag = id, *end = strchr(id, '>');
        while (tag > html && *tag != '<') tag--;
        if (!end) return 0;
        for (const char *a = tag; a < end; a++) {
            char code[4096];
            if (!strncmp(a, "href=\"", 6) && attr_value(a + 6, out, n) && mediafire_file(out)) return 1;
            if (!strncmp(a, "data-scrambled-url=\"", 20) && attr_value(a + 20, code, sizeof(code)) &&
                b64_decode(code, out, n) && mediafire_file(out))
                return 1;
        }
    }
    return 0;
}

/* Extracts https://fuckingfast.co/dl/... direct link from page HTML (no CAPTCHA bypass). */
int resolve_fuckingfast_page(const char *html, char *out, size_t n)
{
    static const char prefix[] = "https://fuckingfast.co/dl/";
    const char *p = html;
    if (!html || !out || n < sizeof(prefix) + 4) return 0;
    while ((p = strstr(p, prefix)) != NULL) {
        size_t len = 0;
        while (p[len] && p[len] != '"' && p[len] != '\'' && p[len] != ')' &&
               p[len] != '<' && p[len] != '>' && (unsigned char)p[len] > ' ') {
            len++;
        }
        if (len > strlen(prefix) + 2 && len < n) {
            memcpy(out, p, len);
            out[len] = 0;
            if (safe_http_url(out)) return 1;
        }
        p += strlen(prefix);
    }
    return 0;
}

/* Extracts direct file link from qiwi.gg HTML (spyderrock.com or *.qiwi.lol). */
int resolve_qiwi_page(const char *html, char *out, size_t n)
{
    static const char *const k_hosts[] = { "https://spyderrock.com/", "https://qiwi.lol/", "https://api.qiwi.lol/" };
    if (!html || !out || n < 32) return 0;
    for (size_t i = 0; i < sizeof(k_hosts) / sizeof(k_hosts[0]); i++) {
        const char *p = html;
        while ((p = strstr(p, k_hosts[i])) != NULL) {
            size_t len = 0;
            while (p[len] && p[len] != '"' && p[len] != '\'' && p[len] != '<' &&
                   p[len] != '>' && p[len] != '\\' && (unsigned char)p[len] > ' ') {
                len++;
            }
            if (len > strlen(k_hosts[i]) + 2 && len < n) {
                memcpy(out, p, len);
                out[len] = 0;
                if (safe_http_url(out)) return 1;
            }
            p += strlen(k_hosts[i]);
        }
    }
    /* Match subdomain *.qiwi.lol */
    const char *q = html;
    while ((q = strstr(q, ".qiwi.lol/")) != NULL) {
        const char *s = q;
        while (s > html && (isalnum((unsigned char)s[-1]) || s[-1] == '-' || s[-1] == '.' || s[-1] == ':' || s[-1] == '/'))
            s--;
        if (!strncasecmp(s, "https://", 8)) {
            size_t len = 0;
            while (s[len] && s[len] != '"' && s[len] != '\'' && s[len] != '<' &&
                   s[len] != '>' && s[len] != '\\' && (unsigned char)s[len] > ' ') {
                len++;
            }
            if (len > 18 && len < n) {
                memcpy(out, s, len);
                out[len] = 0;
                if (safe_http_url(out)) return 1;
            }
        }
        q += 10;
    }
    return 0;
}

/* Extracts the first file direct link from api.gofile.io/contents/{id} JSON. */
int resolve_gofile_json(const char *json, char *out, size_t n)
{
    if (!json || !out || n < 16) return 0;
    char status[32] = "";
    if (!json_str(json, "status", status, sizeof(status)) || strcmp(status, "ok") != 0) return 0;
    const char *data = json_get(json, "data");
    if (!data) return 0;
    if (json_str(data, "link", out, n) && safe_http_url(out) && strstr(out, "gofile.io/")) return 1;
    const char *children = json_get(data, "children");
    if (!children) return 0;
    /* Find the first child object with a valid "link" pointing to gofile.io */
    const char *p = children;
    while ((p = strstr(p, "\"link\"")) != NULL) {
        const char *q = p + 6;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q == ':') {
            q++;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            if (*q == '"' && json_str_at(q, out, n) && safe_http_url(out) && strstr(out, "gofile.io/")) return 1;
        }
        p += 6;
    }
    return 0;
}

/* Extracts direct file URL from www.rootz.so/api/files/download-by-short/{id} JSON. */
int resolve_rootz_json(const char *json, char *out, size_t n)
{
    if (!json || !out || n < 16) return 0;
    if (json_str(json, "url", out, n) && !strncasecmp(out, "https://", 8) && safe_http_url(out)) return 1;
    const char *data = json_get(json, "data");
    if (data && json_str(data, "url", out, n) && !strncasecmp(out, "https://", 8) && safe_http_url(out)) return 1;
    return 0;
}

static char *fetch_page(const char *url, int insecure, const http_opts_t *opts, size_t *out_len)
{
    http_info_t info;
    char *html = malloc(PAGE_MAX_BYTES + 1);
    http_conn_t *c = html ? http_get(url, -1, -1, insecure, opts, url, &info, NULL, 0) : NULL;
    size_t got = 0;
    int k;
    if (!c) {
        log_line("resolve: page fetch failed: %s", html ? info.error : "out of memory");
        free(html);
        return NULL;
    }
    if (!info.page) {
        http_close(c);
        free(html);
        return NULL;
    }
    while (got < PAGE_MAX_BYTES && (k = http_read(c, html + got, PAGE_MAX_BYTES - got)) > 0) got += (size_t)k;
    html[got] = 0;
    http_close(c);
    if (out_len) *out_len = got;
    return html;
}

static int mediafire(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n)
{
    size_t got = 0;
    char *html = fetch_page(url, insecure, opts, &got);
    if (!html) return 0;
    int ok = resolve_mediafire_page(html, out, n);
    if (!ok) log_line("resolve: no download button in MediaFire's page (%zu bytes)", got);
    free(html);
    return ok;
}

static int fuckingfast(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n)
{
    size_t got = 0;
    char *html = fetch_page(url, insecure, opts, &got);
    if (!html) return 0;
    int ok = resolve_fuckingfast_page(html, out, n);
    if (!ok) log_line("resolve: no direct link in fuckingfast page (%zu bytes)", got);
    free(html);
    return ok;
}

static int qiwi(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n)
{
    size_t got = 0;
    char *html = fetch_page(url, insecure, opts, &got);
    if (!html) return 0;
    int ok = resolve_qiwi_page(html, out, n);
    if (!ok) log_line("resolve: no direct link in qiwi page (%zu bytes)", got);
    free(html);
    return ok;
}

static int buzzheavier(const char *url, const char *host, const char *path, int insecure, char *out, size_t n)
{
    char id[128], dl_url[512], err_unused[128];
    (void)err_unused;
    if (path[0] != '/' || !take_id(path + 1, id, sizeof(id))) return 0;
    if (!fits(snprintf(dl_url, sizeof(dl_url), "https://%s/%s/download", host, id), sizeof(dl_url))) return 0;
    http_opts_t *ho = calloc(1, sizeof(*ho));
    if (!ho) return 0;
    snprintf(ho->referer, sizeof(ho->referer), "%s", url);
    ho->hx_request = 1;
    http_info_t info;
    memset(&info, 0, sizeof(info));
    http_conn_t *c = http_get(dl_url, -1, -1, insecure, ho, dl_url, &info, NULL, 0);
    free(ho);
    if (c) http_close(c);
    if (!info.hx_redirect[0]) {
        log_line("resolve: buzzheavier returned no HX-Redirect (status %d)", info.status);
        return 0;
    }
    return http_url_resolve(dl_url, info.hx_redirect, out, n) && safe_http_url(out);
}

static int gofile(const char *path, int insecure, char *out, size_t n, char *out_cookie, size_t cookie_n)
{
    char id[128], api_url[256], token[160] = "", auth[200], err[128] = "";
    int status = 0;
    if (strncmp(path, "/d/", 3) || !take_id(path + 3, id, sizeof(id))) return 0;
    char *body = malloc(API_MAX_BYTES);
    if (!body) return 0;
    int ok = 0;
    if (http_call("POST", "https://api.gofile.io/accounts", insecure, NULL, "application/json", "{}", 2,
                  body, API_MAX_BYTES, &status, err, sizeof(err)) && status >= 200 && status < 300) {
        const char *data = json_get(body, "data");
        if (data) json_str(data, "token", token, sizeof(token));
    }
    if (!token[0]) {
        log_line("resolve: gofile guest account failed (status %d)", status);
        free(body);
        return 0;
    }
    snprintf(api_url, sizeof(api_url), "https://api.gofile.io/contents/%s?wt=4fd6sg89d7s6", id);
    snprintf(auth, sizeof(auth), "Bearer %s", token);
    status = 0;
    if (http_call("GET", api_url, insecure, auth, NULL, NULL, 0,
                  body, API_MAX_BYTES, &status, err, sizeof(err)) && status >= 200 && status < 300) {
        ok = resolve_gofile_json(body, out, n);
    }
    if (ok && out_cookie && cookie_n > 0) {
        snprintf(out_cookie, cookie_n, "accountToken=%s", token);
    } else if (!ok) {
        log_line("resolve: gofile contents failed (status %d)", status);
    }
    memset(token, 0, sizeof(token));
    memset(auth, 0, sizeof(auth));
    free(body);
    return ok;
}

static int rootz(const char *path, int insecure, char *out, size_t n)
{
    char id[128], api_url[256], err[128] = "";
    int status = 0;
    if (strncmp(path, "/d/", 3) || !take_id(path + 3, id, sizeof(id))) return 0;
    char *body = malloc(API_MAX_BYTES);
    if (!body) return 0;
    snprintf(api_url, sizeof(api_url), "https://www.rootz.so/api/files/download-by-short/%s", id);
    int ok = 0;
    if (http_call("GET", api_url, insecure, NULL, NULL, NULL, 0,
                  body, API_MAX_BYTES, &status, err, sizeof(err)) && status >= 200 && status < 300) {
        ok = resolve_rootz_json(body, out, n);
    }
    if (!ok) log_line("resolve: rootz api failed (status %d)", status);
    free(body);
    return ok;
}

int resolve_link_ex(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n,
                    char *out_cookie, size_t cookie_n)
{
    char host[128], to[128];
    const char *path, *rest;
    int ok = 0;
    if (out_cookie && cookie_n > 0) out_cookie[0] = 0;
    if (!split(url, host, sizeof(host), &path)) return 0;
    if (!strcmp(host, "mediafire.com") && (!strncmp(path, "/file/", 6) || !strncmp(path, "/file_premium/", 14) ||
                                           !strncmp(path, "/download/", 10) || !strncmp(path, "/?", 2)))
        ok = mediafire(url, insecure, opts, out, n);
    else if (!strcmp(host, "gofile.io") && !strncmp(path, "/d/", 3))
        ok = gofile(path, insecure, out, n, out_cookie, cookie_n);
    else if (is_buzzheavier(host) && path[0] == '/' && path[1] != 0)
        ok = buzzheavier(url, host, path, insecure, out, n);
    else if (!strcmp(host, "fuckingfast.co") && path[0] == '/' && strncmp(path, "/dl/", 4) != 0)
        ok = fuckingfast(url, insecure, opts, out, n);
    else if (!strcmp(host, "qiwi.gg") && !strncmp(path, "/file/", 6))
        ok = qiwi(url, insecure, opts, out, n);
    else if (!strcmp(host, "rootz.so") && !strncmp(path, "/d/", 3))
        ok = rootz(path, insecure, out, n);
    else
        ok = resolve_rewrite(url, out, n);
    if (ok && split(out, to, sizeof(to), &rest)) log_line("resolve: a page of %s, the file is at %s", host, to);
    return ok;
}

int resolve_link(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n)
{
    return resolve_link_ex(url, insecure, opts, out, n, NULL, 0);
}
