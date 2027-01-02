#!/usr/bin/env python3
"""Real-network Live Sandbox engine for tools/mock_server.py --live.

Connects directly to:
  - TorBox (https://api.torbox.app/v1/api)
  - Real-Debrid (https://api.real-debrid.com/oauth/v2 & /rest/1.0)
  - AllDebrid (https://api.alldebrid.com/v4 & /v4.1)
  - Direct HTTP/HTTPS URLs (HEAD / Range / .pkg precheck / multi-connection sink)

Credentials are stored locally in .ps5dm_local_secrets.json (git-ignored).
Downloads run in memory-sink mode (zero SSD wear / disk bloat) so real
speeds, Range support, TLS handshakes, and connection ceilings can be measured.
"""
import http.client
import json
import os
import re
import ssl
import struct
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SECRETS_PATH = ROOT / ".ps5dm_local_secrets.json"

TB_API = "https://api.torbox.app/v1/api"
RD_OAUTH = "https://api.real-debrid.com/oauth/v2"
RD_API = "https://api.real-debrid.com/rest/1.0"
RD_PUBLIC_CID = "X245A4XAIBGVM"
AD_API = "https://api.alldebrid.com/v4"
AD_API41 = "https://api.alldebrid.com/v4.1"
AD_AGENT = "ProsperoDrop"

UA = "ProsperoDrop/2.2.9 (PS5 Live Sandbox)"
ARC_EXT_RX = re.compile(r"\.(rar|7z|zip|tar|tgz|txz|tzst|zst|gz|xz|iso|cab|lha|lzh|cpio|001|r\d\d)$", re.I)
PKG_EXT_RX = re.compile(r"\.(pkg|fpkg)$", re.I)
TID_RX = re.compile(r"\b((?:PPSA|CUSA)\d{5})\b", re.I)
VER_RX = re.compile(r"(?:^|[\s._\-])v?(\d{2}\.\d{3}\.\d{3}|\d{2}\.\d{2})(?:[\s._\-]|$)", re.I)
REG_MAP = {"UP": "USA", "EP": "EUR", "JP": "JPN", "HP": "ASIA", "KP": "KOR"}

DEFAULT_AUTO_MAX = {
    "realdebrid": 24,
    "alldebrid": 32,
    "torbox": 24,
    "direct": 32,
}
DEFAULT_AUTO_START = {
    "realdebrid": 12,
    "alldebrid": 12,
    "torbox": 12,
    "direct": 8,
}


def safe_url(url):
    """Return scheme://host/path with query string stripped so tokens are never logged."""
    try:
        p = urllib.parse.urlparse(url or "")
        return f"{p.hostname or '?'}{p.path or '/'}"
    except Exception:
        return "?"


def host_of(url):
    try:
        h = (urllib.parse.urlparse(url or "").hostname or "").lower()
        return h[4:] if h.startswith("www.") else h
    except Exception:
        return ""


def filename_from_headers(headers, url):
    cd = headers.get("Content-Disposition") or headers.get("content-disposition") or ""
    m = re.search(r"filename\*\s*=\s*UTF-8''([^;]+)", cd, re.I)
    if m:
        return urllib.parse.unquote(m.group(1)).strip(' "\'')
    m = re.search(r'filename\s*=\s*"([^"]+)"', cd, re.I)
    if m:
        return m.group(1).strip()
    m = re.search(r"filename\s*=\s*([^;\r\n]+)", cd, re.I)
    if m:
        return m.group(1).strip(' "\'')
    path = urllib.parse.unquote(urllib.parse.urlparse(url or "").path or "")
    leaf = path.rsplit("/", 1)[-1].strip()
    return leaf or "download.bin"


def parse_content_range_total(val):
    if not val:
        return -1
    m = re.search(r"/(\d+|\*)", val)
    if not m or m.group(1) == "*":
        return -1
    return int(m.group(1))


def http_req(method, url, headers=None, data=None, timeout=20, allow_redirects=True):
    """Return (status, resp_headers_dict, body_bytes, final_url, err_str)."""
    hdrs = {"User-Agent": UA}
    if headers:
        hdrs.update(headers)
    req = urllib.request.Request(url, data=data, headers=hdrs, method=method)

    class _NoRedir(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, r, fp, code, msg, h, newurl):
            return None

    opener = urllib.request.build_opener() if allow_redirects else urllib.request.build_opener(_NoRedir)
    try:
        with opener.open(req, timeout=timeout) as resp:
            return resp.status, dict(resp.headers.items()), resp.read(), resp.geturl(), ""
    except urllib.error.HTTPError as e:
        try:
            body = e.read()
        except Exception:
            body = b""
        return e.code, dict(e.headers.items()) if e.headers else {}, body, e.geturl() or url, str(e.reason or "")
    except Exception as e:
        return 0, {}, b"", url, str(e)


def http_json(method, url, headers=None, json_body=None, form_body=None, raw_body=None, ctype=None, timeout=20):
    hdrs = dict(headers or {})
    data = None
    if json_body is not None:
        data = json.dumps(json_body).encode("utf-8")
        hdrs["Content-Type"] = "application/json"
    elif form_body is not None:
        data = urllib.parse.urlencode(form_body).encode("utf-8")
        hdrs["Content-Type"] = "application/x-www-form-urlencoded"
    elif raw_body is not None:
        data = raw_body
        if ctype:
            hdrs["Content-Type"] = ctype
    st, rh, body, final_u, err = http_req(method, url, headers=hdrs, data=data, timeout=timeout)
    parsed = None
    if body:
        try:
            parsed = json.loads(body.decode("utf-8", "replace"))
        except Exception:
            parsed = None
    return st, rh, parsed, body, final_u, err


def parse_multipart_form(fields):
    boundary = "----ps5dm-live-form-7f3a91"
    chunks = []
    for k, v in fields:
        chunks.append(f"--{boundary}\r\n".encode("ascii"))
        chunks.append(f'Content-Disposition: form-data; name="{k}"\r\n\r\n'.encode("utf-8"))
        chunks.append(str(v).encode("utf-8"))
        chunks.append(b"\r\n")
    chunks.append(f"--{boundary}--\r\n".encode("ascii"))
    return b"".join(chunks), f"multipart/form-data; boundary={boundary}"


def parse_pkg_header(head_bytes, name=""):
    """Best-effort PlayStation PKG / archive header inspection matching src/pkg.c hints."""
    info = {
        "file_kind": "other",
        "pkg_valid": False,
        "title_id": "",
        "content_id": "",
        "region": "",
        "version": "",
        "pkg_type": "",
        "min_fw": "",
        "marriage_digest": "",
    }
    if len(head_bytes) >= 4:
        magic = head_bytes[:4]
        if magic == b"\x7fCNT":
            info["file_kind"] = "pkg"
            info["pkg_valid"] = True
            if len(head_bytes) >= 0x70:
                cid = head_bytes[0x40:0x64].split(b"\x00", 1)[0].decode("ascii", "ignore").strip()
                if cid:
                    info["content_id"] = cid
                    if len(cid) >= 2 and cid[:2] in REG_MAP:
                        info["region"] = REG_MAP[cid[:2]]
                    mt = TID_RX.search(cid)
                    if mt:
                        info["title_id"] = mt.group(1).upper()
                try:
                    # PKG content type hint at 0x74 (common PlayStation PKG layout)
                    ctype = struct.unpack(">I", head_bytes[0x74:0x78])[0]
                    if ctype == 0x1A:
                        info["pkg_type"] = "game"
                    elif ctype == 0x1B:
                        info["pkg_type"] = "dlc"
                except Exception:
                    pass
        elif magic in (b"\x7fFIH", b"\x7fLIH"):
            info["file_kind"] = "pkg"
            info["pkg_valid"] = True
        elif magic[:3] == b"Rar" or magic[:4] == b"PK\x03\x04" or magic[:6] == b"7z\xbc\xaf\x27\x1c" or magic[:2] == b"\x1f\x8b":
            info["file_kind"] = "archive"
        elif head_bytes[:200].lstrip().lower().startswith((b"<!doctype html", b"<html")):
            info["file_kind"] = "webpage"

    low_name = (name or "").lower()
    if info["file_kind"] == "other":
        if PKG_EXT_RX.search(low_name):
            info["file_kind"] = "pkg"
        elif ARC_EXT_RX.search(low_name):
            info["file_kind"] = "archive"

    if not info["title_id"]:
        mt = TID_RX.search(name or "")
        if mt:
            info["title_id"] = mt.group(1).upper()
    if not info["region"]:
        if re.search(r"\b(USA|US)\b", name or "", re.I):
            info["region"] = "USA"
        elif re.search(r"\b(EUR|EU)\b", name or "", re.I):
            info["region"] = "EUR"
        elif re.search(r"\b(JPN|JP)\b", name or "", re.I):
            info["region"] = "JPN"
    if not info["version"]:
        mv = VER_RX.search(name or "")
        if mv:
            info["version"] = mv.group(1)
    if not info["pkg_type"] and info["file_kind"] == "pkg":
        if re.search(r"\b(update|patch)\b", low_name):
            info["pkg_type"] = "update"
        elif re.search(r"\bdlc\b", low_name):
            info["pkg_type"] = "dlc"
        else:
            info["pkg_type"] = "base"
    return info


class _AuthState:
    def __init__(self):
        self.state = "idle"  # idle | waiting | done | failed
        self.code = ""
        self.url = ""
        self.friendly = ""
        self.until = 0.0
        self.ended = 0.0
        self.error = ""
        self.token = 0

    def to_json(self):
        now = time.time()
        if self.state == "idle":
            return None
        if self.state in ("done", "failed") and now - self.ended > 15.0:
            return None
        return {
            "state": self.state,
            "code": self.code,
            "url": self.url,
            "friendly": self.friendly,
            "left": max(0, int(self.until - now)) if self.state == "waiting" else 0,
            "error": self.error,
        }


class _LiveSinkTask:
    """Real multi-connection HTTPS Range sink task (writes 0 bytes to disk)."""

    def __init__(self, tid, url, dir_path, name, conns, provider, orig_url, log_fn, is_stream=False):
        self.id = tid
        self.url = url
        self.final_url = url
        self.orig_url = orig_url or url
        self.dir = dir_path or "/data"
        self.name = name or ""
        self.provider = provider or "direct"
        self.host = host_of(url)
        self.is_stream = is_stream
        self.log = log_fn
        self.asked_conns = int(conns) if conns else 0
        self.auto_mode = self.asked_conns <= 0
        is_r2 = self.provider == "direct" and any(x in self.host for x in ("r2.cloudflarestorage.com", "r2.dev", "backblazeb2.com", "amazonaws.com"))
        self.conns = (
            (16 if is_r2 else DEFAULT_AUTO_START.get(self.provider, 8))
            if self.auto_mode
            else max(1, min(64, self.asked_conns))
        )
        self.auto_cap = 48 if is_r2 else DEFAULT_AUTO_MAX.get(self.provider, 16)
        self.auto_switched = False
        self.auto_from = 0
        self.auto_reason = ""
        self.state = "queued"  # queued | probing | running | streaming | paused | done | failed | cancelled
        self.size = -1
        self.done = 0
        self.speed = 0.0
        self.avg = 0.0
        self.eta = -1
        self.active = 0
        self.accepted = 0
        self.refused = 0
        self.ranges = True
        self.insecure = False
        self.cert_error = False
        self.page_error = False
        self.error = ""
        self.started_at = time.time()
        self.playable_ms = 0
        self.bottleneck = "balanced"
        self.last_refusal = 0

        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._pause = threading.Event()
        self._next_off = 0
        self._seg_size = 8 * 1024 * 1024
        self._refusal_times = []
        self._thread = None

    def start(self):
        self._stop.clear()
        self._pause.clear()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def pause(self):
        self._pause.set()
        with self._lock:
            if self.state in ("running", "streaming", "queued", "probing"):
                self.state = "paused"
                self.speed = 0.0
                self.active = 0
        self.log(f"live {self.id}: paused ({self.host})")

    def resume(self):
        self._pause.clear()
        with self._lock:
            if self.state == "paused":
                self.state = "streaming" if self.is_stream else "running"
        self.log(f"live {self.id}: resumed ({self.host})")

    def cancel(self):
        self._stop.set()
        self._pause.clear()
        with self._lock:
            self.state = "cancelled"
            self.speed = 0.0
            self.active = 0
        self.log(f"live {self.id}: cancelled ({self.host})")

    def set_conns(self, n):
        with self._lock:
            if n <= 0:
                self.auto_mode = True
                self.conns = DEFAULT_AUTO_START.get(self.provider, 8)
            else:
                self.auto_mode = False
                self.conns = max(1, min(64, int(n)))
        self.log(f"live {self.id}: connections set to {'auto' if self.auto_mode else self.conns} ({self.host})")

    def _probe(self):
        st, rh, body, final_u, err = http_req("GET", self.url, headers={"Range": "bytes=0-1023"}, timeout=15)
        if st == 0:
            return False, f"connection failed: {err}"
        self.final_url = final_u or self.url
        self.host = host_of(self.final_url)
        ctype = (rh.get("Content-Type") or rh.get("content-type") or "").lower()
        if st in (401, 403, 404, 410, 429, 503):
            return False, f"HTTP {st}"
        if "text/html" in ctype or body[:128].lstrip().lower().startswith((b"<!doctype html", b"<html")):
            self.page_error = True
            return False, "the link opens a web page, not a file"
        if st == 206:
            self.ranges = True
            total = parse_content_range_total(rh.get("Content-Range") or rh.get("content-range") or "")
            if total > 0:
                self.size = total
        elif st == 200:
            self.ranges = (rh.get("Accept-Ranges") or rh.get("accept-ranges") or "").lower() == "bytes"
            cl = rh.get("Content-Length") or rh.get("content-length")
            if cl and cl.isdigit():
                self.size = int(cl)
            if not self.ranges:
                self.conns = 1
        if not self.name:
            self.name = filename_from_headers(rh, self.final_url)
        if self.size > 0:
            self._seg_size = 4 * 1024 * 1024 if self.size < 256 * 1024 * 1024 else 16 * 1024 * 1024
        return True, ""

    def _next_segment(self):
        with self._lock:
            if self.size > 0 and self._next_off >= self.size:
                return None
            if not self.ranges:
                if self._next_off > 0:
                    return None
                self._next_off = self.size if self.size > 0 else 1
                return (0, self.size - 1 if self.size > 0 else -1)
            s = self._next_off
            e = min(self.size - 1, s + self._seg_size - 1) if self.size > 0 else (s + self._seg_size - 1)
            self._next_off = e + 1
            return (s, e)

    def _record_refusal(self, code):
        now = time.time()
        with self._lock:
            self.refused += 1
            self.last_refusal = code
            self._refusal_times = [t for t in self._refusal_times if now - t < 6.0] + [now]
            if len(self._refusal_times) >= 2 and self.conns > 2:
                prev = self.conns
                new_c = max(2, int(self.conns * 0.6))
                self.conns = new_c
                if not self.auto_mode:
                    self.auto_switched = True
                    self.auto_from = self.asked_conns or prev
                    self.auto_reason = f"HTTP {code}"
                    self.auto_mode = True
                self.auto_cap = min(self.auto_cap, new_c)
                self._refusal_times.clear()
                self.log(f"live {self.id}: rate-limit HTTP {code} on {self.host}, lowered conns {prev} -> {new_c}")

    def _worker(self, widx):
        parsed = urllib.parse.urlparse(self.final_url)
        use_tls = parsed.scheme == "https"
        port = parsed.port or (443 if use_tls else 80)
        host = parsed.hostname
        path = (parsed.path or "/") + (f"?{parsed.query}" if parsed.query else "")
        ctx = ssl.create_default_context() if use_tls else None

        while not self._stop.is_set():
            while self._pause.is_set() and not self._stop.is_set():
                time.sleep(0.15)
            if self._stop.is_set():
                break
            if widx >= self.conns:
                time.sleep(0.2)
                continue
            seg = self._next_segment()
            if seg is None:
                break
            s, e = seg
            conn = None
            try:
                with self._lock:
                    self.active += 1
                conn = (
                    http.client.HTTPSConnection(host, port, timeout=15, context=ctx)
                    if use_tls
                    else http.client.HTTPConnection(host, port, timeout=15)
                )
                hdrs = {"User-Agent": UA, "Connection": "close"}
                if self.ranges and e >= s:
                    hdrs["Range"] = f"bytes={s}-{e}"
                conn.request("GET", path, headers=hdrs)
                resp = conn.getresponse()
                st = resp.status
                if st in (301, 302, 303, 307, 308):
                    loc = resp.getheader("Location")
                    if loc:
                        self.final_url = urllib.parse.urljoin(self.final_url, loc)
                        parsed = urllib.parse.urlparse(self.final_url)
                        use_tls = parsed.scheme == "https"
                        port = parsed.port or (443 if use_tls else 80)
                        host = parsed.hostname
                        path = (parsed.path or "/") + (f"?{parsed.query}" if parsed.query else "")
                        ctx = ssl.create_default_context() if use_tls else None
                    with self._lock:
                        if self.ranges and s < self._next_off:
                            self._next_off = min(self._next_off, s)
                    continue
                if st in (403, 429, 503, 509):
                    self._record_refusal(st)
                    time.sleep(0.8)
                    continue
                if st not in (200, 206):
                    with self._lock:
                        self.refused += 1
                    continue
                with self._lock:
                    self.accepted += 1
                while not self._stop.is_set() and not self._pause.is_set():
                    chunk = resp.read(65536)
                    if not chunk:
                        break
                    with self._lock:
                        self.done += len(chunk)
                        if self.is_stream and self.playable_ms == 0 and self.done >= 4 * 1024 * 1024:
                            self.playable_ms = int((time.time() - self.started_at) * 1000)
            except Exception:
                with self._lock:
                    self.refused += 1
                time.sleep(0.3)
            finally:
                with self._lock:
                    self.active = max(0, self.active - 1)
                if conn:
                    try:
                        conn.close()
                    except Exception:
                        pass

    def _run(self):
        with self._lock:
            self.state = "probing"
        ok, err = self._probe()
        if not ok:
            with self._lock:
                self.state = "failed"
                self.error = err
            self.log(f"live {self.id}: probe failed ({self.host}): {err}")
            return
        with self._lock:
            self.state = "streaming" if self.is_stream else "running"
            self.started_at = time.time()
        self.log(f"live {self.id}: started {self.provider} sink -> {self.name} ({self.size} B, conns={self.conns}, ranges={self.ranges})")

        workers = [threading.Thread(target=self._worker, args=(i,), daemon=True) for i in range(max(self.conns, self.auto_cap if self.auto_mode else self.conns))]
        for w in workers:
            w.start()

        last_t = time.time()
        last_b = 0
        ok_streak = 0
        while not self._stop.is_set():
            alive = any(w.is_alive() for w in workers)
            now = time.time()
            dt = now - last_t
            if dt >= 0.6:
                with self._lock:
                    if not self._pause.is_set():
                        inst = max(0.0, (self.done - last_b) / dt)
                        self.speed = self.speed * 0.45 + inst * 0.55 if self.speed > 0 else inst
                        tot_dt = max(0.1, now - self.started_at)
                        self.avg = self.done / tot_dt
                        if self.size > 0 and self.speed > 0:
                            self.eta = int(max(0, self.size - self.done) / self.speed)
                        else:
                            self.eta = -1
                        if self.auto_mode and self.conns < self.auto_cap and self.last_refusal == 0 and inst > 2 * 1024 * 1024:
                            ok_streak += 1
                            if ok_streak >= 6:
                                self.conns = min(self.auto_cap, self.conns + 4)
                                ok_streak = 0
                                self.log(f"live {self.id}: auto-scaled conns -> {self.conns} ({self.host})")
                    last_t = now
                    last_b = self.done
            if not alive:
                break
            time.sleep(0.25)

        for w in workers:
            w.join(timeout=1.0)
        with self._lock:
            if self.state not in ("cancelled", "failed"):
                if self.size > 0 and self.done < self.size and not self._stop.is_set():
                    self.state = "failed"
                    self.error = f"incomplete transfer ({self.done}/{self.size})"
                else:
                    self.state = "done"
                self.speed = 0.0
                self.active = 0
        self.log(f"live {self.id}: finished state={self.state} bytes={self.done} avg={self.avg/1048576:.1f} MB/s accepted={self.accepted} refused={self.refused}")

    def dl_json(self):
        with self._lock:
            return {
                "id": self.id,
                "name": self.name,
                "host": self.host,
                "dir": self.dir,
                "provider": self.provider,
                "state": self.state,
                "size": self.size,
                "done": self.done,
                "speed": int(self.speed),
                "avg": int(self.avg),
                "eta": self.eta,
                "conns": self.conns,
                "auto_switched": self.auto_switched,
                "auto_from": self.auto_from,
                "auto_reason": self.auto_reason,
                "active": self.active,
                "accepted": self.accepted,
                "refused": self.refused,
                "ranges": self.ranges,
                "insecure": self.insecure,
                "cert_error": self.cert_error,
                "page_error": self.page_error,
                "error": self.error,
            }

    def stream_json(self):
        with self._lock:
            return {
                "id": self.id,
                "state": self.state,
                "name": self.name,
                "dir": self.dir,
                "size": self.size,
                "net_bytes": self.done,
                "sent_bytes": self.done,
                "inst_bytes": self.done,
                "speed": int(self.speed),
                "write_speed": int(self.speed),
                "avg": int(self.avg),
                "eta": self.eta,
                "conns": self.conns,
                "active_workers": self.active,
                "target_workers": self.conns,
                "auto_conns": self.auto_mode,
                "auto_cap": self.auto_cap,
                "auto_switched": self.auto_switched,
                "auto_from": self.auto_from,
                "auto_reason": self.auto_reason,
                "refused_429": self.refused,
                "source_kind": self.provider,
                "source_host": self.host,
                "source_origin": host_of(self.orig_url),
                "playable_ms": self.playable_ms,
                "bottleneck": self.bottleneck,
                "buffer_used": 0,
                "buffer_cap": 256 * 1024 * 1024,
                "error": self.error,
            }


class LiveEngine:
    def __init__(self, log_fn, settings_ref, installed_games_fn):
        self.log = log_fn
        self.settings = settings_ref
        self.installed_games_fn = installed_games_fn
        self.lock = threading.Lock()
        self.secrets = {
            "torbox_key": "",
            "rd_token": "",
            "rd_refresh_token": "",
            "rd_client_id": "",
            "rd_client_secret": "",
            "ad_key": "",
            "pm_key": "",
            "torbox_default": False,
            "realdebrid_default": False,
            "alldebrid_default": False,
            "premiumize_default": False,
        }
        self.tb_auth = _AuthState()
        self.rd_auth = _AuthState()
        self.ad_auth = _AuthState()
        self.tb_jobs = []
        self.rd_jobs = []
        self.ad_jobs = []
        self.tasks = {}
        self.stream_task = None
        self.next_id = 1
        self._hosters_cache = None
        self._hosters_ts = 0.0
        self._tb_speedtest = {"running": False, "done": False, "applied": "", "results": []}
        self._load_secrets()
        threading.Thread(target=self._revalidate_all, daemon=True).start()

    # ------------------------------------------------------------ secrets
    def _load_secrets(self):
        if not SECRETS_PATH.is_file():
            return
        try:
            data = json.loads(SECRETS_PATH.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                self.secrets.update({k: data[k] for k in self.secrets if k in data})
            self.log("live: loaded saved credentials from .ps5dm_local_secrets.json")
        except Exception as e:
            self.log(f"live: failed to read secrets: {e}")

    def _save_secrets(self):
        try:
            SECRETS_PATH.write_text(json.dumps(self.secrets, indent=2), encoding="utf-8")
        except Exception as e:
            self.log(f"live: failed to save secrets: {e}")

    def _revalidate_all(self):
        if self.secrets.get("torbox_key"):
            ok, info, err = self.tb_verify_key(self.secrets["torbox_key"])
            if ok:
                self._apply_tb_info(info, True)
            else:
                self.log(f"live: saved TorBox key failed revalidation: {err}")
        if self.secrets.get("rd_token"):
            ok, info, err = self.rd_verify_token(self.secrets["rd_token"])
            if ok:
                self._apply_rd_info(info, True)
            else:
                self.log(f"live: saved Real-Debrid token failed revalidation: {err}")
        if self.secrets.get("ad_key"):
            ok, info, err = self.ad_verify_key(self.secrets["ad_key"])
            if ok:
                self._apply_ad_info(info, True)
            else:
                self.log(f"live: saved AllDebrid key failed revalidation: {err}")

    def _alloc_id(self):
        with self.lock:
            i = self.next_id
            self.next_id += 1
            return i

    # ------------------------------------------------------------ TorBox
    def _apply_tb_info(self, info, on):
        self.settings["torbox"] = bool(on)
        self.settings["torbox_licensed"] = bool(info.get("licensed")) if on else False
        self.settings["torbox_plan"] = info.get("plan", "") if on else ""
        self.settings["torbox_days"] = int(info.get("days", 0)) if on else 0
        self.settings["torbox_default"] = bool(self.secrets.get("torbox_default")) if on else False

    def tb_verify_key(self, key):
        st, _, js, _, _, err = http_json("GET", TB_API + "/user/me", headers={"Authorization": f"Bearer {key}"})
        if st == 0:
            return False, {}, err or "TorBox did not answer"
        if st in (401, 403):
            return False, {}, "TorBox did not accept this key"
        if not isinstance(js, dict) or not js.get("success"):
            return False, {}, (js or {}).get("detail") or (js or {}).get("error") or f"TorBox HTTP {st}"
        d = js.get("data") or {}
        plan = int(d.get("plan") or 0)
        sub = bool(d.get("is_subscribed"))
        licensed = bool(sub or plan > 0)
        plan_name = {1: "Essential", 2: "Pro", 3: "Standard"}.get(plan, "Premium" if licensed else "Free")
        days = 0
        exp = d.get("plan_expires_at") or ""
        if exp:
            try:
                import datetime
                dt = datetime.datetime.fromisoformat(exp.replace("Z", "+00:00"))
                days = max(0, int((dt - datetime.datetime.now(datetime.timezone.utc)).total_seconds() // 86400))
            except Exception:
                days = 0
        self.log(f"torbox: plan={plan} ({plan_name}) licensed={int(licensed)} days={days}")
        return True, {"licensed": licensed, "plan": plan_name, "days": days}, ""

    def tb_set_key(self, key):
        key = (key or "").strip()
        if not key:
            self.secrets["torbox_key"] = ""
            self.secrets["torbox_default"] = False
            self._save_secrets()
            self._apply_tb_info({}, False)
            self._hosters_ts = 0
            return True, ""
        ok, info, err = self.tb_verify_key(key)
        if not ok:
            return False, err
        self.secrets["torbox_key"] = key
        self._save_secrets()
        self._apply_tb_info(info, True)
        self._hosters_ts = 0
        return True, ""

    def tb_auth_start(self):
        st, _, js, _, _, err = http_json("GET", TB_API + "/user/auth/device/start?app=ProsperoDrop%20PS5")
        if st != 200 or not isinstance(js, dict) or not js.get("success"):
            return False, (js or {}).get("detail") or err or f"TorBox HTTP {st}"
        d = js.get("data") or {}
        dev_code = d.get("device_code") or ""
        code = d.get("code") or ""
        if not dev_code or not code:
            return False, "TorBox did not give a device code"
        interval = max(3, int(d.get("interval") or 5))
        expires = max(60, int(d.get("expires_in") or 600))
        with self.lock:
            self.tb_auth.token += 1
            tok = self.tb_auth.token
            self.tb_auth.state = "waiting"
            self.tb_auth.code = code
            self.tb_auth.url = d.get("verification_url") or "https://torbox.app/settings"
            self.tb_auth.friendly = d.get("friendly_verification_url") or "torbox.app/link"
            self.tb_auth.until = time.time() + expires
            self.tb_auth.error = ""
        self.log("torbox: live device link started")

        def _poll():
            while time.time() < self.tb_auth.until:
                time.sleep(interval)
                with self.lock:
                    if self.tb_auth.token != tok or self.tb_auth.state != "waiting":
                        return
                pst, _, pjs, _, _, perr = http_json("POST", TB_API + "/user/auth/device/token", json_body={"device_code": dev_code})
                if pst == 200 and isinstance(pjs, dict) and pjs.get("success"):
                    akey = (pjs.get("data") or {}).get("access_token") or (pjs.get("data") or {}).get("api_key") or ""
                    if akey:
                        ok, _ = self.tb_set_key(akey)
                        with self.lock:
                            if self.tb_auth.token == tok:
                                self.tb_auth.state = "done" if ok else "failed"
                                self.tb_auth.ended = time.time()
                                self.tb_auth.error = "" if ok else "failed to verify TorBox token"
                        return
                if pst in (400, 404, 410) and isinstance(pjs, dict) and "pending" not in json.dumps(pjs).lower():
                    with self.lock:
                        if self.tb_auth.token == tok:
                            self.tb_auth.state = "failed"
                            self.tb_auth.ended = time.time()
                            self.tb_auth.error = pjs.get("detail") or pjs.get("error") or perr or "code rejected"
                    return
            with self.lock:
                if self.tb_auth.token == tok and self.tb_auth.state == "waiting":
                    self.tb_auth.state = "failed"
                    self.tb_auth.ended = time.time()
                    self.tb_auth.error = "the code expired: start again"

        threading.Thread(target=_poll, daemon=True).start()
        return True, ""

    def tb_auth_cancel(self):
        with self.lock:
            self.tb_auth.token += 1
            self.tb_auth = _AuthState()

    def tb_library(self):
        key = self.secrets.get("torbox_key") or ""
        if not key:
            return False, [], "TorBox is not connected"
        items = []
        for kind, ep in (("torrent", "/torrents/mylist?bypass_cache=true"), ("web", "/webdl/mylist?bypass_cache=true")):
            st, _, js, _, _, _ = http_json("GET", TB_API + ep, headers={"Authorization": f"Bearer {key}"})
            if st == 200 and isinstance(js, dict) and isinstance(js.get("data"), list):
                for it in js["data"][:40]:
                    if it.get("active") is False and not it.get("download_present"):
                        continue
                    items.append({
                        "kind": kind,
                        "id": it.get("id"),
                        "name": it.get("name") or f"TorBox #{it.get('id')}",
                        "size": int(it.get("size") or 0),
                        "ready": bool(it.get("download_present") or it.get("download_finished")),
                    })
        return True, items, ""

    def tb_requestdl(self, kind, item_id, file_id=0):
        key = self.secrets.get("torbox_key") or ""
        if not key:
            return False, "", "TorBox is not connected"
        id_k = "web_id" if kind == "web" else "torrent_id"
        ep = "/webdl/requestdl" if kind == "web" else "/torrents/requestdl"
        q = urllib.parse.urlencode({"token": key, id_k: item_id, "file_id": file_id})
        st, _, js, _, _, err = http_json("GET", f"{TB_API}{ep}?{q}")
        if st == 200 and isinstance(js, dict) and js.get("success") and js.get("data"):
            return True, str(js["data"]), ""
        return False, "", (js or {}).get("detail") or err or f"TorBox requestdl HTTP {st}"

    def tb_add(self, link, dir_path, conns=0, password="", stream=None):
        key = self.secrets.get("torbox_key") or ""
        if not key:
            return False, "TorBox is not connected"
        if not self.settings.get("torbox_licensed"):
            return False, "TorBox free plan cannot unlock links (active paid plan required)"
        is_mag = link.lower().startswith("magnet:")
        jid = self._alloc_id()
        job = {
            "id": jid, "name": host_of(link) if not is_mag else "Magnet (TorBox)",
            "state": "adding", "progress": 0.0, "size": 0, "speed": 0,
            "web": not is_mag, "seeds": 0, "peers": 0, "host": host_of(link),
            "finalizing": False, "managed": False, "need_password": False,
            "can_direct": False, "can_switch_rd": bool(self.settings.get("realdebrid_licensed")),
            "tb_state": "creating", "error": "", "files": [],
            "_dir": dir_path, "_conns": conns, "_stream": stream, "_orig": link,
        }
        with self.lock:
            self.tb_jobs.insert(0, job)

        def _work():
            fields = [("magnet" if is_mag else "link", link)]
            if password and not is_mag:
                fields.append(("password", password))
            raw, ctype = parse_multipart_form(fields)
            ep = "/torrents/createtorrent" if is_mag else "/webdl/createwebdownload"
            st, _, js, _, _, err = http_json("POST", TB_API + ep, headers={"Authorization": f"Bearer {key}"}, raw_body=raw, ctype=ctype, timeout=30)
            if st not in (200, 201) or not isinstance(js, dict) or not js.get("success"):
                msg = (js or {}).get("detail") or (js or {}).get("error") or err or f"TorBox HTTP {st}"
                job["state"] = "failed"
                job["error"] = str(msg)
                job["can_direct"] = not is_mag
                self.log(f"torbox {jid}: create failed: {msg}")
                return
            d = js.get("data") or {}
            tid = d.get("webdownload_id") or d.get("torrent_id") or d.get("id")
            if not tid:
                job["state"] = "failed"
                job["error"] = "TorBox did not return a job ID"
                return
            job["_tb_id"] = tid
            job["state"] = "waiting"
            list_ep = "/webdl/mylist" if not is_mag else "/torrents/mylist"
            for _ in range(180):
                st2, _, js2, _, _, _ = http_json("GET", f"{TB_API}{list_ep}?id={tid}&bypass_cache=true", headers={"Authorization": f"Bearer {key}"})
                row = js2.get("data") if isinstance(js2, dict) else None
                if isinstance(row, list):
                    row = row[0] if row else None
                if isinstance(row, dict):
                    job["name"] = row.get("name") or job["name"]
                    job["size"] = int(row.get("size") or 0)
                    job["progress"] = float(row.get("progress") or 0.0)
                    job["speed"] = int(row.get("download_speed") or 0)
                    job["seeds"] = int(row.get("seeds") or 0)
                    job["peers"] = int(row.get("peers") or 0)
                    job["tb_state"] = str(row.get("download_state") or "")
                    if row.get("download_present") or row.get("download_finished"):
                        files = row.get("files") or []
                        if not is_mag and len(files) <= 1:
                            fid = files[0]["id"] if files else 0
                            ok_dl, dl_url, derr = self.tb_requestdl("web", tid, fid)
                            if ok_dl:
                                job["finalizing"] = True
                                self._handoff(dl_url, dir_path, job["name"], job["size"], conns, "torbox", link, stream)
                                with self.lock:
                                    self.tb_jobs[:] = [x for x in self.tb_jobs if x["id"] != jid]
                                return
                            job["state"] = "failed"
                            job["error"] = derr
                            return
                        job["state"] = "choose"
                        job["speed"] = 0
                        job["files"] = [{"id": f.get("id", idx), "size": int(f.get("size") or 0), "name": f.get("short_name") or f.get("name") or f"file-{idx}"} for idx, f in enumerate(files)]
                        return
                    if "error" in job["tb_state"].lower() or "fail" in job["tb_state"].lower():
                        job["state"] = "failed"
                        job["error"] = f"TorBox state: {job['tb_state']}"
                        job["can_direct"] = not is_mag
                        return
                time.sleep(3.5)
            job["state"] = "failed"
            job["error"] = "TorBox timed out waiting for file"

        threading.Thread(target=_work, daemon=True).start()
        return True, ""

    # ------------------------------------------------------------ Real-Debrid
    def _apply_rd_info(self, info, on):
        self.settings["realdebrid"] = bool(on)
        self.settings["realdebrid_licensed"] = bool(info.get("licensed")) if on else False
        self.settings["realdebrid_days"] = int(info.get("days", 0)) if on else 0
        self.settings["realdebrid_user"] = info.get("user", "") if on else ""
        self.settings["realdebrid_default"] = bool(self.secrets.get("realdebrid_default")) if on else False

    def _rd_refresh(self):
        cid = self.secrets.get("rd_client_id") or ""
        csec = self.secrets.get("rd_client_secret") or ""
        rtok = self.secrets.get("rd_refresh_token") or ""
        if not (cid and csec and rtok):
            return False
        st, _, js, _, _, _ = http_json("POST", RD_OAUTH + "/token", form_body={
            "client_id": cid, "client_secret": csec, "code": rtok,
            "grant_type": "http://oauth.net/grant_type/device/1.0",
        })
        if st == 200 and isinstance(js, dict) and js.get("access_token"):
            self.secrets["rd_token"] = js["access_token"]
            if js.get("refresh_token"):
                self.secrets["rd_refresh_token"] = js["refresh_token"]
            self._save_secrets()
            return True
        return False

    def rd_verify_token(self, token, allow_refresh=True):
        st, _, js, _, _, err = http_json("GET", RD_API + "/user", headers={"Authorization": f"Bearer {token}"})
        if st == 401 and allow_refresh and self._rd_refresh():
            return self.rd_verify_token(self.secrets["rd_token"], allow_refresh=False)
        if st == 0:
            return False, {}, err or "Real-Debrid did not answer"
        if st in (401, 403):
            return False, {}, "Real-Debrid: invalid or expired token"
        if st != 200 or not isinstance(js, dict):
            return False, {}, f"Real-Debrid HTTP {st}"
        prem = int(js.get("premium") or 0)
        utype = str(js.get("type") or "")
        licensed = (utype.lower() == "premium" and prem > 0)
        days = max(0, prem // 86400)
        user = str(js.get("username") or "")
        self.log(f"realdebrid: user={user} type={utype} licensed={int(licensed)} days={days}")
        return True, {"licensed": licensed, "days": days, "user": user}, ""

    def rd_set_key(self, token):
        token = (token or "").strip()
        if not token:
            for k in ("rd_token", "rd_refresh_token", "rd_client_id", "rd_client_secret"):
                self.secrets[k] = ""
            self.secrets["realdebrid_default"] = False
            self._save_secrets()
            self._apply_rd_info({}, False)
            self._hosters_ts = 0
            return True, ""
        ok, info, err = self.rd_verify_token(token, allow_refresh=False)
        if not ok:
            return False, err
        self.secrets["rd_token"] = token
        self.secrets["rd_refresh_token"] = ""
        self.secrets["rd_client_id"] = ""
        self.secrets["rd_client_secret"] = ""
        self._save_secrets()
        self._apply_rd_info(info, True)
        self._hosters_ts = 0
        return True, ""

    def rd_auth_start(self):
        st, _, js, _, _, err = http_json("GET", f"{RD_OAUTH}/device/code?client_id={RD_PUBLIC_CID}&new_credentials=yes")
        if st != 200 or not isinstance(js, dict) or not js.get("device_code"):
            return False, (js or {}).get("error") or err or f"Real-Debrid HTTP {st}"
        dev_code = js["device_code"]
        user_code = js.get("user_code") or ""
        interval = max(5, int(js.get("interval") or 5))
        expires = max(60, int(js.get("expires_in") or 600))
        with self.lock:
            self.rd_auth.token += 1
            tok = self.rd_auth.token
            self.rd_auth.state = "waiting"
            self.rd_auth.code = user_code
            self.rd_auth.url = js.get("direct_verification_url") or js.get("verification_url") or "https://real-debrid.com/device"
            self.rd_auth.friendly = js.get("verification_url") or "https://real-debrid.com/device"
            self.rd_auth.until = time.time() + expires
            self.rd_auth.error = ""
        self.log("realdebrid: live device link started")

        def _poll():
            enc_code = urllib.parse.quote(dev_code, safe="")
            while time.time() < self.rd_auth.until:
                time.sleep(interval)
                with self.lock:
                    if self.rd_auth.token != tok or self.rd_auth.state != "waiting":
                        return
                cst, _, cjs, _, _, _ = http_json("GET", f"{RD_OAUTH}/device/credentials?client_id={RD_PUBLIC_CID}&code={enc_code}")
                if cst == 200 and isinstance(cjs, dict) and cjs.get("client_id") and cjs.get("client_secret"):
                    tst, _, tjs, _, _, terr = http_json("POST", RD_OAUTH + "/token", form_body={
                        "client_id": cjs["client_id"],
                        "client_secret": cjs["client_secret"],
                        "code": dev_code,
                        "grant_type": "http://oauth.net/grant_type/device/1.0",
                    })
                    if tst == 200 and isinstance(tjs, dict) and tjs.get("access_token"):
                        ok, info, verr = self.rd_verify_token(tjs["access_token"], allow_refresh=False)
                        if ok:
                            self.secrets["rd_token"] = tjs["access_token"]
                            self.secrets["rd_refresh_token"] = tjs.get("refresh_token") or ""
                            self.secrets["rd_client_id"] = cjs["client_id"]
                            self.secrets["rd_client_secret"] = cjs["client_secret"]
                            self._save_secrets()
                            self._apply_rd_info(info, True)
                            self._hosters_ts = 0
                        with self.lock:
                            if self.rd_auth.token == tok:
                                self.rd_auth.state = "done" if ok else "failed"
                                self.rd_auth.ended = time.time()
                                self.rd_auth.error = "" if ok else verr
                        return
                    with self.lock:
                        if self.rd_auth.token == tok:
                            self.rd_auth.state = "failed"
                            self.rd_auth.ended = time.time()
                            self.rd_auth.error = (tjs or {}).get("error") or terr or f"RD token HTTP {tst}"
                    return
            with self.lock:
                if self.rd_auth.token == tok and self.rd_auth.state == "waiting":
                    self.rd_auth.state = "failed"
                    self.rd_auth.ended = time.time()
                    self.rd_auth.error = "the code expired: start again"

        threading.Thread(target=_poll, daemon=True).start()
        return True, ""

    def rd_auth_cancel(self):
        with self.lock:
            self.rd_auth.token += 1
            self.rd_auth = _AuthState()

    def rd_unrestrict(self, link, password=""):
        tok = self.secrets.get("rd_token") or ""
        if not tok:
            return False, None, "Real-Debrid is not connected"
        if not self.settings.get("realdebrid_licensed"):
            return False, None, "Real-Debrid free/expired plan cannot unlock links"
        form = {"link": link}
        if password:
            form["password"] = password
        st, _, js, _, _, err = http_json("POST", RD_API + "/unrestrict/link", headers={"Authorization": f"Bearer {tok}"}, form_body=form)
        if st == 401 and self._rd_refresh():
            tok = self.secrets["rd_token"]
            st, _, js, _, _, err = http_json("POST", RD_API + "/unrestrict/link", headers={"Authorization": f"Bearer {tok}"}, form_body=form)
        if st == 200 and isinstance(js, dict) and js.get("download"):
            return True, js, ""
        msg = (js or {}).get("error") or err or f"Real-Debrid HTTP {st}"
        return False, None, str(msg)

    def rd_library(self):
        tok = self.secrets.get("rd_token") or ""
        if not tok:
            return False, [], "Real-Debrid is not connected"
        items = []
        st, _, js, _, _, _ = http_json("GET", RD_API + "/torrents?limit=30", headers={"Authorization": f"Bearer {tok}"})
        if st == 200 and isinstance(js, list):
            for it in js:
                items.append({
                    "kind": "torrent", "id": it.get("id"),
                    "name": it.get("filename") or f"RD #{it.get('id')}",
                    "size": int(it.get("bytes") or 0),
                    "ready": it.get("status") == "downloaded",
                })
        return True, items, ""

    def rd_add(self, link, dir_path, conns=0, password="", stream=None):
        tok = self.secrets.get("rd_token") or ""
        if not tok:
            return False, "Real-Debrid is not connected"
        if not self.settings.get("realdebrid_licensed"):
            return False, "Real-Debrid free/expired plan cannot unlock links"
        is_mag = link.lower().startswith("magnet:")
        if not is_mag:
            ok, js, err = self.rd_unrestrict(link, password)
            if not ok:
                return False, err
            self._handoff(js["download"], dir_path, js.get("filename") or "", int(js.get("filesize") or 0), conns, "realdebrid", link, stream)
            return True, ""
        jid = self._alloc_id()
        job = {
            "id": jid, "name": "Magnet (Real-Debrid)", "state": "adding", "progress": 0.0,
            "size": 0, "speed": 0, "web": False, "seeds": 0, "host": "",
            "finalizing": False, "managed": False, "need_password": False,
            "can_direct": False, "can_switch_tb": False, "rd_state": "adding",
            "error": "", "files": [], "_dir": dir_path, "_conns": conns, "_stream": stream,
        }
        with self.lock:
            self.rd_jobs.insert(0, job)

        def _work():
            st, _, js, _, _, err = http_json("POST", RD_API + "/torrents/addMagnet", headers={"Authorization": f"Bearer {tok}"}, form_body={"magnet": link})
            if st not in (200, 201) or not isinstance(js, dict) or not js.get("id"):
                job["state"] = "failed"
                job["error"] = (js or {}).get("error") or err or f"RD HTTP {st}"
                return
            rid = js["id"]
            job["_rd_id"] = rid
            http_json("POST", f"{RD_API}/torrents/selectFiles/{rid}", headers={"Authorization": f"Bearer {tok}"}, form_body={"files": "all"})
            job["state"] = "waiting"
            for _ in range(180):
                st2, _, info, _, _, _ = http_json("GET", f"{RD_API}/torrents/info/{rid}", headers={"Authorization": f"Bearer {tok}"})
                if st2 == 200 and isinstance(info, dict):
                    job["name"] = info.get("filename") or job["name"]
                    job["size"] = int(info.get("bytes") or 0)
                    job["progress"] = float(info.get("progress") or 0.0) / 100.0
                    job["speed"] = int(info.get("speed") or 0)
                    job["seeds"] = int(info.get("seeders") or 0)
                    job["rd_state"] = str(info.get("status") or "")
                    if info.get("status") == "downloaded" and info.get("links"):
                        links = info["links"]
                        files = info.get("files") or []
                        if len(links) == 1:
                            uok, ujs, uerr = self.rd_unrestrict(links[0])
                            if uok:
                                self._handoff(ujs["download"], dir_path, ujs.get("filename") or job["name"], int(ujs.get("filesize") or job["size"]), conns, "realdebrid", links[0], stream)
                                with self.lock:
                                    self.rd_jobs[:] = [x for x in self.rd_jobs if x["id"] != jid]
                                return
                            job["state"] = "failed"
                            job["error"] = uerr
                            return
                        job["state"] = "choose"
                        job["_rd_links"] = links
                        job["files"] = [{"id": idx, "size": int(files[idx].get("bytes") or 0) if idx < len(files) else 0, "name": (files[idx].get("path") or f"file-{idx}").lstrip("/") if idx < len(files) else f"file-{idx}"} for idx in range(len(links))]
                        return
                    if info.get("status") in ("error", "magnet_error", "virus", "dead"):
                        job["state"] = "failed"
                        job["error"] = f"Real-Debrid status: {info.get('status')}"
                        return
                time.sleep(3.5)
            job["state"] = "failed"
            job["error"] = "Real-Debrid timed out"

        threading.Thread(target=_work, daemon=True).start()
        return True, ""

    # ------------------------------------------------------------ AllDebrid
    def _apply_ad_info(self, info, on):
        self.settings["alldebrid"] = bool(on)
        self.settings["alldebrid_licensed"] = bool(info.get("licensed")) if on else False
        self.settings["alldebrid_days"] = int(info.get("days", 0)) if on else 0
        self.settings["alldebrid_user"] = info.get("user", "") if on else ""
        self.settings["alldebrid_default"] = bool(self.secrets.get("alldebrid_default")) if on else False

    def ad_verify_key(self, key):
        st, _, js, _, _, err = http_json("GET", f"{AD_API}/user?agent={AD_AGENT}", headers={"Authorization": f"Bearer {key}"})
        if st == 0:
            return False, {}, err or "AllDebrid did not answer"
        if not isinstance(js, dict) or js.get("status") != "success":
            emsg = ((js or {}).get("error") or {}).get("message") or err or f"AllDebrid HTTP {st}"
            return False, {}, emsg
        u = ((js.get("data") or {}).get("user")) or {}
        prem = bool(u.get("isPremium"))
        until = int(u.get("premiumUntil") or 0)
        days = max(0, (until - int(time.time())) // 86400) if until > time.time() else 0
        user = str(u.get("username") or "")
        self.log(f"alldebrid: user={user} licensed={int(prem)} days={days}")
        return True, {"licensed": prem, "days": days, "user": user}, ""

    def ad_set_key(self, key):
        key = (key or "").strip()
        if not key:
            self.secrets["ad_key"] = ""
            self.secrets["alldebrid_default"] = False
            self._save_secrets()
            self._apply_ad_info({}, False)
            self._hosters_ts = 0
            return True, ""
        ok, info, err = self.ad_verify_key(key)
        if not ok:
            return False, err
        self.secrets["ad_key"] = key
        self._save_secrets()
        self._apply_ad_info(info, True)
        self._hosters_ts = 0
        return True, ""

    def ad_auth_start(self):
        st, _, js, _, _, err = http_json("GET", f"{AD_API}/pin/get?agent={AD_AGENT}")
        if st != 200 or not isinstance(js, dict) or js.get("status") != "success":
            emsg = ((js or {}).get("error") or {}).get("message") or err or f"AllDebrid HTTP {st}"
            return False, emsg
        d = js.get("data") or {}
        pin = d.get("pin") or ""
        check = d.get("check") or ""
        if not pin or not check:
            return False, "AllDebrid returned an empty PIN"
        exp = max(60, int(d.get("expires_in") or 600))
        with self.lock:
            self.ad_auth.token += 1
            tok = self.ad_auth.token
            self.ad_auth.state = "waiting"
            self.ad_auth.code = pin
            self.ad_auth.url = d.get("user_url") or "https://alldebrid.com/pin/"
            self.ad_auth.friendly = d.get("base_url") or "https://alldebrid.com/pin/"
            self.ad_auth.until = time.time() + exp
            self.ad_auth.error = ""
        self.log("alldebrid: live PIN auth started")

        def _poll():
            ec = urllib.parse.quote(check, safe="")
            ep = urllib.parse.quote(pin, safe="")
            while time.time() < self.ad_auth.until:
                time.sleep(3.0)
                with self.lock:
                    if self.ad_auth.token != tok or self.ad_auth.state != "waiting":
                        return
                pst, _, pjs, _, _, _ = http_json("GET", f"{AD_API}/pin/check?agent={AD_AGENT}&check={ec}&pin={ep}")
                if pst == 200 and isinstance(pjs, dict) and pjs.get("status") == "success":
                    pd = pjs.get("data") or {}
                    if pd.get("activated") and pd.get("apikey"):
                        ok, verr = self.ad_set_key(pd["apikey"])
                        with self.lock:
                            if self.ad_auth.token == tok:
                                self.ad_auth.state = "done" if ok else "failed"
                                self.ad_auth.ended = time.time()
                                self.ad_auth.error = "" if ok else verr
                        return
            with self.lock:
                if self.ad_auth.token == tok and self.ad_auth.state == "waiting":
                    self.ad_auth.state = "failed"
                    self.ad_auth.ended = time.time()
                    self.ad_auth.error = "PIN expired"

        threading.Thread(target=_poll, daemon=True).start()
        return True, ""

    def ad_auth_cancel(self):
        with self.lock:
            self.ad_auth.token += 1
            self.ad_auth = _AuthState()

    def ad_unlock(self, link, password=""):
        key = self.secrets.get("ad_key") or ""
        if not key:
            return False, None, "AllDebrid is not connected"
        if not self.settings.get("alldebrid_licensed"):
            return False, None, "AllDebrid free/expired plan cannot unlock links"
        form = {"link": link}
        if password:
            form["password"] = password
        st, _, js, _, _, err = http_json("POST", f"{AD_API}/link/unlock?agent={AD_AGENT}", headers={"Authorization": f"Bearer {key}"}, form_body=form)
        if st == 200 and isinstance(js, dict) and js.get("status") == "success":
            d = js.get("data") or {}
            if d.get("link"):
                return True, d, ""
        emsg = ((js or {}).get("error") or {}).get("message") or err or f"AllDebrid HTTP {st}"
        return False, None, str(emsg)

    def ad_library(self):
        key = self.secrets.get("ad_key") or ""
        if not key:
            return False, [], "AllDebrid is not connected"
        items = []
        st, _, js, _, _, _ = http_json("GET", f"{AD_API41}/magnet/status?agent={AD_AGENT}&status=ready", headers={"Authorization": f"Bearer {key}"})
        if st == 200 and isinstance(js, dict) and js.get("status") == "success":
            mags = (js.get("data") or {}).get("magnets") or []
            if isinstance(mags, dict):
                mags = [mags]
            for m in mags[:30]:
                items.append({
                    "kind": "torrent", "id": str(m.get("id")),
                    "name": m.get("filename") or f"AD #{m.get('id')}",
                    "size": int(m.get("size") or 0),
                    "ready": True,
                })
        return True, items, ""

    def ad_add(self, link, dir_path, conns=0, password="", stream=None):
        key = self.secrets.get("ad_key") or ""
        if not key:
            return False, "AllDebrid is not connected"
        if not self.settings.get("alldebrid_licensed"):
            return False, "AllDebrid free/expired plan cannot unlock links"
        is_mag = link.lower().startswith("magnet:")
        if not is_mag:
            ok, d, err = self.ad_unlock(link, password)
            if not ok:
                return False, err
            self._handoff(d["link"], dir_path, d.get("filename") or "", int(d.get("filesize") or 0), conns, "alldebrid", link, stream)
            return True, ""
        jid = self._alloc_id()
        job = {
            "id": jid, "name": "Magnet (AllDebrid)", "state": "adding", "progress": 0.0,
            "size": 0, "speed": 0, "web": False, "seeds": 0, "host": "",
            "finalizing": False, "managed": False, "need_password": False,
            "ad_state": "adding", "error": "", "files": [], "_dir": dir_path, "_conns": conns, "_stream": stream,
        }
        with self.lock:
            self.ad_jobs.insert(0, job)

        def _work():
            st, _, js, _, _, err = http_json("POST", f"{AD_API}/magnet/upload?agent={AD_AGENT}", headers={"Authorization": f"Bearer {key}"}, form_body={"magnets[]": link})
            mags = ((js or {}).get("data") or {}).get("magnets") or []
            if st != 200 or not mags or mags[0].get("error"):
                emsg = ((mags[0].get("error") or {}).get("message") if mags else None) or ((js or {}).get("error") or {}).get("message") or err or f"AD HTTP {st}"
                job["state"] = "failed"
                job["error"] = str(emsg)
                return
            mid = mags[0]["id"]
            job["state"] = "waiting"
            for _ in range(180):
                st2, _, js2, _, _, _ = http_json("GET", f"{AD_API41}/magnet/status?agent={AD_AGENT}&id={mid}", headers={"Authorization": f"Bearer {key}"})
                m = ((js2 or {}).get("data") or {}).get("magnets") or {}
                if isinstance(m, list):
                    m = m[0] if m else {}
                if isinstance(m, dict) and m.get("id"):
                    job["name"] = m.get("filename") or job["name"]
                    job["size"] = int(m.get("size") or 0)
                    sz = max(1, job["size"])
                    job["progress"] = min(1.0, float(m.get("downloaded") or 0) / sz)
                    job["speed"] = int(m.get("downloadSpeed") or 0)
                    job["seeds"] = int(m.get("seeders") or 0)
                    job["ad_state"] = str(m.get("status") or "")
                    if m.get("statusCode") == 4:
                        fst, _, fjs, _, _, _ = http_json("POST", f"{AD_API}/magnet/files?agent={AD_AGENT}", headers={"Authorization": f"Bearer {key}"}, form_body={"id[]": mid})
                        job["state"] = "choose"
                        job["files"] = []
                        if fst == 200 and isinstance(fjs, dict):
                            m_list = ((fjs.get("data") or {}).get("magnets")) or []
                            if m_list and isinstance(m_list[0], dict):
                                raw_files = m_list[0].get("files") or []
                                flat = []

                                def _walk(nodes):
                                    for nd in nodes:
                                        if not isinstance(nd, dict):
                                            continue
                                        if nd.get("e"):
                                            _walk(nd["e"])
                                        elif nd.get("l"):
                                            flat.append({"id": len(flat), "size": int(nd.get("s") or 0), "name": nd.get("n") or f"file-{len(flat)}", "_link": nd["l"]})

                                _walk(raw_files)
                                job["_ad_files"] = flat
                                job["files"] = [{"id": x["id"], "size": x["size"], "name": x["name"]} for x in flat]
                        return
                    if int(m.get("statusCode") or 0) >= 5:
                        job["state"] = "failed"
                        job["error"] = f"AllDebrid status: {job['ad_state']}"
                        return
                time.sleep(3.5)
            job["state"] = "failed"
            job["error"] = "AllDebrid timed out"

        threading.Thread(target=_work, daemon=True).start()
        return True, ""

    # ------------------------------------------------------------ hosters
    def hosters(self):
        now = time.time()
        with self.lock:
            if self._hosters_cache and now - self._hosters_ts < 300:
                return self._hosters_cache
        out = {
            "torbox": {"live": False, "up": [], "down": []},
            "realdebrid": {"live": False, "up": [], "down": []},
            "alldebrid": {"live": False, "up": [], "down": []},
            "premiumize": {"live": False, "up": [], "down": []},
        }
        # TorBox
        st, _, js, _, _, _ = http_json("GET", TB_API + "/webdl/hosters", timeout=10)
        if st == 200 and isinstance(js, dict) and isinstance(js.get("data"), list):
            up, dn = [], []
            for h in js["data"]:
                for dom in (h.get("domains") or []):
                    d = str(dom).lower().lstrip(".")
                    if h.get("status", True):
                        up.append(d)
                    else:
                        dn.append(d)
            out["torbox"] = {"live": True, "up": sorted(set(up)), "down": sorted(set(dn))}
        # Real-Debrid
        rd_tok = self.secrets.get("rd_token") or ""
        if rd_tok:
            st, _, js, _, _, _ = http_json("GET", RD_API + "/hosts/status", headers={"Authorization": f"Bearer {rd_tok}"}, timeout=10)
            if st == 200 and isinstance(js, dict):
                up = [k.lower() for k, v in js.items() if isinstance(v, dict) and v.get("status") == "up"]
                dn = [k.lower() for k, v in js.items() if isinstance(v, dict) and v.get("status") != "up"]
                out["realdebrid"] = {"live": True, "up": sorted(up), "down": sorted(dn)}
        if not out["realdebrid"]["live"]:
            st, _, js, _, _, _ = http_json("GET", RD_API + "/hosts/domains", timeout=10)
            if st == 200 and isinstance(js, list):
                out["realdebrid"] = {"live": True, "up": sorted(str(x).lower() for x in js), "down": []}
        # AllDebrid
        ad_key = self.secrets.get("ad_key") or ""
        ad_hdr = {"Authorization": f"Bearer {ad_key}"} if ad_key else None
        st, _, js, _, _, _ = http_json("GET", f"{AD_API}/user/hosts?agent={AD_AGENT}" if ad_key else f"{AD_API}/hosts?agent={AD_AGENT}", headers=ad_hdr, timeout=10)
        if st == 200 and isinstance(js, dict) and js.get("status") == "success":
            hosts = ((js.get("data") or {}).get("hosts")) or {}
            up, dn = [], []
            for h in hosts.values():
                if not isinstance(h, dict):
                    continue
                doms = [str(h.get("domain") or "").lower()] + [str(x).lower() for x in (h.get("domains") or [])]
                doms = [d for d in doms if d]
                if h.get("status", True):
                    up.extend(doms)
                else:
                    dn.extend(doms)
            out["alldebrid"] = {"live": True, "up": sorted(set(up)), "down": sorted(set(dn))}

        with self.lock:
            self._hosters_cache = out
            self._hosters_ts = now
        self.log(f"live: hosters refreshed (tb={len(out['torbox']['up'])}, rd={len(out['realdebrid']['up'])}, ad={len(out['alldebrid']['up'])})")
        return out

    # ------------------------------------------------------------ handoff & downloads
    def _handoff(self, url, dir_path, name, size, conns, provider, orig_url, stream=None):
        want_stream = bool(stream is True and PKG_EXT_RX.search((name or urllib.parse.urlparse(url).path or "").split("?")[0]))
        if want_stream:
            self.start_stream(url, dir_path, name, size, conns, provider, orig_url)
        else:
            self.start_download(url, dir_path, name, conns, provider, orig_url)

    def start_download(self, url, dir_path, name="", conns=0, provider="direct", orig_url=""):
        tid = self._alloc_id()
        task = _LiveSinkTask(tid, url, dir_path, name, conns, provider, orig_url, self.log, is_stream=False)
        with self.lock:
            self.tasks[tid] = task
        task.start()
        return tid

    def start_stream(self, url, dir_path, name="", size=0, conns=0, provider="direct", orig_url=""):
        with self.lock:
            if self.stream_task and self.stream_task.state in ("queued", "probing", "streaming", "paused"):
                self.stream_task.cancel()
            tid = self._alloc_id()
            task = _LiveSinkTask(tid, url, dir_path, name, conns, provider, orig_url, self.log, is_stream=True)
            if size > 0:
                task.size = int(size)
            self.stream_task = task
        task.start()
        return tid

    def downloads_json(self):
        with self.lock:
            return [t.dl_json() for t in self.tasks.values()]

    def stream_json(self):
        with self.lock:
            return self.stream_task.stream_json() if self.stream_task else None

    def dl_action(self, did, action):
        with self.lock:
            t = self.tasks.get(int(did))
        if not t:
            return False
        if action == "pause":
            t.pause()
        elif action == "resume":
            t.resume()
        elif action == "retry":
            self.start_download(t.orig_url, t.dir, t.name, t.asked_conns, t.provider, t.orig_url)
            with self.lock:
                self.tasks.pop(int(did), None)
        elif action == "delete":
            t.cancel()
            with self.lock:
                self.tasks.pop(int(did), None)
        return True

    def stream_action(self, action, body=None):
        with self.lock:
            t = self.stream_task
        if action == "clear":
            if t:
                t.cancel()
            with self.lock:
                self.stream_task = None
            return True, ""
        if not t:
            return False, "no active stream"
        if action == "pause":
            t.pause()
        elif action == "resume":
            t.resume()
        elif action == "cancel":
            t.cancel()
        elif action == "conns":
            t.set_conns(int((body or {}).get("connections") or 0))
        elif action == "retry":
            self.start_stream(t.orig_url, t.dir, t.name, t.size, t.asked_conns, t.provider, t.orig_url)
        return True, ""

    # ------------------------------------------------------------ real /api/precheck
    def precheck(self, body):
        items = body.get("items") or []
        base_tid = str(body.get("base_title_id") or "").upper()
        base_reg = str(body.get("base_region") or "").upper()
        installed = {g["title_id"]: g for g in (self.installed_games_fn() or [])}
        out = []
        for idx, it in enumerate(items):
            url = str(it.get("url") or "").strip()
            pw = str(it.get("password") or "").strip()
            row = {
                "index": idx, "url": url, "role": it.get("role") or "base",
                "probed": False, "file_kind": "other", "name": "", "size": -1,
                "pkg_valid": False, "title_id": "", "content_id": "", "region": "",
                "version": "", "pkg_type": "", "min_fw": "", "fw_checked": False, "fw_ok": True,
                "console_fw": "14.42", "already_installed": False,
                "title_match": False, "title_mismatch": False, "region_mismatch": False,
                "marriage": "", "marriage_mismatch": False, "compat": "ok", "error": "",
            }
            if url.lower().startswith(("http://", "https://")):
                probe_url = url
                st, rh, head, final_u, err = http_req("GET", probe_url, headers={"Range": "bytes=0-262143"}, timeout=12)
                if st in (200, 206):
                    row["probed"] = True
                    row["name"] = filename_from_headers(rh, final_u)
                    if st == 206:
                        row["size"] = parse_content_range_total(rh.get("Content-Range") or rh.get("content-range") or "")
                    else:
                        cl = rh.get("Content-Length") or rh.get("content-length")
                        row["size"] = int(cl) if cl and cl.isdigit() else len(head)
                    meta = parse_pkg_header(head, row["name"])
                    row.update(meta)
                    if row["title_id"] and row["title_id"] in installed and row["pkg_type"] == "base":
                        row["already_installed"] = True
                    if base_tid and row["title_id"]:
                        row["title_match"] = (row["title_id"] == base_tid)
                        row["title_mismatch"] = (row["title_id"] != base_tid)
                    if base_reg and row["region"] and row["region"] != base_reg:
                        row["region_mismatch"] = True
                    if row["title_mismatch"] or row["region_mismatch"] or row["file_kind"] == "webpage":
                        row["compat"] = "bad"
                else:
                    row["error"] = err or f"HTTP {st}"
            out.append(row)
        return {
            "ok": True, "console_fw": "14.42",
            "base_title_id": base_tid, "base_region": base_reg,
            "items": out,
        }

    # ------------------------------------------------------------ public state & actions
    def public_jobs(self, prov):
        src = {"torbox": self.tb_jobs, "realdebrid": self.rd_jobs, "alldebrid": self.ad_jobs}.get(prov, [])
        with self.lock:
            return [{k: v for k, v in j.items() if not k.startswith("_")} for j in src]

    def set_default(self, prov, on):
        k = f"{prov}_default"
        self.secrets[k] = bool(on)
        self.settings[k] = bool(on)
        self._save_secrets()

    def remove_job(self, prov, jid):
        src = {"torbox": self.tb_jobs, "realdebrid": self.rd_jobs, "alldebrid": self.ad_jobs}.get(prov)
        if src is None:
            return False
        with self.lock:
            src[:] = [j for j in src if j["id"] != int(jid)]
        return True

    def pick_job(self, prov, jid, file_ids, dir_path):
        src = {"torbox": self.tb_jobs, "realdebrid": self.rd_jobs, "alldebrid": self.ad_jobs}.get(prov)
        if src is None:
            return False, "unknown provider"
        with self.lock:
            job = next((j for j in src if j["id"] == int(jid)), None)
        if not job:
            return False, "no such job"
        fset = set(file_ids or [])
        conns = int(job.get("_conns") or 0)
        stream = job.get("_stream")
        started = 0
        if prov == "torbox":
            tb_id = job.get("_tb_id")
            kind = "web" if job.get("web") else "torrent"
            for f in job.get("files") or []:
                if not fset or f["id"] in fset:
                    ok_dl, dl_url, err = self.tb_requestdl(kind, tb_id, f["id"])
                    if ok_dl:
                        self._handoff(dl_url, dir_path or job.get("_dir") or "/data", f["name"], f["size"], conns, "torbox", job.get("_orig") or dl_url, stream if len(fset) == 1 else False)
                        started += 1
                    else:
                        return False, err
        elif prov == "realdebrid":
            links = job.get("_rd_links") or []
            for f in job.get("files") or []:
                if (not fset or f["id"] in fset) and f["id"] < len(links):
                    uok, ujs, uerr = self.rd_unrestrict(links[f["id"]])
                    if uok:
                        self._handoff(ujs["download"], dir_path or job.get("_dir") or "/data", ujs.get("filename") or f["name"], int(ujs.get("filesize") or f["size"]), conns, "realdebrid", links[f["id"]], stream if len(fset) == 1 else False)
                        started += 1
                    else:
                        return False, uerr
        elif prov == "alldebrid":
            afiles = job.get("_ad_files") or []
            for f in afiles:
                if not fset or f["id"] in fset:
                    uok, d, uerr = self.ad_unlock(f["_link"])
                    if uok:
                        self._handoff(d["link"], dir_path or job.get("_dir") or "/data", d.get("filename") or f["name"], int(d.get("filesize") or f["size"]), conns, "alldebrid", f["_link"], stream if len(fset) == 1 else False)
                        started += 1
                    else:
                        return False, uerr
        if started > 0:
            self.remove_job(prov, jid)
            return True, ""
        return False, "no files selected"

    def library_download(self, prov, kind, item_id, dir_path, conns=0):
        if prov == "torbox":
            ok_dl, dl_url, err = self.tb_requestdl(kind or "torrent", item_id, 0)
            if not ok_dl:
                return False, err
            self.start_download(dl_url, dir_path or "/data", "", conns, "torbox", dl_url)
            return True, ""
        if prov == "realdebrid":
            tok = self.secrets.get("rd_token") or ""
            st, _, info, _, _, err = http_json("GET", f"{RD_API}/torrents/info/{item_id}", headers={"Authorization": f"Bearer {tok}"})
            if st != 200 or not isinstance(info, dict) or not info.get("links"):
                return False, err or "Real-Debrid item has no ready links"
            for lnk in info["links"]:
                uok, ujs, uerr = self.rd_unrestrict(lnk)
                if not uok:
                    return False, uerr
                self.start_download(ujs["download"], dir_path or "/data", ujs.get("filename") or "", conns, "realdebrid", lnk)
            return True, ""
        if prov == "alldebrid":
            key = self.secrets.get("ad_key") or ""
            st, _, js, _, _, err = http_json("POST", f"{AD_API}/magnet/files?agent={AD_AGENT}", headers={"Authorization": f"Bearer {key}"}, form_body={"id[]": item_id})
            m_list = ((js or {}).get("data") or {}).get("magnets") or []
            if st != 200 or not m_list:
                return False, err or "AllDebrid item has no ready links"
            links = []

            def _walk(nodes):
                for nd in nodes:
                    if not isinstance(nd, dict):
                        continue
                    if nd.get("e"):
                        _walk(nd["e"])
                    elif nd.get("l"):
                        links.append((nd.get("n") or "", nd["l"]))

            _walk(m_list[0].get("files") or [])
            if not links:
                return False, "AllDebrid item has no downloadable files"
            for nm, lnk in links:
                uok, d, uerr = self.ad_unlock(lnk)
                if not uok:
                    return False, uerr
                self.start_download(d["link"], dir_path or "/data", d.get("filename") or nm, conns, "alldebrid", lnk)
            return True, ""
        return False, "unsupported provider"

    def library_delete(self, prov, kind, item_id):
        if prov == "torbox":
            key = self.secrets.get("torbox_key") or ""
            ep = "/webdl/controlwebdownload" if kind == "web" else "/torrents/controltorrent"
            idk = "webdl_id" if kind == "web" else "torrent_id"
            st, _, _, _, _, err = http_json("POST", TB_API + ep, headers={"Authorization": f"Bearer {key}"}, json_body={idk: int(item_id), "operation": "delete"})
            return (200 <= st < 300), err or f"HTTP {st}"
        if prov == "realdebrid":
            tok = self.secrets.get("rd_token") or ""
            st, _, _, _, _, err = http_json("DELETE", f"{RD_API}/torrents/delete/{item_id}", headers={"Authorization": f"Bearer {tok}"})
            return (200 <= st < 300), err or f"HTTP {st}"
        if prov == "alldebrid":
            key = self.secrets.get("ad_key") or ""
            st, _, _, _, _, err = http_json("GET", f"{AD_API}/magnet/delete?agent={AD_AGENT}&id={item_id}", headers={"Authorization": f"Bearer {key}"})
            return (200 <= st < 300), err or f"HTTP {st}"
        return False, "unsupported provider"

    # ------------------------------------------------------------ speedtest helper
    def torbox_speedtest_get(self):
        return dict(self._tb_speedtest)

    def torbox_speedtest_start(self):
        self._tb_speedtest = {"running": True, "done": False, "applied": "", "results": []}

        def _run():
            key = self.secrets.get("torbox_key") or ""
            st, _, js, _, _, _ = http_json("GET", TB_API + "/user/me", headers={"Authorization": f"Bearer {key}"}) if key else (0, {}, None, b"", "", "")
            results = [{"region": "auto", "label": "Auto (TorBox)", "mbps": 0, "ok": st == 200}]
            self._tb_speedtest = {"running": False, "done": True, "applied": "auto", "results": results}

        threading.Thread(target=_run, daemon=True).start()
        return True
