#include "precheck.h"
#include "http.h"
#include "log.h"
#include "platform.h"
#include "realdebrid.h"
#include "settings.h"
#include "util.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PC_MAX_ITEMS    32
#define PC_TABLE_MAX    (64 * 1024)
#define PC_PARAM_MAX    (256 * 1024)

static uint32_t pc_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t pc_le32(const unsigned char *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static void pc_field(const unsigned char *p, size_t len, char *out, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < len && p[i] && o + 1 < n; i++)
        out[o++] = p[i] < 0x20 ? ' ' : (char)p[i];
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = 0;
}

static int has_ext_ci(const char *s, const char *ext)
{
    if (!s || !ext) return 0;
    size_t sl = strlen(s), el = strlen(ext);
    return sl >= el && !strcasecmp(s + sl - el, ext);
}

static int is_archive_name(const char *s)
{
    return has_ext_ci(s, ".rar") || has_ext_ci(s, ".7z") || has_ext_ci(s, ".zip") ||
           has_ext_ci(s, ".tar") || has_ext_ci(s, ".tar.gz") || has_ext_ci(s, ".tar.xz") ||
           has_ext_ci(s, ".001");
}

static int is_pkg_name(const char *s)
{
    return has_ext_ci(s, ".pkg") || has_ext_ci(s, ".fpkg");
}

static void derive_region(const char *content_id, char *region, size_t rn)
{
    region[0] = 0;
    if (!content_id || strlen(content_id) < 2) return;
    if (!strncmp(content_id, "UP", 2) || !strncmp(content_id, "US", 2)) snprintf(region, rn, "USA");
    else if (!strncmp(content_id, "EP", 2) || !strncmp(content_id, "EU", 2)) snprintf(region, rn, "EUR");
    else if (!strncmp(content_id, "JP", 2)) snprintf(region, rn, "JPN");
    else if (!strncmp(content_id, "HP", 2) || !strncmp(content_id, "KP", 2)) snprintf(region, rn, "ASIA");
}

static void format_bcd_fw(uint32_t v, char *out, size_t n)
{
    unsigned maj = ((v >> 28) & 0xF) * 10u + ((v >> 24) & 0xF);
    unsigned min = ((v >> 20) & 0xF) * 10u + ((v >> 16) & 0xF);
    if (maj == 0 && min == 0) {
        out[0] = 0;
        return;
    }
    if (((v >> 28) & 0xF) > 9 || ((v >> 24) & 0xF) > 9 || ((v >> 20) & 0xF) > 9 || ((v >> 16) & 0xF) > 9) {
        /* Fallback in case value is plain hex instead of BCD */
        maj = (v >> 24) & 0xFF;
        min = (v >> 16) & 0xFF;
    }
    if (maj > 0 && maj < 99 && min < 100) snprintf(out, n, "%u.%02u", maj, min);
    else out[0] = 0;
}

static int parse_fw_num(const char *s)
{
    int maj = 0, min = 0;
    if (!s || !s[0]) return 0;
    if (sscanf(s, "%d.%d", &maj, &min) < 1 || maj <= 0) return 0;
    if (min < 0) min = 0;
    if (min > 99) min = 99;
    return maj * 100 + min;
}

static int range_read(http_sess_t *sess, const char *url, long long start, size_t want,
                      unsigned char *buf, http_info_t *info, char *final_url, size_t final_n)
{
    if (want == 0) return 0;
    long long end = start + (long long)want - 1;
    http_conn_t *c = http_get_reuse(sess, url, start, end, 1, NULL, url, info, final_url, final_n);
    if (!c) return -1;
    if (info->status == 200 && start > 0) {
        http_close_reuse(c, 0);
        return -1;
    }
    size_t got = 0;
    while (got < want) {
        int r = http_read(c, buf + got, want - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    http_close_reuse(c, got == want && info->status == 206);
    return (int)got;
}

static void parse_sfo(const unsigned char *s, size_t n, precheck_info_t *out, char *category, size_t catn)
{
    if (n < 20 || memcmp(s, "\0PSF", 4)) return;
    uint32_t keys = pc_le32(s + 8), data = pc_le32(s + 12), count = pc_le32(s + 16);
    if (keys >= n || data >= n || count > 1024) return;
    for (uint32_t i = 0; i < count && 20 + (size_t)(i + 1) * 16 <= n; i++) {
        const unsigned char *e = s + 20 + (size_t)i * 16;
        size_t k = (size_t)keys + e[0] + ((size_t)e[1] << 8);
        size_t v = (size_t)data + pc_le32(e + 12);
        size_t len = pc_le32(e + 4);
        if (k >= n || v >= n || len > n - v || !memchr(s + k, 0, n - k)) continue;
        const char *key = (const char *)s + k;
        if (!strcmp(key, "TITLE")) pc_field(s + v, len, out->name, sizeof(out->name));
        else if (!strcmp(key, "TITLE_ID")) pc_field(s + v, len, out->title_id, sizeof(out->title_id));
        else if (!strcmp(key, "CATEGORY")) pc_field(s + v, len, category, catn);
        else if (!strcmp(key, "APP_VER")) pc_field(s + v, len, out->version, sizeof(out->version));
        else if (!strcmp(key, "VERSION") && !out->version[0]) pc_field(s + v, len, out->version, sizeof(out->version));
        else if (!strcmp(key, "SYSTEM_VER") && len >= 4) format_bcd_fw(pc_le32(s + v), out->min_fw, sizeof(out->min_fw));
    }
}

static void parse_param_json(const char *s, precheck_info_t *out, int *has_base_meta, int *is_dlc_meta, int *is_upd_meta)
{
    const char *p = strchr(s, '{');
    if (!p) return;
    const char *name = strstr(s, "\"titleName\"");
    if (name && (name = strchr(name + 11, '"')) != NULL) json_str_at(name, out->name, sizeof(out->name));
    json_str(p, "titleId", out->title_id, sizeof(out->title_id));
    json_str(p, "contentVersion", out->version, sizeof(out->version));
    if (json_get(p, "applicationDrmType") || json_get(p, "applicationCategoryType")) *has_base_meta = 1;
    long long cat = json_num(p, "applicationCategoryType", -1);
    if (cat == 0x10000) *is_upd_meta = 1;
    else if (cat == 0x20000) *is_dlc_meta = 1;
    char req[32] = "";
    if (!json_str(p, "requiredSystemSoftwareVersion", req, sizeof(req)) || !req[0])
        json_str(p, "sdkVersion", req, sizeof(req));
    if (req[0]) {
        unsigned long v = strtoul(req, NULL, 16);
        if (v > 0) format_bcd_fw((uint32_t)v, out->min_fw, sizeof(out->min_fw));
    }
}

static int is_direct_candidate(const char *url)
{
    if (!url) return 0;
    /* Known hoster page URLs that normally require Debrid before direct Range reads */
    static const char *const k_hosters[] = {
        "1fichier.com", "rapidgator.net", "rg.to", "mega.nz", "katfile.com",
        "nitroflare.com", "turbobit.net", "ddownload.com", "hexupload.net",
        "usersdrive.com", "clicknupload.", "vikingfile.com", "vik1ngf1le.",
        "filekeeper.net", "mocha.my", "gofile.io", "buzzheavier.com", "bzzhr."
    };
    for (size_t i = 0; i < sizeof(k_hosters) / sizeof(k_hosters[0]); i++) {
        if (strstr(url, k_hosters[i])) return 0;
    }
    return 1;
}

static void check_fw(precheck_info_t *out)
{
    if (!out->min_fw[0] || !out->console_fw[0]) return;
    int m = parse_fw_num(out->min_fw);
    int c = parse_fw_num(out->console_fw);
    if (m <= 0 || c <= 0) return;
    out->fw_checked = 1;
    /* PS4 packages (CUSA*) run via backward compatibility on PS5 14.x */
    if (!strncmp(out->title_id, "CUSA", 4) && m <= 1299 && c >= 1400) out->fw_ok = 1;
    else out->fw_ok = (m <= c);
}

void precheck_url(const char *url, const char *password, precheck_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->size = -1;
    out->fw_ok = 1;
    snprintf(out->file_kind, sizeof(out->file_kind), "unknown");
    platform_firmware(out->console_fw, sizeof(out->console_fw));

    if (!url || !url[0]) {
        snprintf(out->note, sizeof(out->note), "empty link");
        return;
    }
    if (!strncasecmp(url, "magnet:?", 8) || has_ext_ci(url, ".torrent")) {
        snprintf(out->note, sizeof(out->note), "torrent/magnet link — verified after metadata loads");
        return;
    }
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
        snprintf(out->note, sizeof(out->note), "unsupported link format");
        return;
    }

    char *probe_url = malloc(HTTP_URL_MAX);
    char *final_url = malloc(HTTP_URL_MAX);
    unsigned char *hdr = malloc(256);
    if (!probe_url || !final_url || !hdr) {
        free(probe_url); free(final_url); free(hdr);
        snprintf(out->note, sizeof(out->note), "out of memory");
        return;
    }
    snprintf(probe_url, HTTP_URL_MAX, "%s", url);
    final_url[0] = 0;

    long long rd_size = 0;
    if (!is_direct_candidate(url) && settings_rd_licensed()) {
        char rerr[192] = "";
        char *resolved = malloc(HTTP_URL_MAX);
        if (resolved) {
            if (rd_resolve_direct(url, password, resolved, HTTP_URL_MAX, &rd_size, rerr, sizeof(rerr))) {
                snprintf(probe_url, HTTP_URL_MAX, "%s", resolved);
                if (rd_size > 0) out->size = rd_size;
            }
            free(resolved);
        }
    }

    http_sess_t *sess = http_sess_new();
    http_info_t info;
    memset(&info, 0, sizeof(info));
    int got = range_read(sess, probe_url, 0, 256, hdr, &info, final_url, HTTP_URL_MAX);
    if (got <= 0) {
        if (info.status == 404 || info.status == 410) {
            snprintf(out->note, sizeof(out->note), "link unavailable or expired (HTTP %d)", info.status);
        } else if (info.status > 0) {
            snprintf(out->note, sizeof(out->note), "could not probe link (HTTP %d)", info.status);
        } else {
            snprintf(out->note, sizeof(out->note), "%s", info.error[0] ? info.error : "could not reach server");
        }
        http_sess_free(sess);
        free(probe_url); free(final_url); free(hdr);
        return;
    }

    if (info.range_total > 0) out->size = info.range_total;
    else if (info.length > 0 && out->size < 0) out->size = info.length;

    if (info.filename[0]) snprintf(out->filename, sizeof(out->filename), "%s", info.filename);
    else if (final_url[0]) http_url_name(final_url, out->filename, sizeof(out->filename));
    else http_url_name(probe_url, out->filename, sizeof(out->filename));

    if (info.page || http_looks_like_page((const char *)hdr, (size_t)got)) {
        snprintf(out->note, sizeof(out->note), "hoster or web page — cannot verify before debrid resolves");
        http_sess_free(sess);
        free(probe_url); free(final_url); free(hdr);
        return;
    }

    /* Check archive magic bytes first (archives are valid for extract->install flow) */
    if ((got >= 6 && !memcmp(hdr, "Rar!\x1a\x07", 6)) ||
        (got >= 6 && !memcmp(hdr, "7z\xbc\xaf\x27\x1c", 6)) ||
        (got >= 4 && !memcmp(hdr, "PK\x03\x04", 4)) ||
        is_archive_name(out->filename)) {
        out->probed = 1;
        snprintf(out->file_kind, sizeof(out->file_kind), "archive");
        snprintf(out->note, sizeof(out->note), "archive file — will download, extract, and install");
        http_sess_free(sess);
        free(probe_url); free(final_url); free(hdr);
        return;
    }

    /* Check PS4/PS5 PKG header magics */
    long long cnt = -1;
    if (got >= 4 && !memcmp(hdr, "\x7f" "CNT", 4)) {
        cnt = 0;
    } else if (got >= 0x60 && !memcmp(hdr, "\x7f" "FIH", 4)) {
        cnt = (long long)(((uint64_t)pc_le32(hdr + 0x5c) << 32) | pc_le32(hdr + 0x58));
    } else if (got >= 0x38 && !memcmp(hdr, "\x7f" "LIH", 4)) {
        cnt = (long long)(((uint64_t)pc_le32(hdr + 0x34) << 32) | pc_le32(hdr + 0x30));
    }

    if (cnt < 0) {
        if (is_pkg_name(out->filename) || is_pkg_name(probe_url)) {
            out->probed = 1;
            out->pkg_valid = 0;
            snprintf(out->file_kind, sizeof(out->file_kind), "invalid");
            snprintf(out->note, sizeof(out->note), "not a valid PS4/PS5 PKG header (corrupt or fake file)");
        } else {
            snprintf(out->note, sizeof(out->note), "could not verify file type from header");
        }
        http_sess_free(sess);
        free(probe_url); free(final_url); free(hdr);
        return;
    }

    /* Valid PKG magic confirmed */
    out->probed = 1;
    out->pkg_valid = 1;
    snprintf(out->file_kind, sizeof(out->file_kind), "pkg");
    snprintf(out->pkg_type, sizeof(out->pkg_type), "base");

    const char *use_url = final_url[0] ? final_url : probe_url;
    unsigned char cnt_hdr[0x100];
    int cgot = 0;
    if (cnt == 0 && got >= 0x100) {
        memcpy(cnt_hdr, hdr, 0x100);
        cgot = 0x100;
    } else {
        cgot = range_read(sess, use_url, cnt, sizeof(cnt_hdr), cnt_hdr, &info, NULL, 0);
    }

    if (cgot < 0x80 || memcmp(cnt_hdr, "\x7f" "CNT", 4) != 0) {
        snprintf(out->note, sizeof(out->note), "PKG header found, metadata table unreadable");
        http_sess_free(sess);
        free(probe_url); free(final_url); free(hdr);
        return;
    }

    pc_field(cnt_hdr + 0x40, 36, out->content_id, sizeof(out->content_id));
    derive_region(out->content_id, out->region, sizeof(out->region));
    uint32_t count = pc_be32(cnt_hdr + 0x10);
    uint32_t table = pc_be32(cnt_hdr + 0x18);
    int delta = cnt_hdr[7] == 0x1e || (pc_be32(cnt_hdr + 0x78) & 0x40100000u) != 0;
    int base_meta = 0, is_dlc_meta = 0, is_upd_meta = 0;
    char category[16] = "";

    if (count > 0 && count <= 2048) {
        size_t tbytes = (size_t)count * 32;
        if (tbytes > PC_TABLE_MAX) tbytes = PC_TABLE_MAX;
        unsigned char *tbl = malloc(tbytes);
        if (tbl) {
            int tgot = range_read(sess, use_url, cnt + table, tbytes, tbl, &info, NULL, 0);
            uint32_t sfo_off = 0, sfo_sz = 0, js_off = 0, js_sz = 0;
            uint32_t entries = tgot > 0 ? (uint32_t)(tgot / 32) : 0;
            for (uint32_t i = 0; i < entries; i++) {
                const unsigned char *e = tbl + (size_t)i * 32;
                uint32_t id = pc_be32(e), off = pc_be32(e + 16), sz = pc_be32(e + 20);
                if (id == 0x407 || id == 0x408) delta = 1;
                if (id == 0x1000 && sz > 0 && sz <= PC_PARAM_MAX) { sfo_off = off; sfo_sz = sz; }
                if (id == 0x2000 && sz > 0 && sz <= PC_PARAM_MAX) { js_off = off; js_sz = sz; }
            }
            free(tbl);

            if (sfo_sz > 0) {
                unsigned char *b = calloc(1, (size_t)sfo_sz + 1);
                if (b && range_read(sess, use_url, cnt + sfo_off, sfo_sz, b, &info, NULL, 0) == (int)sfo_sz) {
                    parse_sfo(b, sfo_sz, out, category, sizeof(category));
                }
                free(b);
            }
            if (js_sz > 0) {
                unsigned char *b = calloc(1, (size_t)js_sz + 1);
                if (b && range_read(sess, use_url, cnt + js_off, js_sz, b, &info, NULL, 0) == (int)js_sz) {
                    parse_param_json((const char *)b, out, &base_meta, &is_dlc_meta, &is_upd_meta);
                }
                free(b);
            }
        }
    }

    if (!out->title_id[0] && strlen(out->content_id) >= 16) {
        snprintf(out->title_id, sizeof(out->title_id), "%.9s", out->content_id + 7);
    }
    if (!strncmp(category, "gp", 2) || is_upd_meta || (!category[0] && delta)) {
        snprintf(out->pkg_type, sizeof(out->pkg_type), "update");
    } else if (!strncmp(category, "ac", 2) || !strncmp(category, "al", 2) || is_dlc_meta ||
               (!category[0] && cnt > 0 && !base_meta && cnt_hdr[7] == 1)) {
        snprintf(out->pkg_type, sizeof(out->pkg_type), "dlc");
    }

    check_fw(out);

    log_line("precheck: %s valid=%d type=%s tid=%s reg=%s ver=%s min_fw=%s size=%lld",
             out->file_kind, out->pkg_valid, out->pkg_type, out->title_id, out->region,
             out->version, out->min_fw, out->size);

    http_sess_free(sess);
    free(probe_url); free(final_url); free(hdr);
}

void precheck_batch_json(const char *body, jb_t *b)
{
    char console_fw[16] = "";
    platform_firmware(console_fw, sizeof(console_fw));
    const char *arr = json_get(body, "items"), *item;
    if (!arr || *arr != '[') {
        jb_printf(b, "{\"ok\":false,\"error\":\"items array is required\"}");
        return;
    }

    precheck_info_t *res = calloc(PC_MAX_ITEMS, sizeof(*res));
    char (*roles)[16] = calloc(PC_MAX_ITEMS, sizeof(*roles));
    if (!res || !roles) {
        free(res); free(roles);
        jb_printf(b, "{\"ok\":false,\"error\":\"out of memory\"}");
        return;
    }

    int n = 0;
    char *url = malloc(HTTP_URL_MAX);
    char pw[256];
    const char *p = arr;
    while (url && n < PC_MAX_ITEMS && (p = json_next(p, &item)) != NULL) {
        url[0] = 0;
        pw[0] = 0;
        roles[n][0] = 0;
        json_str(item, "url", url, HTTP_URL_MAX);
        json_str(item, "role", roles[n], sizeof(roles[n]));
        json_str(item, "password", pw, sizeof(pw));
        precheck_url(url, pw, &res[n]);
        memset(pw, 0, sizeof(pw));
        n++;
    }
    free(url);

    /* Use supplied base_title_id (installed PS5 game) when provided, otherwise derive from Base item */
    char base_tid[16] = "";
    int external_base = 0;
    if (json_str(body, "base_title_id", base_tid, sizeof(base_tid)) && base_tid[0]) {
        external_base = 1;
    } else {
        for (int i = 0; i < n; i++) {
            if ((!strcmp(roles[i], "base") || i == 0) && res[i].title_id[0]) {
                snprintf(base_tid, sizeof(base_tid), "%s", res[i].title_id);
                break;
            }
        }
    }

    jb_printf(b, "{\"ok\":true,\"console_fw\":");
    jb_str(b, console_fw);
    jb_printf(b, ",\"base_title_id\":");
    jb_str(b, base_tid);
    jb_printf(b, ",\"items\":[");
    for (int i = 0; i < n; i++) {
        const precheck_info_t *r = &res[i];
        int check_tid = base_tid[0] && r->title_id[0] && (external_base || strcmp(roles[i], "base") != 0);
        int tid_mismatch = check_tid && strcasecmp(base_tid, r->title_id) != 0;
        int tid_match = check_tid && !strcasecmp(base_tid, r->title_id);
        jb_printf(b, "%s{\"index\":%d,\"role\":", i ? "," : "", i);
        jb_str(b, roles[i][0] ? roles[i] : "base");
        jb_printf(b, ",\"probed\":%s,\"pkg_valid\":%s,\"fw_checked\":%s,\"fw_ok\":%s,\"title_mismatch\":%s,\"title_match\":%s,\"size\":%lld,\"file_kind\":",
                  r->probed ? "true" : "false", r->pkg_valid ? "true" : "false",
                  r->fw_checked ? "true" : "false", r->fw_ok ? "true" : "false",
                  tid_mismatch ? "true" : "false", tid_match ? "true" : "false", r->size);
        jb_str(b, r->file_kind);
        jb_printf(b, ",\"pkg_type\":"); jb_str(b, r->pkg_type);
        jb_printf(b, ",\"content_id\":"); jb_str(b, r->content_id);
        jb_printf(b, ",\"title_id\":"); jb_str(b, r->title_id);
        jb_printf(b, ",\"region\":"); jb_str(b, r->region);
        jb_printf(b, ",\"version\":"); jb_str(b, r->version);
        jb_printf(b, ",\"name\":"); jb_str(b, r->name);
        jb_printf(b, ",\"min_fw\":"); jb_str(b, r->min_fw);
        jb_printf(b, ",\"console_fw\":"); jb_str(b, r->console_fw);
        jb_printf(b, ",\"filename\":"); jb_str(b, r->filename);
        jb_printf(b, ",\"note\":"); jb_str(b, r->note);
        jb_printf(b, "}");
    }
    jb_printf(b, "]}");
    free(res);
    free(roles);
}
