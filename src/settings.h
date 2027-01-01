#ifndef SETTINGS_H
#define SETTINGS_H

#include "json.h"

#include <stddef.h>

#define SETTINGS_KEY_MAX 128
#define SETTINGS_RD_TOKEN_MAX 512

/* Loads state_dir/settings.json. */
void settings_init(const char *state_dir);

/* The speed limit of all downloads together, in bytes a second; 0 for none. */
long long settings_limit(void);

/* Changes and saves it. */
void settings_set_limit(long long bytes);

/* Adds a folder to the favourites, or takes it out. Returns 0 with err set. */
int settings_favorite(const char *path, int on, char *err, size_t errn);

/* A folder was moved to `to`, or deleted when to is NULL: the favourites inside it follow. */
void settings_path_changed(const char *from, const char *to);

/* "settings":{"limit","favorites":[...]} for /api/state. */
void settings_json(jb_t *b);

/* Copies the TorBox key ("" for none). Returns 1 when there is one. */
int settings_torbox_key(char *out, size_t n);

/* Saves the TorBox key; "" removes it. */
void settings_set_torbox_key(const char *key);

/* 1 when pasted links use TorBox by default. */
int settings_torbox_default(void);

/* Changes and saves whether pasted links use TorBox by default. */
void settings_set_torbox_default(int on);

/* Updates whether the saved TorBox account has an active paid subscription/plan. */
void settings_set_torbox_licensed(int licensed);

/* Updates TorBox display info (plan name and remaining days, display-only, never secret). */
void settings_set_torbox_info(int licensed, const char *plan, int days);

/* 1 when a TorBox key is saved and has an active paid subscription/plan. */
int settings_torbox_licensed(void);

/* Copies the ranked TorBox CDN failover order CSV (e.g. "latm,hare,snam"). */
void settings_tb_cdn_order(char *out, size_t n);

/* Saves the ranked TorBox CDN failover order CSV and currently active CDN region. */
void settings_set_tb_cdn_order(const char *csv, const char *active);

/* Copies the Real-Debrid token ("" for none). Returns 1 when there is one. */
int settings_rd_token(char *out, size_t n);

/* Copies saved Real-Debrid OAuth refresh credentials. Returns 1 when OAuth refresh is available. */
int settings_rd_oauth(char *refresh, size_t rn, char *cid, size_t cn, char *csec, size_t sn, long long *expires_at);

/* Saves a Real-Debrid private API token (clears OAuth fields); "" disconnects and clears defaults. */
void settings_set_rd_token(const char *token);

/* Saves Real-Debrid OAuth access/refresh credentials. */
void settings_set_rd_oauth(const char *token, const char *refresh, const char *cid, const char *csec, long long expires_at);

/* 1 when pasted links use Real-Debrid by default. */
int settings_rd_default(void);

/* Changes and saves whether pasted links use Real-Debrid by default. */
void settings_set_rd_default(int on);

/* Updates whether the saved Real-Debrid account is Premium (licensed), days left, and username. */
void settings_set_rd_license(int licensed, int days, const char *user);

/* 1 when a Real-Debrid token is saved and the account is Premium. */
int settings_rd_licensed(void);

/* Copies the AllDebrid API key ("" for none). Returns 1 when there is one. */
int settings_ad_key(char *out, size_t n);

/* Saves the AllDebrid API key; "" disconnects and clears defaults. */
void settings_set_ad_key(const char *key);

/* 1 when pasted links use AllDebrid by default. */
int settings_ad_default(void);

/* Changes and saves whether pasted links use AllDebrid by default. */
void settings_set_ad_default(int on);

/* Updates whether the saved AllDebrid account is Premium (licensed), days left, and username. */
void settings_set_ad_license(int licensed, int days, const char *user);

/* 1 when an AllDebrid key is saved and the account is Premium. */
int settings_ad_licensed(void);

/* Copies the Premiumize API key ("" for none). Returns 1 when there is one. */
int settings_pm_key(char *out, size_t n);

/* Saves the Premiumize API key; "" disconnects and clears defaults. */
void settings_set_pm_key(const char *key);

/* 1 when pasted links use Premiumize by default. */
int settings_pm_default(void);

/* Changes and saves whether pasted links use Premiumize by default. */
void settings_set_pm_default(int on);

/* Updates whether the saved Premiumize account is Premium (licensed), days left, and customer ID. */
void settings_set_pm_license(int licensed, int days, const char *user);

/* 1 when a Premiumize key is saved and the account is Premium. */
int settings_pm_licensed(void);

/* Number of days to keep download/extraction/install history (0 = never auto-clean, default 3). */
int settings_history_days(void);

/* Changes and saves history retention days (clamped 0..365). */
void settings_set_history_days(int days);

/* Copies the saved UI theme name (default "prospero"). */
void settings_theme(char *out, size_t n);

/* Changes and saves the UI theme name (validated against allowed themes). */
void settings_set_theme(const char *theme);

/* Copies the saved speed unit ("mbps" or "mbs"). */
void settings_speed_unit(char *out, size_t n);

/* Changes and saves the speed unit ("mbps" or "mbs"). */
void settings_set_speed_unit(const char *unit);

/* 1 when game covers/icons are shown across the dashboard (default 1). */
int settings_show_covers(void);

/* Changes and saves whether game covers/icons are shown. */
void settings_set_show_covers(int on);

/* Copies the saved accent color key (default "default"). */
void settings_accent(char *out, size_t n);

/* Changes and saves the accent color key (validated). */
void settings_set_accent(const char *accent);

/* 1 when PKG files should default to auto-delete after installation completes. */
int settings_pkg_auto_delete(void);

/* Changes and saves whether PKG files default to auto-delete after installation. */
void settings_set_pkg_auto_delete(int on);

/* Changes and saves whether finished PKG downloads auto-install after a countdown. */
void settings_set_pkg_auto_install(int on);

/* Changes and saves whether finished archive downloads auto-extract after a countdown. */
void settings_set_arc_auto_extract(int on);

/* Changes and saves whether archives are deleted automatically after successful extraction. */
void settings_set_arc_auto_delete(int on);

/* 1 when direct .pkg/.fpkg links stream straight into the PS5 installer (1x disk space). */
int settings_pkg_stream_install(void);

/* Changes and saves whether direct .pkg/.fpkg links use streaming install. */
void settings_set_pkg_stream_install(int on);

/* 1 when automatic startup/periodic GitHub update checks are enabled (default 1). */
int settings_auto_update_check(void);

/* Changes and saves whether automatic update checks are enabled. */
void settings_set_auto_update_check(int on);

/* 1 when update checks also include GitHub Beta pre-releases (default 0). */
int settings_beta_updates(void);

/* Changes and saves whether update checks include Beta pre-releases. */
void settings_set_beta_updates(int on);

/* Sets countdown in seconds (0 = disabled, max 30) for choosing Debrid service. */
void settings_set_cd_debrid(int sec);

/* Sets countdown in seconds (0 = disabled, max 30) for choosing Direct vs Disk install. */
void settings_set_cd_mode(int sec);

/* Sets countdown in seconds (0 = disabled, max 30) for starting torrent file download. */
void settings_set_cd_torrent(int sec);

/* Sets countdown in seconds (0 = disabled, max 30) for post-download auto-install/extract/delete prompts. */
void settings_set_cd_action(int sec);

/* 1 when the page should ask for support: after `downloads` finished downloads, and not before the date last set. now in seconds. */
int settings_support_due(int downloads, long long now);

/* The user closed the support balloon (supported = 0) or opened the ways to support (1): it waits 7 or 30 days. */
void settings_support_answered(int supported, long long now);

#endif /* SETTINGS_H */
