#!/usr/bin/env python3
"""Real-link & multi-bridge connection benchmark tool for ProsperoDrop PS5.

Reads credentials saved by `python tools/mock_server.py 8130 --live` from
.ps5dm_local_secrets.json (git-ignored) and benchmarks each link across:
  - Direct (no bridge)
  - TorBox (if connected & licensed)
  - Real-Debrid (if connected & licensed)
  - AllDebrid (if connected & licensed)

Sweeps simultaneous Range connections (4, 8, 16, 24, 32, 48) in memory-sink
mode (zero SSD writes) to reveal real Mbps/MB/s throughput and HTTP 429/403
rate-limit ceilings.

Usage:
  python tools/bench_debrid.py "https://example.com/file.pkg"
  python tools/bench_debrid.py --burst 4 --conns 4,8,16,24,32 "https://..."
"""
import argparse
import http.client
import ssl
import sys
import threading
import time
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import live_engine as le  # noqa: E402


def burst_test(url, conns, burst_s):
    parsed = urllib.parse.urlparse(url)
    use_tls = parsed.scheme == "https"
    port = parsed.port or (443 if use_tls else 80)
    host = parsed.hostname
    path = (parsed.path or "/") + (f"?{parsed.query}" if parsed.query else "")
    ctx = ssl.create_default_context() if use_tls else None

    st, rh, head, final_u, err = le.http_req("GET", url, headers={"Range": "bytes=0-1023"}, timeout=15)
    if st not in (200, 206):
        return {"ok": False, "err": f"probe HTTP {st} {err}"}
    if final_u and final_u != url:
        parsed = urllib.parse.urlparse(final_u)
        use_tls = parsed.scheme == "https"
        port = parsed.port or (443 if use_tls else 80)
        host = parsed.hostname
        path = (parsed.path or "/") + (f"?{parsed.query}" if parsed.query else "")
    total = le.parse_content_range_total(rh.get("Content-Range") or rh.get("content-range") or "")
    ranges = (st == 206) or ((rh.get("Accept-Ranges") or "").lower() == "bytes")
    if not ranges:
        conns = 1
    seg = max(1024 * 1024, (total // max(1, conns * 2)) if total > 0 else 8 * 1024 * 1024)
    seg = min(seg, 16 * 1024 * 1024)

    lock = threading.Lock()
    stop = threading.Event()
    stats = {"bytes": 0, "accepted": 0, "refused": 0, "codes": {}}
    next_off = [0]

    def next_range():
        with lock:
            s = next_off[0]
            if total > 0 and s >= total:
                return None
            e = min(total - 1, s + seg - 1) if total > 0 else (s + seg - 1)
            next_off[0] = e + 1
            return (s, e)

    def worker():
        while not stop.is_set():
            rg = next_range()
            if not rg:
                break
            conn = None
            try:
                conn = (
                    http.client.HTTPSConnection(host, port, timeout=10, context=ctx)
                    if use_tls
                    else http.client.HTTPConnection(host, port, timeout=10)
                )
                hdrs = {"User-Agent": le.UA, "Connection": "close"}
                if ranges:
                    hdrs["Range"] = f"bytes={rg[0]}-{rg[1]}"
                conn.request("GET", path, headers=hdrs)
                resp = conn.getresponse()
                if resp.status in (200, 206):
                    with lock:
                        stats["accepted"] += 1
                    while not stop.is_set():
                        c = resp.read(65536)
                        if not c:
                            break
                        with lock:
                            stats["bytes"] += len(c)
                else:
                    with lock:
                        stats["refused"] += 1
                        stats["codes"][resp.status] = stats["codes"].get(resp.status, 0) + 1
                    if resp.status in (403, 429, 503, 509):
                        break
            except Exception:
                with lock:
                    stats["refused"] += 1
            finally:
                if conn:
                    try:
                        conn.close()
                    except Exception:
                        pass

    t0 = time.time()
    threads = [threading.Thread(target=worker, daemon=True) for _ in range(conns)]
    for t in threads:
        t.start()
    time.sleep(burst_s)
    stop.set()
    for t in threads:
        t.join(timeout=1.5)
    dt = max(0.05, time.time() - t0)
    mbs = stats["bytes"] / (1024 * 1024) / dt
    mbps = stats["bytes"] * 8 / 1e6 / dt
    return {
        "ok": True, "ranges": ranges, "size": total, "conns": conns,
        "mbps": mbps, "mbs": mbs, "accepted": stats["accepted"],
        "refused": stats["refused"], "codes": stats["codes"],
    }


def resolve_via(eng, prov, url):
    if prov == "direct":
        return True, url, "direct"
    if prov == "realdebrid":
        ok, js, err = eng.rd_unrestrict(url)
        return ok, (js or {}).get("download", ""), err
    if prov == "alldebrid":
        ok, js, err = eng.ad_unlock(url)
        return ok, (js or {}).get("link", ""), err
    if prov == "torbox":
        key = eng.secrets.get("torbox_key") or ""
        if not key or not eng.settings.get("torbox_licensed"):
            return False, "", "TorBox not licensed/connected"
        raw, ctype = le.parse_multipart_form([("link", url)])
        st, _, js, _, _, err = le.http_json("POST", le.TB_API + "/webdl/createwebdownload",
                                            headers={"Authorization": f"Bearer {key}"},
                                            raw_body=raw, ctype=ctype, timeout=25)
        if st not in (200, 201) or not isinstance(js, dict) or not js.get("success"):
            return False, "", (js or {}).get("detail") or err or f"TorBox HTTP {st}"
        tid = (js.get("data") or {}).get("webdownload_id") or (js.get("data") or {}).get("id")
        if not tid:
            return False, "", "TorBox returned no webdownload_id"
        for _ in range(30):
            st2, _, js2, _, _, _ = le.http_json("GET", f"{le.TB_API}/webdl/mylist?id={tid}&bypass_cache=true",
                                                headers={"Authorization": f"Bearer {key}"})
            row = (js2 or {}).get("data")
            if isinstance(row, list):
                row = row[0] if row else None
            if isinstance(row, dict) and (row.get("download_present") or row.get("download_finished")):
                files = row.get("files") or []
                fid = files[0]["id"] if files else 0
                ok_dl, dl_url, derr = eng.tb_requestdl("web", tid, fid)
                return ok_dl, dl_url, derr
            time.sleep(2.0)
        return False, "", "TorBox timed out waiting for web download"
    return False, "", "unknown provider"


def main():
    ap = argparse.ArgumentParser(description="Benchmark real links across Direct, TorBox, Real-Debrid, and AllDebrid")
    ap.add_argument("urls", nargs="+", help="One or more HTTP/HTTPS links to test")
    ap.add_argument("--conns", default="4,8,16,24,32,48", help="Comma-separated connection counts")
    ap.add_argument("--burst", type=float, default=4.0, help="Seconds per connection-count burst")
    ap.add_argument("--providers", default="direct,realdebrid,alldebrid,torbox", help="Comma-separated providers")
    args = ap.parse_args()

    conns_list = [max(1, min(64, int(x.strip()))) for x in args.conns.split(",") if x.strip()]
    provs = [x.strip().lower() for x in args.providers.split(",") if x.strip()]
    settings = {}
    eng = le.LiveEngine(lambda m: print(f"  [log] {m}"), settings, lambda: [])
    # Wait briefly for async key revalidation
    time.sleep(2.0)

    print("=== Connected Live Accounts ===")
    print(f"  TorBox:      {'LICENSED (' + settings.get('torbox_plan', '') + ')' if settings.get('torbox_licensed') else 'off/free'}")
    print(f"  Real-Debrid: {'LICENSED (' + settings.get('realdebrid_user', '') + ')' if settings.get('realdebrid_licensed') else 'off/free'}")
    print(f"  AllDebrid:   {'LICENSED (' + settings.get('alldebrid_user', '') + ')' if settings.get('alldebrid_licensed') else 'off/free'}")

    for url in args.urls:
        print(f"\n=== Target: {le.safe_url(url)} ===")
        for prov in provs:
            if prov != "direct" and not settings.get(f"{prov}_licensed"):
                print(f"  [{prov}] skipped (not connected/licensed)")
                continue
            t0 = time.time()
            ok, dl_url, err = resolve_via(eng, prov, url)
            if not ok:
                print(f"  [{prov}] resolve FAILED ({time.time()-t0:.1f}s): {err}")
                continue
            print(f"  [{prov}] resolved in {time.time()-t0:.1f}s -> host={le.host_of(dl_url)}")
            best = None
            for c in conns_list:
                res = burst_test(dl_url, c, args.burst)
                if not res["ok"]:
                    print(f"    conns={c:2d}: ERROR {res['err']}")
                    break
                codes_str = f" codes={res['codes']}" if res["codes"] else ""
                print(f"    conns={res['conns']:2d}: {res['mbps']:6.1f} Mbps ({res['mbs']:5.1f} MB/s) | ok={res['accepted']} ref={res['refused']}{codes_str}")
                if not best or res["mbps"] > best["mbps"]:
                    best = res
                if res["refused"] >= 2 and any(k in (403, 429, 503, 509) for k in res["codes"]):
                    print(f"    --> hit ceiling at {c} connections")
                    break
                if not res["ranges"]:
                    break
            if best:
                print(f"    BEST [{prov}]: {best['mbps']:.1f} Mbps ({best['mbs']:.1f} MB/s) @ {best['conns']} conns")


if __name__ == "__main__":
    main()
