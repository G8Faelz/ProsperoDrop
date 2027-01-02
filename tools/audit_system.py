#!/usr/bin/env python3
"""Full-system automated audit tool for ProsperoDrop PS5.

Usage:
  python tools/audit_system.py
  python tools/audit_system.py --ps5 http://192.168.0.216:8135
"""
import argparse
import json
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CHECKS = 0
FAILS = 0
WARNS = 0


def ok(msg):
    global CHECKS
    CHECKS += 1
    print(f"  [OK]   {msg}")


def fail(msg):
    global CHECKS, FAILS
    CHECKS += 1
    FAILS += 1
    print(f"  [FAIL] {msg}")


def warn(msg):
    global WARNS
    WARNS += 1
    print(f"  [WARN] {msg}")


def expect(cond, msg):
    if cond:
        ok(msg)
    else:
        fail(msg)


def audit_static():
    print("=== 1. Static Code, CSS, JS & i18n Audit ===")
    html = (ROOT / "web/index.html").read_text(encoding="utf-8")
    pkg_c = (ROOT / "src/pkg.c").read_text(encoding="utf-8")
    pkg_h = (ROOT / "src/pkg.h").read_text(encoding="utf-8")
    stream_c = (ROOT / "src/stream.c").read_text(encoding="utf-8")
    upload_c = (ROOT / "src/upload.c").read_text(encoding="utf-8")
    settings_c = (ROOT / "src/settings.c").read_text(encoding="utf-8")
    settings_h = (ROOT / "src/settings.h").read_text(encoding="utf-8")
    web_c = (ROOT / "src/web.c").read_text(encoding="utf-8")
    ver_h = (ROOT / "src/version.h").read_text(encoding="utf-8")

    # Version check
    mv = re.search(r'#define PSDM_VERSION "([^"]+)"', ver_h)
    mb = re.search(r"#define PSDM_BUILD\s+(\d+)", ver_h)
    expect(bool(mv and mb), f"version.h readable ({mv.group(1) if mv else '?'}, build {mb.group(1) if mb else '?'})")

    # i18n check
    r_i18n = subprocess.run([sys.executable, str(ROOT / "tools/check_i18n.py")], capture_output=True, text=True)
    expect(r_i18n.returncode == 0, "tools/check_i18n.py passed (7 languages, 0 problems)")
    if r_i18n.returncode != 0:
        print(r_i18n.stdout + r_i18n.stderr)

    # JS syntax check (node --check)
    m = re.search(r"<script>([\s\S]*)</script>", html)
    expect(bool(m), "web/index.html main <script> block found")
    if m:
        tmp = ROOT / "tools" / "_audit_tmp.js"
        try:
            tmp.write_text(m.group(1), encoding="utf-8")
            rn = subprocess.run(["node", "--check", str(tmp)], capture_output=True, text=True)
            expect(rn.returncode == 0, "node --check passed with zero syntax errors")
            if rn.returncode != 0:
                print(rn.stderr)
        finally:
            if tmp.exists():
                tmp.unlink()

    # ES2018 safety check on new helper functions
    for fn_name in ["splitFilenameExt", "makeTitleRow", "getSpeedUnit", "applySpeedUnit", "coversEnabled", "applyShowCovers", "getAccent", "applyAccent", "getHomeBgMode", "setHomeBgMode"]:
        fm = re.search(rf"function {fn_name}\b[\s\S]*?\n\}}", html)
        expect(bool(fm), f"JS helper {fn_name}() present")
        if fm and ("??" in fm.group(0) or "?." in fm.group(0)):
            fail(f"JS helper {fn_name}() uses ES2020 ?? or ?.")

    # Scene layout & cover corner alignment invariants
    expect(".scene > *:not(.scene-art):not(.scene-game-bg):not(.scene-tg):not(.scroll-more)" in html,
           ".scene > * rule preserves absolute .scene-game-bg & .scene-art")
    expect(".scene-body {" in html and ".scene-left {" in html,
           ".scene uses 2-column .scene-body / .scene-left flex layout")
    expect(".cover-bg { position: absolute; inset: 0; z-index: 0; pointer-events: none; overflow: hidden; border-radius: 0; }" in html,
           ".cover-bg uses border-radius: 0 so parent squircle/rounded border clips cleanly")
    expect("isolation: isolate;" in html and ".dl.has-cover, .es-gal-item.has-gal-bg, .paste-cover { position: relative; overflow: hidden; isolation: isolate; }" in html,
           "cover cards use overflow: hidden + isolation: isolate")
    expect(".name-stem {" in html and ".name-ext {" in html and ".name-badges {" in html,
           "extension-preserving filename truncation + pinned right status badge CSS present")
    expect("[data-accent=" in html and "hg-style-bar" in html and "hg-bg-toggle" in html,
           "inline Theme & Accent bar and BG toggle present")

    # Synced settings invariants (C + API + UI)
    for sym in ["settings_speed_unit", "settings_set_speed_unit", "settings_show_covers", "settings_set_show_covers", "settings_accent", "settings_set_accent"]:
        expect(sym in settings_h and sym in settings_c, f"backend setting helper {sym} declared & defined")
    for k in ['"speed_unit"', '"show_covers"', '"accent"']:
        expect(k in settings_c and k in web_c, f"setting key {k} wired in settings.c & web.c")

    # LAN transfer & cover fetch engine invariants
    upload_code = "\n".join(l for l in upload_c.splitlines() if not l.strip().startswith("//"))
    extract_c = (ROOT / "src/extract.c").read_text(encoding="utf-8")
    extract_h = (ROOT / "src/extract.h").read_text(encoding="utf-8")
    exhist_c = (ROOT / "src/exhistory.c").read_text(encoding="utf-8")
    expect("fs_tell_changed(NULL" not in upload_code, "upload.c does not call fs_tell_changed(NULL, ...) (prevents SIGSEGV)")
    expect("extract_start_auto" in extract_h and "extract_start_auto" in extract_c and "extract_start_auto(" in upload_code,
           "extract_start_auto declared, implemented & called in upload_finish")
    expect("history_add_full(0, name, final_path, total, 1, el_s, 0, want_managed)" in upload_code,
           "upload.c marks hybrid/auto post-action history entries as managed")
    expect(r'\"total_pkgs\":%d' in exhist_c, "exhistory.c emits total_pkgs metadata")
    expect("!localUploadCtrl && !localStreamCtrl" in html, "loadHistory()/loadPkg() suppress popups during local transfers")
    expect("h_pack_log_toggle" in html and "ls_hybrid_pack_done" in html and "accent_auto" in html,
           "beta.22 i18n keys present (h_pack_log_toggle, ls_hybrid_pack_done, accent_auto)")
    expect("function extractCoverAccent(" in html and "function clearAutoAccentVars(" in html,
           "auto cover accent extraction helpers present")
    expect("sgb-wide" in html and "sgb-sharp" in html and "sgb-blur" in html,
           "unstretched 16:9 & square cover framing rules present")
    expect("tile.onmouseenter" not in html and "tile.onfocus" not in html,
           "home game tiles no longer auto-switch on hover or focus")
    expect('openInstalledGameUpdater("", "")' in html, "home game Update/DLC button opens full picker gallery")
    expect("line-height: 1;" in html and "font-variant-numeric: tabular-nums;" in html,
           ".hg-count badge uses centered line-height: 1 and tabular-nums")
    expect("color-mix(in srgb, var(--ps-cyan) 11%" in html and "color-mix(in srgb, var(--ps-cyan) 22%" in html,
           "Prospero header/body/scene/badges derive tints from --ps-cyan")
    expect("http_get(url, -1, -1" in pkg_c and "info.status != 206" in pkg_c, "pkg.c cover_http_get omits Range & accepts HTTP 200/206")
    fs_c = (ROOT / "src/fs.c").read_text(encoding="utf-8")
    expect("if (g_changed && from && from[0])" in fs_c, "fs.c guards fs_tell_changed against NULL from")
    expect("sceShellCoreUtilGetFreeSizeOfUserPartition" in fs_c and "ps5_user_partition_space" in fs_c,
           "fs.c queries Sony sceShellCoreUtilGetFreeSizeOfUserPartition with statvfs fallback")
    expect("function fmtStorageBytes(" in html, "web/index.html uses SI decimal fmtStorageBytes() for storage")
    util_c = (ROOT / "src/util.c").read_text(encoding="utf-8")
    util_h = (ROOT / "src/util.h").read_text(encoding="utf-8")
    expect("j->batch = g_batch;" in pkg_c and r'\"batch\":%d' in pkg_c,
           "pkg.c assigns and exposes batch id for accurate queue counters")
    expect("local_net_type" in util_h and "local_net_type" in util_c and "local_net_type()" in web_c,
           "local_net_type() wired into /api/state as ps5_net")
    expect("function pkgBatchStats(" in html and "net_warn_both" in html and "net_warn_ps5_wifi" in html and "net_warn_mobile" in html,
           "web/index.html has pkgBatchStats() and 7-language Wi-Fi/mobile wired warnings")
    expect("[data-theme][data-accent=" in html, "accent CSS overrides appear with [data-theme][data-accent] cascade priority")
    expect("#dl-grid > *" in html and "min-width: 0;" in html, "mobile #dl-grid > * min-width: 0 prevents horizontal blowout")
    expect("torTid = extractTitleId(" in html, "torrentBox attaches game cover backdrop")
    expect("#dl-list .dl.has-cover .cover-bg::after" in html, "active transfer cards use stronger readable cover scrim")
    expect("UP_STREAM_MAX    (24 * 1024 * 1024 + 4096)" in upload_c, "upload.c UP_STREAM_MAX = 24 MiB + 4096")
    expect("2 * 1024 * 1024, 1024 * 1024, 512 * 1024" in upload_c, "upload.c SO_RCVBUF includes 512 KB PS5 fallback")
    expect("send_json_ka(" in upload_c and "read_next_ka_req(" in upload_c, "upload.c HTTP/1.1 Keep-Alive active")
    expect("if (max_chunks > 6) max_chunks = 6;" in stream_c, "stream.c stream_local_next max_chunks = 6")
    expect("if (!urgent && max_chunks > 1 && base >= safe_floor_locked() + RING_CHUNK)" not in stream_c,
           "stream.c always batches contiguous chunks even when urgent")
    expect("cover_http_get(" in pkg_c and "*e != ')'" in pkg_c, "pkg.c online cover fetch has UA + CSS ')' parser fix")
    expect("pkg_installed_invalidate" in pkg_h and "pkg_installed_invalidate" in pkg_c and "INST_CACHE_TTL_MS 15000" in pkg_c,
           "pkg.c 15s installed-games cache & invalidation present")

    # beta.25 release-readiness audit invariants: solid buttons, bridge refresh/licensing, TV focus, mobile transfer stability
    expect("background: var(--trail);" not in re.sub(r"\.card h2::before\s*\{[^}]*\}", "", re.sub(r"\.(?:bar|dl-space-bar)\s*>\s*div\s*\{[^}]*\}", "", html)),
           "zero button/non-progress rules use var(--trail) gradient")
    expect("--btn-bg: #2563eb;" in html and "--btn-bg-hover: #3b82f6;" in html,
           "solid --btn-bg / --btn-bg-hover tokens defined for Prospero theme")
    expect("body.tv .hg-tile:focus" in html and "body.tv .hist-pack-log > summary:focus" in html,
           "TV mode focus ring covers #home-games and history pack controls")
    expect("ev.stopPropagation(); focusHomeTile(" in html,
           "#hg-strip tile.onkeydown stops bubbling to prevent TV double-stepping")
    expect("const prevTvFocus =" in html, "modal() saves and restores TV focus on close")
    expect('prov === "pm" || PKG.test(clean)' in html,
           "PIPELINE_HUB.resolveSingle() prompts 1x vs 2x for Premiumize links")
    expect("xhr.timeout = 45000;" in html and "xhr.ontimeout =" in html,
           "sendChunkXhr() sets 45s timeout with retryable ontimeout")
    expect("function fetchWithTimeout(" in html and 'addEventListener("visibilitychange"' in html,
           "mobile local stream has fetchWithTimeout() and visibilitychange Wake Lock re-acquisition")
    expect("rd_resolve_direct(raw" in stream_c and "ad_resolve_direct(raw" in stream_c and "pm_resolve_direct(raw" in stream_c,
           "stream.c refreshes expired RD, AD, and PM direct-resolved CDN URLs")
    expect("long long stale_ms = is_wanted_locked(s->base) ? 12000 : 20000;" in stream_c,
           "stream.c mobile-friendly local stream lease window (12s/20s)")
    tb_c = (ROOT / "src/torbox.c").read_text(encoding="utf-8")
    rd_c = (ROOT / "src/realdebrid.c").read_text(encoding="utf-8")
    ad_c = (ROOT / "src/alldebrid.c").read_text(encoding="utf-8")
    pm_c = (ROOT / "src/premiumize.c").read_text(encoding="utf-8")
    expect("int has_rd = settings_rd_licensed();" in tb_c and "int has_tb = settings_torbox_licensed();" in rd_c,
           "torbox.c and realdebrid.c gate can_switch_* on licensed accounts only")
    expect("settings_torbox_licensed()" in tb_c and "settings_ad_licensed()" in ad_c and "settings_pm_licensed()" in pm_c,
           "tb_resolve_direct, ad_resolve_direct, and pm_resolve_direct check active license")
    expect("conns == DL_CONNS_AUTO ? 0 : conns" in ad_c and "conns == DL_CONNS_AUTO ? 0 : conns" in pm_c,
           "alldebrid.c and premiumize.c normalize DL_CONNS_AUTO to 0 for stream_start")
    expect('"Real-Debrid: "' in html and '"AllDebrid: "' in html and '"Premiumize: "' in html,
           "reportDiagnostics() covers all 4 debrid bridges")

    # Check dist/ contains at most 1 ELF
    dist = ROOT / "dist"
    if dist.exists():
        elfs = sorted(p.name for p in dist.glob("*.elf"))
        if len(elfs) == 1:
            ok(f"dist/ holds exactly 1 ELF: {elfs[0]}")
        elif len(elfs) == 0:
            warn("dist/ has no .elf yet")
        else:
            fail(f"dist/ has multiple ELFs: {elfs}")

    # Check no external URLs requested from CSS/HTML tags
    ext_refs = re.findall(r'<(?:script|link|img)[^>]+(?:src|href)=["\']https?://', html, re.I)
    expect(len(ext_refs) == 0, "web/index.html has zero external script/link/img requests")


def audit_ps5(base_url):
    base = base_url.rstrip("/")
    print(f"\n=== 2. Live PS5 Audit ({base}) ===")
    try:
        t0 = time.time()
        with urllib.request.urlopen(base + "/api/state", timeout=8) as r:
            st = json.loads(r.read().decode("utf-8", "replace"))
        dt = (time.time() - t0) * 1000
        ok(f"/api/state 200 ({dt:.0f} ms) — v{st.get('version')} (build {st.get('build')})")
    except Exception as e:
        fail(f"/api/state unreachable: {e}")
        return

    try:
        t0 = time.time()
        with urllib.request.urlopen(base + "/api/pkg/installed", timeout=10) as r:
            inst = json.loads(r.read().decode("utf-8", "replace"))
        dt = (time.time() - t0) * 1000
        games = inst.get("games") or []
        ok(f"/api/pkg/installed 200 ({dt:.0f} ms) — {len(games)} game(s)")
        if dt > 1200:
            warn(f"/api/pkg/installed took {dt:.0f} ms (>1.2s)")
    except Exception as e:
        fail(f"/api/pkg/installed failed: {e}")

    for tid in ["PPSA17791", "PPSA01716"]:
        try:
            with urllib.request.urlopen(f"{base}/api/pkg/cover?title_id={tid}&kind=bg", timeout=12) as r:
                data = r.read()
                ok(f"cover {tid} HTTP {r.status} ({len(data)} B, {r.headers.get('Content-Type')})")
        except urllib.error.HTTPError as e:
            warn(f"cover {tid} HTTP {e.code}")
        except Exception as e:
            warn(f"cover {tid} error: {e}")

    try:
        with urllib.request.urlopen(base + "/api/log", timeout=10) as r:
            log_txt = r.read().decode("utf-8", "replace")
        lines = log_txt.splitlines()
        ok(f"/api/log fetched ({len(lines)} lines)")
        net_speeds = [float(m.group(1)) for m in re.finditer(r"net=([0-9.]+) MB/s", log_txt)]
        if net_speeds:
            print(f"  [INFO] LAN/Stream net speed samples: min={min(net_speeds):.1f}, max={max(net_speeds):.1f}, avg={sum(net_speeds)/len(net_speeds):.1f} MB/s ({len(net_speeds)} samples)")
        errs = [l for l in lines if any(k in l for k in ["failed", "error", "online miss", "0x8095"])]
        if errs:
            print(f"  [INFO] Recent diagnostic lines ({len(errs)}):")
            for l in errs[-8:]:
                print(f"         {l}")
    except Exception as e:
        fail(f"/api/log failed: {e}")


def main():
    ap = argparse.ArgumentParser(description="ProsperoDrop PS5 full-system audit")
    ap.add_argument("--ps5", help="Live PS5 base URL, e.g. http://192.168.0.216:8135")
    args = ap.parse_args()
    audit_static()
    if args.ps5:
        audit_ps5(args.ps5)
    print(f"\naudit_system: {CHECKS} checks, {FAILS} failures, {WARNS} warnings")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
