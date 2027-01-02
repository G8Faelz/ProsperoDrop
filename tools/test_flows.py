#!/usr/bin/env python3
"""Automated end-to-end API & UI contract test suite for ProsperoDrop PS5.

Runs against the local mock server (default http://127.0.0.1:8130).
Usage:
  python tools/test_flows.py
  python tools/test_flows.py --base http://127.0.0.1:8130
"""
import argparse
import json
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CHECKS = 0
FAILS = 0


def expect(cond, msg):
    global CHECKS, FAILS
    CHECKS += 1
    if cond:
        print(f"  [OK]   {msg}")
    else:
        FAILS += 1
        print(f"  [FAIL] {msg}")


def req_json(base, method, path, body=None, raw_bytes=None, headers=None):
    hdrs = dict(headers or {})
    data = None
    if raw_bytes is not None:
        data = raw_bytes
        hdrs.setdefault("Content-Type", "application/octet-stream")
    elif body is not None:
        data = json.dumps(body).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")
    r = urllib.request.Request(base + path, data=data, headers=hdrs, method=method)
    try:
        with urllib.request.urlopen(r, timeout=8) as resp:
            txt = resp.read().decode("utf-8", "replace")
            return resp.status, (json.loads(txt) if txt.startswith("{") or txt.startswith("[") else txt)
    except urllib.error.HTTPError as e:
        txt = e.read().decode("utf-8", "replace")
        try:
            return e.code, json.loads(txt)
        except Exception:
            return e.code, txt


def test_static_contracts():
    print("=== 1. Static Button, ES2018 & Bridge Contracts ===")
    html = (ROOT / "web/index.html").read_text(encoding="utf-8")

    # Verify zero linear-gradient or var(--trail) on button selectors
    bad_btn = []
    for m in re.finditer(r"([^{};]+)\{([^{}]+)\}", html):
        sel = " ".join(m.group(1).split())
        decl = m.group(2)
        if any(k in sel for k in [".btn.primary", "nav button.sel", ".upd-pill.beta", ".hg-btn"]):
            if "linear-gradient" in decl or "var(--trail)" in decl:
                bad_btn.append(f"{sel} -> {decl.strip()[:90]}")
    expect(len(bad_btn) == 0, f"zero button CSS rules use gradients or var(--trail) ({len(bad_btn)} bad)")
    for b in bad_btn:
        print(f"         BAD: {b}")

    # Verify ES2018 safety across main <script> block (no optional chaining / nullish coalescing)
    sm = re.search(r"<script>([\s\S]*)</script>", html)
    expect(bool(sm), "main <script> block found")
    if sm:
        js = sm.group(1)
        # Strip line comments and string literals lightly to reduce false positives in i18n strings
        js_code = re.sub(r"//.*", "", js)
        js_code = re.sub(r'"(?:\\.|[^"\\])*"', '""', js_code)
        js_code = re.sub(r"'(?:\\.|[^'\\])*'", "''", js_code)
        has_nc = bool(re.search(r"\?\?", js_code))
        has_oc = bool(re.search(r"[A-Za-z0-9_)\]]\?\.[A-Za-z_(\[]", js_code))
        expect(not has_nc, "main <script> avoids ES2020 nullish coalescing (??)")
        expect(not has_oc, "main <script> avoids ES2020 optional chaining (?.)")

    # Verify local-transfer resilience symbols
    expect("xhr.timeout = 45000;" in html and "xhr.ontimeout" in html, "XHR 45s timeout + ontimeout present")
    expect("const maxWorkers = dev.isMobile ? 2 : 4;" in html, "mobile local-stream worker cap = 2")
    expect("const maxWorkers = isUsb ? 1 : (dev.isMobile ? 2 : 4);" in html, "mobile upload worker cap = 2")
    expect("waitOnlineBriefly(ctrl, 6000)" in html, "offline wait guard present for mobile transfers")


def test_api_flows(base):
    print(f"\n=== 2. End-to-End Mock API Flows ({base}) ===")
    # State & version match
    ver_h = (ROOT / "src/version.h").read_text(encoding="utf-8")
    exp_ver = re.search(r'#define PSDM_VERSION "([^"]+)"', ver_h).group(1)
    exp_build = int(re.search(r"#define PSDM_BUILD\s+(\d+)", ver_h).group(1))
    code, st = req_json(base, "GET", "/api/state")
    expect(code == 200 and st.get("version") == exp_ver and st.get("build") == exp_build,
           f"/api/state reports live version {exp_ver} (build {exp_build})")
    expect("ps5_net" in st, "/api/state exposes ps5_net")

    # Direct download lifecycle: enqueue -> pause -> resume -> delete
    code, bad_dl = req_json(base, "POST", "/api/downloads", {"url": "ftp://invalid.example/file.pkg", "dir": "/data"})
    expect(code == 400, "invalid scheme download rejected with HTTP 400")

    code, d_add = req_json(base, "POST", "/api/downloads", {
        "url": "https://cdn.example.org/TestGame-PPSA01716.pkg", "dir": "/data/games", "connections": 8
    })
    did = d_add.get("id") if isinstance(d_add, dict) else None
    expect(code == 200 and bool(did), f"direct download enqueued (id={did})")
    if did:
        code, _ = req_json(base, "POST", f"/api/downloads/{did}/pause")
        expect(code == 200, "direct download paused")
        code, _ = req_json(base, "POST", f"/api/downloads/{did}/resume")
        expect(code == 200, "direct download resumed")
        code, _ = req_json(base, "DELETE", f"/api/downloads/{did}")
        expect(code == 200, "direct download deleted")

    # 4-bridge key validation + enqueue + cleanup
    for prov, key_path, add_path in [
        ("torbox", "/api/torbox/key", "/api/torbox"),
        ("realdebrid", "/api/realdebrid/key", None),
        ("alldebrid", "/api/alldebrid/key", None),
        ("premiumize", "/api/premiumize/key", "/api/premiumize"),
    ]:
        code, _ = req_json(base, "POST", key_path, {"key": "bad"})
        expect(code == 400, f"{prov} short/invalid key rejected (HTTP 400)")
        code, _ = req_json(base, "POST", key_path, {"key": "valid_demo_key_12345"})
        expect(code == 200, f"{prov} valid demo key accepted")
        if add_path:
            code, _ = req_json(base, "POST", add_path, {"link": "https://1fichier.com/?demo12345", "dir": "/data/games"})
            expect(code == 200, f"{prov} hoster job accepted")
        code, lib = req_json(base, "GET", f"/api/{prov}/library")
        expect(code == 200 and isinstance(lib, dict), f"{prov} library endpoint returns JSON")

    # Clean up added bridge jobs so mock stays tidy
    _, st2 = req_json(base, "GET", "/api/state")
    for prov in ("torbox", "premiumize"):
        for j in (st2.get(prov) or []):
            if "demo12345" in (j.get("name") or ""):
                req_json(base, "DELETE", f"/api/{prov}/{j['id']}")

    # 1x local stream lifecycle: start -> next -> chunk
    code, ls = req_json(base, "POST", "/api/local-stream/start", {
        "name": "MobileTest-PPSA01716.pkg", "size": 4096, "title_id": "PPSA01716", "workers": 2
    })
    expect(code == 200 and bool(ls.get("id")), "local-stream start succeeds")
    sid = ls.get("id", 0)
    code, nxt = req_json(base, "GET", f"/api/local-stream/next?id={sid}&max=2")
    expect(code == 200 and nxt.get("ok") is True, "local-stream next responds OK")
    code, ch = req_json(base, "POST", f"/api/local-stream/chunk?id={sid}&req=1&start=0&end=15", raw_bytes=b"0123456789abcdef")
    expect(code == 200 and ch.get("ok") is True, "local-stream chunk POST responds OK")

    # Multi-chunk upload lifecycle: init -> chunk -> finish
    code, up = req_json(base, "POST", "/api/upload/init", {
        "dir": "/data/games", "name": "MobileUpload.pkg", "rel_path": "", "size": 32
    })
    uid = up.get("id") if isinstance(up, dict) else None
    expect(code == 200 and bool(uid), f"upload init succeeds (id={uid})")
    code, uc = req_json(base, "POST", f"/api/upload/chunk?id={uid}&off=0", raw_bytes=b"A" * 32)
    expect(code == 200 and uc.get("got") == 32, "upload chunk writes exact byte count")
    code, uf = req_json(base, "POST", "/api/upload/finish", {
        "id": uid, "action": "install", "delete_after": False, "auto_install": True, "password": ""
    })
    expect(code == 200 and uf.get("ok") is True, "upload finish succeeds")

    # Precheck & installed games
    code, pc = req_json(base, "POST", "/api/precheck/local", {
        "items": [
            {"name": "Base.pkg", "pkg_type": "base", "title_id": "CUSA18676", "region": "USA", "version": "01.00", "marriage_digest": "AAA111"},
            {"name": "BadPatch.pkg", "pkg_type": "update", "title_id": "CUSA18676", "region": "USA", "version": "01.05", "marriage_digest": "BBB222"},
        ]
    })
    items = pc.get("items") or [] if isinstance(pc, dict) else []
    expect(code == 200 and len(items) == 2 and items[1].get("marriage_mismatch") is True,
           "precheck/local detects mismatched update signature")

    code, inst = req_json(base, "GET", "/api/pkg/installed")
    expect(code == 200 and isinstance(inst.get("games"), list), f"pkg/installed returns {len(inst.get('games', []))} game(s)")

    # Hosters & HTML page check
    code, hst = req_json(base, "GET", "/api/debrid/hosters")
    expect(code == 200, "/api/debrid/hosters returns HTTP 200")
    code, page = req_json(base, "GET", "/")
    expect(code == 200 and "ProsperoDrop" in str(page), "GET / serves web/index.html")


def main():
    ap = argparse.ArgumentParser(description="ProsperoDrop PS5 end-to-end test suite")
    ap.add_argument("--base", default="http://127.0.0.1:8130", help="Mock server base URL")
    args = ap.parse_args()
    test_static_contracts()
    test_api_flows(args.base.rstrip("/"))
    print(f"\ntest_flows: {CHECKS} checks, {FAILS} failures")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
