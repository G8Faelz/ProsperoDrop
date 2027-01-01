#ifndef RESOLVE_H
#define RESOLVE_H

#include "http.h"

#include <stddef.h>

/* The link of the file itself, for the page links of the sites in docs/SPECS.md. Asks the site for its
 * page or API when needed. Writes an optional Cookie value to out_cookie (may be NULL).
 * Returns 0 for any other link, and when the page has no direct file. */
int resolve_link_ex(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n,
                    char *out_cookie, size_t cookie_n);

/* Same as resolve_link_ex without returning cookies. */
int resolve_link(const char *url, int insecure, const http_opts_t *opts, char *out, size_t n);

/* The same, without asking the site: for links that only need to be written another way. */
int resolve_rewrite(const char *url, char *out, size_t n);

/* Pure page/API parsers (unit-testable). Return 1 when a valid direct file link is found. */
int resolve_mediafire_page(const char *html, char *out, size_t n);
int resolve_fuckingfast_page(const char *html, char *out, size_t n);
int resolve_qiwi_page(const char *html, char *out, size_t n);
int resolve_gofile_json(const char *json, char *out, size_t n);
int resolve_rootz_json(const char *json, char *out, size_t n);

#endif /* RESOLVE_H */
