#!/usr/bin/env python3
"""Serve web/index.html with a fake PS5 Download Manager API, to work on the page without a PS5.

Downloads progress by themselves; the file manager works on an in-memory tree.
Usage: python tools/mock_server.py [port]   (default port 8130)
http://localhost:8130 is the page of a phone or PC, http://127.0.0.1:8130 the one on the TV.
"""
import json
import os
import re
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
LIVE_MODE = False
LIVE = None
PAGE = ROOT / "web" / "index.html"
_VER = (ROOT / "src" / "version.h").read_text(encoding="utf-8")
VERSION = re.search(r'#define PSDM_VERSION "([^"]+)"', _VER).group(1)
BUILD = int(re.search(r"#define PSDM_BUILD\s+(\d+)", _VER).group(1))
START = time.time()
LOCK = threading.Lock()
GB = 1024 ** 3

TREE = {
    "/data": {"dir": True},
    "/data/ps5dm": {"dir": True},
    "/data/games": {"dir": True},
    "/data/games/backup-saves.zip": {"dir": False, "size": 12 * GB},
    "/data/homebrew": {"dir": True},
    "/data/homebrew/store.pkg": {"dir": False, "size": 48 * 1024 ** 2},
    "/data/homebrew/store-update.pkg": {"dir": False, "size": 12 * 1024 ** 2},
    "/data/homebrew/Homebrew Store": {"dir": True},
    "/data/homebrew/Homebrew Store/sce_sys": {"dir": True},
    "/data/homebrew/extra-levels.pkg": {"dir": False, "size": 2 * GB},
    "/data/readme.txt": {"dir": False, "size": 2048},
    "/mnt/usb0": {"dir": True},
    "/mnt/usb0/backup": {"dir": True},
    "/mnt/usb0/games": {"dir": True},
    "/mnt/usb0/games/big-game.pkg": {"dir": False, "size": int(60.1 * GB)},
}
DOWNLOADS = [
    {"id": 1, "name": "[SPSX]-Need.for.Speed.Unbound-PPSA01716-USA-v01.000.031-FPKG.pkg", "host": "files.example.org", "dir": "/data/games", "state": "running",
     "size": int(25.69 * GB), "done": int(3.1 * GB), "speed": 0, "avg": 0, "eta": -1, "conns": 8, "auto_switched": False, "auto_from": 0, "auto_reason": "", "active": 4,
     "accepted": 4, "refused": 4, "ranges": True, "insecure": False, "cert_error": False, "error": ""},
    {"id": 2, "name": "OBS-Studio-30.2.3-Windows.zip", "host": "github.com", "dir": "/data", "state": "done",
     "size": 158525553, "done": 158525553, "speed": 0, "avg": 18_400_000, "eta": -1, "conns": 8, "auto_switched": False, "auto_from": 0, "auto_reason": "", "active": 0,
     "accepted": 8, "refused": 0, "ranges": True, "insecure": False, "cert_error": False, "error": ""},
    {"id": 3, "name": "", "host": "example.org", "dir": "/data", "state": "failed", "size": -1, "done": 0, "speed": 0,
     "avg": 0, "eta": -1, "conns": 8, "auto_switched": False, "auto_from": 0, "auto_reason": "", "active": 0, "accepted": 0, "refused": 0, "ranges": False, "insecure": False,
     "cert_error": False, "page_error": True, "error": "the link opens a web page, not a file"},
]
JOB = None


def pkg(path, name, kind, size, title_id="CUSA00000", icon=True, installed=False):
    return {"path": path, "name": name, "title_id": title_id, "content_id": "UP0000-%s_00-0000000000000000" % title_id, "version": "01.00",
            "kind": kind, "size": size, "icon": icon, "installed": installed, "installed_version": "01.000.000" if installed else ""}


FOUND = [pkg("/data/homebrew/store.pkg", "Homebrew Store", "game", 48 * 1024 ** 2),
         pkg("/data/homebrew/store-update.pkg", "Homebrew Store", "update", 12 * 1024 ** 2),
         pkg("/data/homebrew/extra-levels.pkg", "Space Racer", "dlc", 2 * GB, "PPSA09999", icon=False),
         pkg("/mnt/usb0/games/big-game.pkg", "Big Game", "game", int(60.1 * GB), "PPSA01234", icon=False, installed=True)]
# Game folders, as /api/pkg/games tells them
GAMES = {"/data/homebrew": [{"path": "/data/homebrew/Homebrew Store", "name": "Homebrew Store", "title_id": "LAPY20001",
                             "content_id": "", "version": "01.000.000", "kind": "game", "size": 0, "icon": True}]}
ICON = ROOT / "assets" / "launcher" / "icon0.png"
PKG_FREE = 42 * GB  # free on the console, for the installations
INSTALLS = [dict(pkg("/mnt/usb0/backup/old.pkg", "Old Homebrew", "game", 3 * GB), id=1, batch=1, state="failed", time=int(START), got=0, total=0,
                 code=0x80b21104, error="space"),
            dict(pkg("/data/homebrew/store.pkg", "Homebrew Store", "game", 48 * 1024 ** 2), id=2, batch=1, state="done", time=int(START), got=0,
                 total=0, code=0, error="")]
SCANNED = False
PHONE = 0
EXTRACTIONS = [
    {"id": 2, "time": int(START), "state": "done", "code": "", "error": "", "name": "my-homebrew.zip", "out": "/data/homebrew",
     "pkgs": ["/data/homebrew/store.pkg", "/data/homebrew/store-update.pkg"]},
    {"id": 1, "time": int(START) - 90000, "state": "failed", "code": "damaged", "error": "damaged: part2.rar", "name": "backup.part1.rar",
     "out": "/data/games", "pkgs": []},
]
SAVED = [{"id": 2, "url": "https://files.example.org/games/my-homebrew.zip?token=abc", "note": "Homebrew pack for the weekend", "added": int(START) - 86400, "downloaded": 0},
         {"id": 1, "url": "magnet:?xt=urn:btih:0123456789abcdef&dn=Some+Linux+ISO", "note": "", "added": int(START) - 172800, "downloaded": int(START) - 3600}]
SAVED_NEXT = 3
HISTORY = [
    {"id": 5, "state": "installed", "name": "[SPSX]-No.Son.Of.Mine-PPSA17791-EUR-v01.000.002-FPKG.pkg", "path": "", "size": int(1.90 * GB), "elapsed": 40, "time": int(START) - 600},
    {"id": 4, "state": "installed", "name": "Donkey-Kong-Bananza-PPSA99200-MJL-V4 [PSPKG.com].pkg", "path": "", "size": int(9.18 * GB), "elapsed": 128, "time": int(START) - 3600},
    {"id": 3, "state": "installed", "name": "The-Legend-of-Zelda-Ocarina-of-Time-PPSA93339-MJL-V4.5 [PSPKG.com].pkg", "path": "", "size": int(33.3 * GB), "elapsed": 447, "time": int(START) - 7200},
    {"id": 2, "state": "installed", "name": "[SuperPSX]-UP9000-PPSA03671_00-MARVELSWOLVERINE.pkg", "path": "", "size": int(94.8 * GB), "elapsed": 1360, "time": int(START) - 10800},
    {"id": 1, "state": "done", "name": "store.pkg", "path": "/data/homebrew/store.pkg", "size": 48 * 1024 ** 2, "elapsed": 12, "time": int(START) - 14400},
]
MOCK_INSTALLED = [
    {"title_id": "PPSA11386", "name": "007 First Light", "version": "01.018.000", "region": "EUR", "platform": "PS5", "dlc_count": 19, "icon": True},
    {"title_id": "PPSA28183", "name": "Assassin's Creed Black Flag", "version": "01.006.038", "region": "EUR", "platform": "PS5", "dlc_count": 13, "icon": True},
    {"title_id": "PPSA21567", "name": "ASTRO BOT", "version": "01.019.000", "region": "EUR", "platform": "PS5", "dlc_count": 2, "icon": True},
    {"title_id": "PPSA99200", "name": "Donkey Kong Bananza", "version": "04.000.000", "region": "USA", "platform": "PS5", "dlc_count": 0, "icon": True},
    {"title_id": "PPSA01547", "name": "Grand Theft Auto VI", "version": "01.003.001", "region": "EUR", "platform": "PS5", "dlc_count": 4, "icon": True},
    {"title_id": "PPSA03671", "name": "Marvel's Wolverine", "version": "01.001.005", "region": "USA", "platform": "PS5", "dlc_count": 0, "icon": True},
    {"title_id": "PPSA17791", "name": "No Son Of Mine", "version": "01.000.002", "region": "EUR", "platform": "PS5", "dlc_count": 0, "icon": True},
    {"title_id": "PPSA31246", "name": "RESIDENT EVIL requiem", "version": "01.310.000", "region": "EUR", "platform": "PS5", "dlc_count": 2, "icon": True},
    {"title_id": "PPSA93339", "name": "The Legend of Zelda: Ocarina of Time", "version": "04.005.000", "region": "USA", "platform": "PS5", "dlc_count": 0, "icon": True},
    {"title_id": "PPSA01716", "name": "Need for Speed Unbound", "version": "01.000.031", "region": "USA", "platform": "PS5", "dlc_count": 3, "icon": True},
    {"title_id": "PPSA08338", "name": "Ghost of Yotei", "version": "01.002.000", "region": "USA", "platform": "PS5", "dlc_count": 1, "icon": True},
    {"title_id": "CUSA18676", "name": "eFootball PES 2021", "version": "01.07.00", "region": "EUR", "platform": "PS4", "dlc_count": 0, "icon": True},
]
MOCK_COVERS = {
    "PPSA17791": "akira.jpg",
    "PPSA99200": "cartucho.jpg",
    "PPSA93339": "sky.jpg",
    "PPSA03671": "turbo.jpg",
    "PPSA01547": "arcade.jpg",
    "PPSA21567": "sky.jpg",
    "PPSA11386": "prospero.jpg",
    "PPSA28183": "horizonte.jpg",
    "PPSA31246": "akira.jpg",
    "PPSA01716": "neko.jpg",
    "PPSA08338": "akira.jpg",
    "CUSA18676": "turbo.jpg",
}
CATCH = None
SETTINGS = {
    "limit": 0,
    "theme": "prospero",
    "speed_unit": "mbps",
    "show_covers": True,
    "accent": "default",
    "favorites": ["/data/games"],
    "torbox": True, "torbox_default": True, "torbox_licensed": True, "torbox_plan": "Essential", "torbox_days": 24,
    "realdebrid": False, "realdebrid_default": False, "realdebrid_licensed": False, "realdebrid_days": 0, "realdebrid_user": "",
    "alldebrid": False, "alldebrid_default": False, "alldebrid_licensed": False, "alldebrid_days": 0, "alldebrid_user": "",
    "premiumize": False, "premiumize_default": False, "premiumize_licensed": False, "premiumize_days": 0, "premiumize_user": "",
}
# A newer release, as GitHub would answer; POST /api/update walks it through downloading and launching
UPDATE = {"current": VERSION, "latest": "1.3.0", "available": True, "state": "idle", "error": "",
          "loaded": 0, "total": -1}
UPDATE_AT = 0
SUPPORT = True              # the support balloon is due until the page answers it
TORBOX = []  # magnet links waiting for TorBox: adding, waiting (progress grows), then choose
REALDEBRID = []
ALLDEBRID = []
PREMIUMIZE = []
PM_LIB = [
    {"kind": "file", "id": "pm_f1", "name": "Homebrew.Sample.PS5.pkg", "size": 48 * 1024 ** 2, "time": int(START) - 3600},
    {"kind": "folder", "id": "pm_d1", "name": "Linux-ISOs", "size": 2 * GB, "time": int(START) - 86400},
]
MOCK_HOSTERS = {
    "torbox": {"live": True, "up": ["1fichier.com", "gofile.io", "pixeldrain.com", "akirabox.com", "rapidgator.net", "datanodes.to"], "down": []},
    "realdebrid": {"live": True, "up": ["1fichier.com", "rapidgator.net", "mega.nz", "mediafire.com", "turbobit.net"], "down": []},
    "alldebrid": {"live": True, "up": ["1fichier.com", "rapidgator.net", "ddownload.com", "katfile.com", "uptobox.com"], "down": []},
    "premiumize": {"live": True, "up": ["1fichier.com", "rapidgator.net", "mega.nz", "gofile.io", "pixeldrain.com", "mediafire.com", "katfile.com", "ddownload.com"], "down": []},
}
TORRENTS = []
TOR_ENGINE = {"running": True, "accepted": True, "down": 0, "up": 0, "port": 51413, "open": "open", "dht": 142, "up_limit": 2097152, "ratio": 100, "awake": False, "map_port": True, "error": ""}
NEXT_ID = 4
LOG = [f"[12:00:00.000] main | PS5 Download Manager {VERSION} (mock)"]


def add_log(msg):
    ts = time.strftime("%H:%M:%S")
    with LOCK:
        LOG.append(f"[{ts}.000] live | {msg}")
        if len(LOG) > 600:
            del LOG[:-400]


def tick():
    if LIVE_MODE:
        return
    for d in DOWNLOADS:
        if d["state"] == "running":
            d["speed"] = 30 * 1024 * 1024 if d["active"] >= 4 else 9 * 1024 * 1024
            d["done"] = min(d["size"], d["done"] + d["speed"] // 2) if d["size"] > 0 else d["done"]
            d["avg"] = d["speed"] * 0.9
            d["eta"] = int((d["size"] - d["done"]) / d["speed"]) if d["size"] > 0 else -1
            if d["size"] > 0 and d["done"] >= d["size"]:
                d["state"] = "done"
        if d["state"] == "queued" and not any(x["state"] == "running" for x in DOWNLOADS):
            d["state"] = "running"
            d["size"] = d["size"] if d["size"] > 0 else 2 * GB
            d["name"] = d["name"] or "file.bin"
    for i in INSTALLS:
        if i["state"] == "installing":
            i["got"] = min(i["total"], i["got"] + i["total"] // 10)
            if i["got"] == i["total"]:
                i["state"] = "done"
    if not any(i["state"] == "installing" for i in INSTALLS):
        for i in reversed(INSTALLS):
            if i["state"] == "waiting":
                i["state"], i["total"] = "installing", i["size"]
                break
    if CATCH and CATCH["state"] == "opening":
        CATCH.update(state="watching", left=120)
    elif CATCH and CATCH["state"] == "watching":
        CATCH["left"] -= 1
        if CATCH["left"] < 112:
            CATCH.update(state="choose", files=[{"size": 2 * GB, "name": "game.part1.rar", "host": "cdn.example.org"},
                                                {"size": 700 * 1024, "name": "installer.zip", "host": "ads.example.com"}])
    for j in TORBOX:
        if j["state"] == "adding":
            j.update(state="waiting", size=3 * GB)
        elif j["state"] == "waiting":
            j["progress"] = min(1.0, j["progress"] + 0.08)
            j["speed"] = 80 * 1024 * 1024
            if j["progress"] >= 1:
                j.update(state="choose", speed=0, files=[{"id": 0, "size": 2 * GB, "name": "game.part1.rar"},
                                                         {"id": 1, "size": GB, "name": "game.part2.rar"},
                                                         {"id": 2, "size": 1200, "name": "readme.txt"}])
    global JOB
    for t in TORRENTS:
        if t["state"] == "downloading" and t["sub"] != "paused":
            lim = SETTINGS["limit"] or (28 * 1024 * 1024)
            spd = min(lim, 24 * 1024 * 1024)
            t["down"] = spd
            t["up"] = min(TOR_ENGINE["up_limit"] or 2 * 1024 * 1024, 1500000)
            t["done"] = min(t["size"], t["done"] + int(spd * 0.45))
            if t["done"] >= t["size"]:
                t["state"], t["down"], t["finished"] = "finished", 0, int(time.time())
    TOR_ENGINE["down"] = sum(t["down"] for t in TORRENTS if t["state"] == "downloading" and t["sub"] != "paused")
    TOR_ENGINE["up"] = sum(t["up"] for t in TORRENTS if t["state"] in ("downloading", "seeding") and t["sub"] != "paused")
    if JOB and JOB["state"] == "running":
        # An extraction goes slower, as on the console, so its section on the page can be looked at
        step = JOB["total"] // 40 if JOB["op"] == "extract" else JOB["total"] // 6
        JOB["done"] = min(JOB["total"], JOB["done"] + max(1, step))
        if JOB["op"] == "extract":
            JOB["current"] = "Image0/sce_module/libc.prx"
        if JOB["done"] >= JOB["total"]:
            JOB["state"] = "done"
            finish_job(JOB)


def finish_job(job):
    for src in job["paths"]:
        name = src.rsplit("/", 1)[1]
        moved = {k: v for k, v in TREE.items() if k == src or k.startswith(src + "/")}
        if job["op"] in ("copy", "move"):
            for k, v in moved.items():
                TREE[job["to"] + "/" + name + k[len(src):]] = dict(v)
        if job["op"] in ("move", "delete"):
            for k in moved:
                TREE.pop(k, None)


def roots():
    return [{"path": p, "free": 216000000000 if p == "/data" else 900 * GB, "total": 848400000000 if p == "/data" else 1000 * GB}
            for p in ("/data", "/mnt/usb0")]


def listing(path):
    path = path.rstrip("/") or "/"
    if path not in TREE or not TREE[path]["dir"]:
        return None
    entries = []
    for k, v in TREE.items():
        if k != path and k.rsplit("/", 1)[0] == path:
            entries.append({"name": k.rsplit("/", 1)[1], "dir": v["dir"], "size": v.get("size", 0), "mtime": int(START)})
    entries.sort(key=lambda e: (not e["dir"], e["name"].lower()))
    return {"path": path, "root": path in ("/data", "/mnt/usb0"), "entries": entries}


def update_state():
    if UPDATE_AT:
        t = time.time() - UPDATE_AT
        total = 1381768
        UPDATE.update(state="downloading" if t < 4 else "manual", loaded=min(total, int(total * t / 4)), total=total,
                      error="" if t < 4 else "no loader answers on port 9021 (Connection refused)")
    return UPDATE


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, body, ctype="application/json", extra=None):
        data = body if isinstance(body, bytes) else (json.dumps(body) if not isinstance(body, str) else body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        try:
            return json.loads(self.rfile.read(n) or b"{}")
        except ValueError:
            return {}

    def do_GET(self):
        global PHONE
        u = urlparse(self.path)
        q = parse_qs(u.query)
        if LIVE_MODE and LIVE:
            if u.path == "/api/debrid/hosters":
                return self.send(200, LIVE.hosters())
            if u.path == "/api/torbox/library":
                ok, items, err = LIVE.tb_library()
                return self.send(200 if ok else 400, {"ok": ok, "items": items, "error": err})
            if u.path == "/api/realdebrid/library":
                ok, items, err = LIVE.rd_library()
                return self.send(200 if ok else 400, {"ok": ok, "items": items, "error": err})
            if u.path == "/api/alldebrid/library":
                ok, items, err = LIVE.ad_library()
                return self.send(200 if ok else 400, {"ok": ok, "items": items, "error": err})
            if u.path == "/api/torbox/speedtest":
                return self.send(200, LIVE.torbox_speedtest_get())
        with LOCK:
            tick()
            if u.path in ("/", "/index.html"):
                return self.send(200, PAGE.read_bytes(), "text/html; charset=utf-8",
                                 {"Cache-Control": "no-store, no-cache, must-revalidate", "Pragma": "no-cache"})
            if u.path == "/start":
                return self.send(200, (ROOT / "web" / "start.html").read_bytes(), "text/html; charset=utf-8",
                                 {"Cache-Control": "no-store, no-cache, must-revalidate"})
            if u.path.startswith("/art/") and "/" not in u.path[5:] and (ROOT / "web" / "art" / u.path[5:]).is_file():
                return self.send(200, (ROOT / "web" / "art" / u.path[5:]).read_bytes(), "image/jpeg" if u.path.endswith(".jpg") else "image/png")
            if u.path == "/ping":
                return self.send(200, "ps5dm-ok", "text/plain", {"Access-Control-Allow-Origin": "*"})
            if u.path == "/ping.gif":
                return self.send(200, bytes.fromhex("47494638396101000100800000000000ffffff21f90401000000002c00000000010001000002024401003b"), "image/gif")
            if u.path == "/api/state":
                if any(x in (self.headers.get("User-Agent") or "") for x in ("iPhone", "Android", "Mobile")):
                    PHONE = time.time()
                payload = {"version": VERSION, "build": BUILD, "firmware": "14.42", "lang": "pt", "uptime": int(time.time() - START),
                           "roots_loaded": 121, "phone": time.time() - PHONE < 6, "ps5_net": "wired",
                           "address": f"http://localhost:{self.server.server_port}",
                           "downloads": LIVE.downloads_json() if (LIVE_MODE and LIVE) else DOWNLOADS,
                           "settings": SETTINGS, "catch": CATCH,
                           "torbox": LIVE.public_jobs("torbox") if (LIVE_MODE and LIVE) else TORBOX,
                           "realdebrid": LIVE.public_jobs("realdebrid") if (LIVE_MODE and LIVE) else REALDEBRID,
                           "alldebrid": LIVE.public_jobs("alldebrid") if (LIVE_MODE and LIVE) else ALLDEBRID,
                           "premiumize": PREMIUMIZE,
                           "torrents": TORRENTS, "torrent": TOR_ENGINE, "update": update_state(), "support": SUPPORT,
                           "job": JOB and {k: v for k, v in JOB.items() if k != "paths"}}
                if LIVE_MODE and LIVE:
                    payload["live"] = True
                    payload["stream"] = LIVE.stream_json()
                    payload["torbox_auth"] = LIVE.tb_auth.to_json()
                    payload["rd_auth"] = LIVE.rd_auth.to_json()
                    payload["ad_auth"] = LIVE.ad_auth.to_json()
                return self.send(200, payload)
            if u.path == "/api/debrid/hosters":
                return self.send(200, MOCK_HOSTERS)
            if u.path == "/api/torbox/library":
                return self.send(200, {"ok": True, "items": [{"kind": "torrent", "id": 1, "name": "Mock.TB.Homebrew.pkg", "size": 48 * 1024 ** 2, "ready": True}]})
            if u.path == "/api/realdebrid/library":
                return self.send(200, {"ok": True, "items": [{"kind": "torrent", "id": "rd1", "name": "Mock.RD.Homebrew.pkg", "size": 48 * 1024 ** 2, "ready": True}]})
            if u.path == "/api/alldebrid/library":
                return self.send(200, {"ok": True, "items": [{"kind": "magnet", "id": "ad1", "name": "Mock.AD.Homebrew.pkg", "size": 48 * 1024 ** 2, "ready": True}]})
            if u.path == "/api/premiumize/library":
                return self.send(200, {"ok": True, "items": PM_LIB})
            if u.path == "/api/log":
                text = "\n".join(LOG) + "\n"
                return self.send(200, text, "text/plain", {"X-Log-Offset": str(len(text))})
            if u.path == "/api/history":
                return self.send(200, {"history": HISTORY})
            if u.path == "/api/saved":
                return self.send(200, {"saved": SAVED})
            if u.path == "/api/extractions":
                return self.send(200, {"extractions": EXTRACTIONS})
            if u.path == "/api/pkg/installed":
                return self.send(200, {"games": MOCK_INSTALLED})
            if u.path == "/api/pkg/cover":
                tid = (q.get("title_id", [""])[0] or "").upper()
                if tid == "PPSA93339" and ICON.is_file():
                    return self.send(200, ICON.read_bytes(), "image/png")
                art = MOCK_COVERS.get(tid)
                if art and (ROOT / "web" / "art" / art).is_file():
                    return self.send(200, (ROOT / "web" / "art" / art).read_bytes(), "image/jpeg")
                return self.send(404, b"", "image/jpeg")
            if u.path == "/api/pkg/games":
                return self.send(200, {"games": GAMES.get(q.get("dir", [""])[0], [])})
            if u.path == "/api/pkg/icon":
                tid = (q.get("title_id", [""])[0] or "").upper()
                if tid and tid in MOCK_COVERS:
                    art = MOCK_COVERS[tid]
                    if (ROOT / "web" / "art" / art).is_file():
                        return self.send(200, (ROOT / "web" / "art" / art).read_bytes(), "image/jpeg")
                path = q.get("path", [""])[0]
                if any(f["path"] == path and f["icon"] for f in FOUND) or any(g["path"] == path for gs in GAMES.values() for g in gs):
                    return self.send(200, ICON.read_bytes(), "image/png")
                return self.send(404, "no picture", "text/plain")
            if u.path == "/api/pkg":
                return self.send(200, {"installs": INSTALLS, "free": PKG_FREE, "margin": 512 * 1024 ** 2, "scanning": False, "scanned": SCANNED, "found": FOUND if SCANNED else []})
            if u.path == "/api/local-stream/next":
                return self.send(200, {"ok": True, "done": True})
            if u.path == "/api/fs/roots":
                return self.send(200, {"roots": roots()})
            if u.path == "/api/fs/list":
                data = listing(q.get("path", [""])[0])
                return self.send(200, data) if data else self.send(409, {"ok": False, "error": "folder outside the allowed drives"})
        self.send(404, "not found", "text/plain")

    def do_DELETE(self):
        u = urlparse(self.path)
        if u.path == "/api/upload":
            return self.send(200, {"ok": True})
        if LIVE_MODE and LIVE:
            parts = u.path.split("/")
            if u.path == "/api/stream":
                LIVE.stream_action("clear")
                return self.send(200, {"ok": True})
            if len(parts) == 4 and parts[2] == "downloads":
                LIVE.dl_action(int(parts[3]), "delete")
                return self.send(200, {"ok": True})
            if len(parts) == 4 and parts[2] in ("torbox", "realdebrid", "alldebrid"):
                LIVE.remove_job(parts[2], int(parts[3]))
                return self.send(200, {"ok": True})
        with LOCK:
            did = int(u.path.rsplit("/", 1)[1])
            items = {"history": HISTORY, "saved": SAVED, "extractions": EXTRACTIONS, "pkg": INSTALLS,
                     "torbox": TORBOX, "realdebrid": REALDEBRID, "alldebrid": ALLDEBRID, "premiumize": PREMIUMIZE}.get(self.path.split("/")[2], DOWNLOADS)
            items[:] = [d for d in items if d["id"] != did]
        self.send(200, {"ok": True})

    def do_POST(self):
        global NEXT_ID, JOB, SCANNED, CATCH, SAVED_NEXT, UPDATE_AT, SUPPORT
        u = urlparse(self.path)
        if u.path in ("/api/upload/chunk", "/api/local-stream/chunk"):
            cl = int(self.headers.get("Content-Length", "0"))
            if cl > 0:
                self.rfile.read(cl)
            return self.send(200, {"ok": True, "got": cl} if u.path == "/api/upload/chunk" else {"ok": True})
        b = self.body()
        if LIVE_MODE and LIVE:
            parts = u.path.split("/")
            if u.path == "/api/precheck":
                return self.send(200, LIVE.precheck(b))
            if u.path == "/api/downloads":
                url = str(b.get("url", "")).strip()
                if not url.startswith(("http://", "https://")):
                    return self.send(400, {"ok": False, "error": "the link must start with http:// or https://"})
                tid = LIVE.start_download(url, b.get("dir", "/data"), "", int(b.get("connections") or 0), "direct", url)
                return self.send(200, {"ok": True, "id": tid})
            if len(parts) == 5 and parts[2] == "downloads":
                ok = LIVE.dl_action(int(parts[3]), parts[4])
                return self.send(200 if ok else 409, {"ok": ok, "error": "" if ok else "no such download"})
            if u.path == "/api/stream":
                url = str(b.get("url", "")).strip()
                if not url.startswith(("http://", "https://")):
                    return self.send(400, {"ok": False, "error": "the link must start with http:// or https://"})
                tid = LIVE.start_stream(url, b.get("dir", "/data"), "", 0, int(b.get("connections") or 0), "direct", url)
                return self.send(200, {"ok": True, "id": tid})
            if u.path.startswith("/api/stream/"):
                act = u.path.rsplit("/", 1)[-1]
                ok, err = LIVE.stream_action(act, b)
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            # Auth flows
            if u.path == "/api/torbox/auth/start":
                ok, err = LIVE.tb_auth_start()
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/torbox/auth/cancel":
                LIVE.tb_auth_cancel()
                return self.send(200, {"ok": True})
            if u.path == "/api/realdebrid/auth/start":
                ok, err = LIVE.rd_auth_start()
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/realdebrid/auth/cancel":
                LIVE.rd_auth_cancel()
                return self.send(200, {"ok": True})
            if u.path == "/api/alldebrid/auth/start":
                ok, err = LIVE.ad_auth_start()
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/alldebrid/auth/cancel":
                LIVE.ad_auth_cancel()
                return self.send(200, {"ok": True})
            # Keys & defaults
            if u.path == "/api/torbox/key":
                ok, err = LIVE.tb_set_key(b.get("key", ""))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/realdebrid/key":
                ok, err = LIVE.rd_set_key(b.get("key", ""))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/alldebrid/key":
                ok, err = LIVE.ad_set_key(b.get("key", ""))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path in ("/api/torbox/default", "/api/realdebrid/default", "/api/alldebrid/default"):
                LIVE.set_default(parts[2], bool(b.get("on")))
                return self.send(200, {"ok": True})
            # Jobs & libraries
            if u.path == "/api/torbox":
                link = str(b.get("link") or b.get("magnet") or "").strip()
                ok, err = LIVE.tb_add(link, b.get("dir", "/data"), int(b.get("connections") or 0), str(b.get("password") or ""), b.get("stream"))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/realdebrid":
                link = str(b.get("link") or b.get("magnet") or "").strip()
                ok, err = LIVE.rd_add(link, b.get("dir", "/data"), int(b.get("connections") or 0), str(b.get("password") or ""), b.get("stream"))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/alldebrid":
                link = str(b.get("link") or b.get("magnet") or "").strip()
                ok, err = LIVE.ad_add(link, b.get("dir", "/data"), int(b.get("connections") or 0), str(b.get("password") or ""), b.get("stream"))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path in ("/api/torbox/pick", "/api/realdebrid/pick", "/api/alldebrid/pick"):
                ok, err = LIVE.pick_job(parts[2], b.get("id"), b.get("files") or [], b.get("dir", "/data"))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path in ("/api/torbox/library/download", "/api/realdebrid/library/download", "/api/alldebrid/library/download"):
                ok, err = LIVE.library_download(parts[2], str(b.get("kind") or ""), b.get("id"), b.get("dir", "/data"), int(b.get("connections") or 0))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path in ("/api/torbox/library/delete", "/api/realdebrid/library/delete", "/api/alldebrid/library/delete"):
                ok, err = LIVE.library_delete(parts[2], str(b.get("kind") or ""), b.get("id"))
                return self.send(200 if ok else 400, {"ok": ok, "error": err})
            if u.path == "/api/torbox/speedtest":
                LIVE.torbox_speedtest_start()
                return self.send(200, {"ok": True})
            if u.path == "/api/torbox/cdn":
                return self.send(200, {"ok": True})
        with LOCK:
            parts = u.path.split("/")
            if parts[:3] == ["", "api", "saved"]:
                if len(parts) == 5 and parts[4] == "done":
                    for x in SAVED:
                        if x["id"] == int(parts[3]):
                            x["downloaded"] = int(time.time())
                    return self.send(200, {"ok": True})
                url = str(b.get("url", "")).strip()
                if not url.startswith(("http://", "https://", "magnet:")):
                    return self.send(400, {"ok": False, "error": "only http, https and magnet links can be saved"})
                if len(parts) == 4:
                    for x in SAVED:
                        if x["id"] == int(parts[3]):
                            x.update(url=url, note=b.get("note", ""))
                    return self.send(200, {"ok": True})
                SAVED.insert(0, {"id": SAVED_NEXT, "url": url, "note": b.get("note", ""), "added": int(time.time()), "downloaded": 0})
                SAVED_NEXT += 1
                return self.send(200, {"ok": True, "id": SAVED_NEXT - 1})
            if u.path == "/api/downloads":
                if not str(b.get("url", "")).startswith(("http://", "https://")):
                    return self.send(400, {"ok": False, "error": "the link must start with http:// or https://"})
                DOWNLOADS.append({"id": NEXT_ID, "name": "", "host": urlparse(b["url"]).hostname or "?", "dir": b.get("dir", "/data"),
                                  "state": "queued", "size": -1, "done": 0, "speed": 0, "avg": 0, "eta": -1,
                                  "conns": b.get("connections", 8), "auto_switched": False, "auto_from": 0, "auto_reason": "", "active": 0, "accepted": 0, "refused": 0, "ranges": True,
                                  "insecure": bool(b.get("insecure")), "cert_error": False, "error": ""})
                if "/f/" in b["url"]:
                    DOWNLOADS[-1].update(state="failed", page_error=True, error="the link opens a web page, not a file")
                    CATCH = {"state": "opening", "download": NEXT_ID, "left": 0, "error": "", "host": DOWNLOADS[-1]["host"], "files": []}
                NEXT_ID += 1
                return self.send(200, {"ok": True, "id": NEXT_ID - 1})
            if len(parts) == 5 and parts[2] == "downloads":
                d = next((x for x in DOWNLOADS if x["id"] == int(parts[3])), None)
                if not d:
                    return self.send(409, {"ok": False, "error": "no such download"})
                act = parts[4]
                if act == "pause":
                    d["state"], d["speed"], d["active"] = "paused", 0, 0
                elif act in ("resume", "retry", "url"):
                    d["state"], d["error"], d["cert_error"], d["active"] = "queued", "", False, 4
                return self.send(200, {"ok": True})
            if u.path == "/api/fs/mkdir":
                p = b.get("path", "")
                if p in TREE:
                    return self.send(409, {"ok": False, "error": "a file or folder with that name exists"})
                TREE[p] = {"dir": True}
                return self.send(200, {"ok": True})
            if u.path == "/api/fs/rename":
                src = b["path"]
                dst = src.rsplit("/", 1)[0] + "/" + b["name"]
                for k in [k for k in TREE if k == src or k.startswith(src + "/")]:
                    TREE[dst + k[len(src):]] = TREE.pop(k)
                return self.send(200, {"ok": True})
            if u.path in ("/api/fs/paste", "/api/fs/delete"):
                op = b.get("op", "delete")
                paths = b.get("from") or b.get("paths") or []
                JOB = {"op": op, "state": "running", "count": len(paths), "total": 6 * GB if op != "delete" else 12, "done": 0,
                       "current": paths[0].rsplit("/", 1)[1] if paths else "", "to": b.get("to", ""), "error": "", "paths": paths}
                return self.send(200, {"ok": True})
            if u.path == "/api/fs/extract":
                JOB = {"op": "extract", "state": "running", "count": 1, "total": 6 * GB, "done": 0, "current": b["path"].rsplit("/", 1)[1],
                       "to": b.get("to", ""), "path": b["path"], "code": "", "error": "", "paths": []}
                return self.send(200, {"ok": True})
            if u.path == "/api/pkg/scan":
                SCANNED = True
                return self.send(200, {"ok": True})
            if u.path == "/api/precheck/local":
                items = b.get("items") or []
                out = []
                base = next((x for x in items if x.get("pkg_type") == "base"), None)
                b_tid = (base or {}).get("title_id", "CUSA18676")
                b_name = (base or {}).get("name", "eFootball PES 2021")
                b_reg = (base or {}).get("region", "USA")
                b_ver = (base or {}).get("version", "01.00")
                b_dig = (base or {}).get("marriage_digest", "A755791CA4BD8D2A")
                b_src = "bundle" if base else "installed"
                for idx, it in enumerate(items):
                    is_upd = it.get("pkg_type") == "update"
                    mar = "mismatch" if (is_upd and it.get("marriage_digest") and it.get("marriage_digest") != b_dig) else ("ok" if is_upd and it.get("marriage_digest") else "")
                    tid_m = bool(b_tid and it.get("title_id") and it.get("title_id") == b_tid and it is not base)
                    tid_x = bool(b_tid and it.get("title_id") and it.get("title_id") != b_tid and it is not base)
                    reg_x = bool(b_reg and it.get("region") and it.get("region") != b_reg and it is not base)
                    out.append(dict(it, index=idx, probed=True, fw_checked=bool(it.get("min_fw")), fw_ok=True,
                                    console_fw="14.42", title_match=tid_m, title_mismatch=tid_x,
                                    region_mismatch=reg_x, marriage=mar, marriage_mismatch=(mar == "mismatch"),
                                    compat="bad" if (tid_x or reg_x or mar == "mismatch") else "ok"))
                return self.send(200, {"ok": True, "console_fw": "14.42", "base_name": b_name, "base_source": b_src,
                                       "base_title_id": b_tid, "base_region": b_reg, "base_version": b_ver,
                                       "base_marriage_digest": b_dig, "items": out})
            if u.path == "/api/upload/init":
                return self.send(200, {"ok": True, "id": 1, "offset": 0, "path": b.get("dir", "/data") + "/" + b.get("name", "file")})
            if u.path == "/api/upload/finish":
                return self.send(200, {"ok": True, "path": "/data/uploaded.pkg", "action": b.get("action", "none")})
            if u.path == "/api/local-stream/start":
                return self.send(200, {"ok": True, "id": 99})
            if u.path == "/api/pkg/check":
                known = next((f for f in FOUND if f["path"] == b["path"]), None)
                if not known:
                    return self.send(409, {"ok": False, "error": "this file is not a package the PS5 can install"})
                return self.send(200, dict(known, free=PKG_FREE, margin=512 * 1024 ** 2,
                                           installed_name="", installed_region="", installed_marriage_digest="",
                                           marriage="", marriage_digest="", region="", region_mismatch=False))
            if u.path == "/api/pkg/install":
                known = next((f for f in FOUND if f["path"] == b["path"]), None)
                if not known:
                    return self.send(409, {"ok": False, "error": "this file is not a package the PS5 can install"})
                if known["size"] + 512 * 1024 ** 2 > PKG_FREE:
                    return self.send(409, {"ok": False, "error": "not enough space on the PS5: needs %.2f GB, %.2f GB free" % (known["size"] / GB, PKG_FREE / GB)})
                INSTALLS.insert(0, dict(known, id=max([i["id"] for i in INSTALLS] or [0]) + 1, state="waiting", time=int(time.time()), got=0,
                                        total=0, code=0, error=""))
                return self.send(200, {"ok": True})
            if u.path == "/api/catch":
                CATCH = {"state": "opening", "download": b["download"], "left": 0, "error": "", "host": "example.org", "files": []}
                return self.send(200, {"ok": True})
            if u.path == "/api/catch/cancel":
                CATCH = None
                return self.send(200, {"ok": True})
            if u.path == "/api/catch/pick":
                CATCH.update(state="added", files=[])
                return self.send(200, {"ok": True})
            if u.path == "/api/torbox/key":
                key = b.get("key", "")
                if key and len(key) < 6:
                    return self.send(400, {"ok": False, "error": "TorBox did not accept this key"})
                SETTINGS["torbox"] = bool(key)
                SETTINGS["torbox_licensed"] = bool(key)
                SETTINGS["torbox_default"] = bool(key)
                return self.send(200, {"ok": True})
            if u.path == "/api/torbox/default":
                SETTINGS["torbox_default"] = bool(b.get("on"))
                return self.send(200, {"ok": True})
            if u.path == "/api/realdebrid/key":
                key = b.get("key", "")
                if key and len(key) < 6:
                    return self.send(400, {"ok": False, "error": "Real-Debrid: invalid token"})
                SETTINGS["realdebrid"] = bool(key)
                SETTINGS["realdebrid_licensed"] = bool(key)
                SETTINGS["realdebrid_default"] = bool(key)
                SETTINGS["realdebrid_days"] = 30 if key else 0
                SETTINGS["realdebrid_user"] = "demo_rd" if key else ""
                return self.send(200, {"ok": True})
            if u.path == "/api/realdebrid/default":
                SETTINGS["realdebrid_default"] = bool(b.get("on"))
                return self.send(200, {"ok": True})
            if u.path == "/api/alldebrid/key":
                key = b.get("key", "")
                if key and len(key) < 6:
                    return self.send(400, {"ok": False, "error": "AllDebrid: invalid API key"})
                SETTINGS["alldebrid"] = bool(key)
                SETTINGS["alldebrid_licensed"] = bool(key)
                SETTINGS["alldebrid_default"] = bool(key)
                SETTINGS["alldebrid_days"] = 45 if key else 0
                SETTINGS["alldebrid_user"] = "demo_ad" if key else ""
                return self.send(200, {"ok": True})
            if u.path == "/api/alldebrid/default":
                SETTINGS["alldebrid_default"] = bool(b.get("on"))
                return self.send(200, {"ok": True})
            if u.path == "/api/premiumize/key":
                key = b.get("key", "")
                if key and len(key) < 6:
                    return self.send(400, {"ok": False, "error": "Premiumize: invalid API key"})
                SETTINGS["premiumize"] = bool(key)
                SETTINGS["premiumize_licensed"] = bool(key)
                SETTINGS["premiumize_default"] = bool(key)
                SETTINGS["premiumize_days"] = 90 if key else 0
                SETTINGS["premiumize_user"] = "u/xxiijm (beta)" if key else ""
                return self.send(200, {"ok": True})
            if u.path == "/api/premiumize/default":
                SETTINGS["premiumize_default"] = bool(b.get("on"))
                return self.send(200, {"ok": True})
            if u.path == "/api/premiumize":
                if not SETTINGS["premiumize"]:
                    return self.send(400, {"ok": False, "error": "Premiumize: no API key saved"})
                link = b.get("link") or b.get("magnet", "")
                name = parse_qs(urlparse(link).query).get("dn", [""])[0] or link.rsplit("/", 1)[-1] or "Premiumize link"
                PREMIUMIZE.append({"id": NEXT_ID, "name": name, "pm_state": "queued", "state": "adding", "progress": 0.25, "size": 2 * GB, "speed": 0, "error": "", "web": not link.startswith("magnet:"), "managed": False, "need_password": False, "files": []})
                NEXT_ID += 1
                return self.send(200, {"ok": True})
            if u.path == "/api/premiumize/library/download":
                item_id = str(b.get("id", ""))
                it = next((x for x in PM_LIB if x["id"] == item_id), None)
                nm = it["name"] if it else "pm-file.pkg"
                sz = it["size"] if it else 48 * 1024 ** 2
                DOWNLOADS.append({"id": NEXT_ID, "name": nm, "host": "energycdn.com", "dir": b.get("dir", "/data/homebrew"),
                                  "provider": "premiumize", "state": "queued", "size": sz, "done": 0, "speed": 0, "avg": 0, "eta": -1,
                                  "conns": 8, "active": 0, "accepted": 8, "refused": 0, "ranges": True, "insecure": False, "cert_error": False, "error": ""})
                NEXT_ID += 1
                return self.send(200, {"ok": True, "added": 1})
            if u.path == "/api/premiumize/library/delete":
                item_id = str(b.get("id", ""))
                PM_LIB[:] = [x for x in PM_LIB if x["id"] != item_id]
                return self.send(200, {"ok": True})
            if u.path == "/api/torbox":
                if not SETTINGS["torbox"]:
                    return self.send(400, {"ok": False, "error": "a magnet link needs a TorBox key: save yours in the TorBox box"})
                link = b.get("link") or b.get("magnet", "")
                name = parse_qs(urlparse(link).query).get("dn", [""])[0] or link.rsplit("/", 1)[-1]
                TORBOX.append({"id": NEXT_ID, "name": name, "state": "adding", "progress": 0, "size": 0, "speed": 0, "error": "", "files": []})
                NEXT_ID += 1
                return self.send(200, {"ok": True})
            if u.path == "/api/torbox/pick":
                j = next((x for x in TORBOX if x["id"] == b.get("id")), None)
                for f in (j["files"] if j else []):
                    if f["id"] in b.get("files", []):
                        DOWNLOADS.append({"id": NEXT_ID, "name": f["name"], "host": "api.torbox.app", "dir": b.get("dir", "/data"),
                                          "state": "queued", "size": f["size"], "done": 0, "speed": 0, "avg": 0, "eta": -1, "conns": 4,
                                          "active": 0, "accepted": 0, "refused": 0, "ranges": True, "insecure": True, "cert_error": False, "error": ""})
                        NEXT_ID += 1
                TORBOX[:] = [x for x in TORBOX if x is not j]
                return self.send(200, {"ok": True})
            if u.path == "/api/torrents":
                link = b.get("link") or b.get("magnet") or ""
                name = parse_qs(urlparse(link).query).get("dn", [""])[0] or (link.rsplit("/", 1)[-1] if "/" in link else "Mock.PS5.Game-PPSA00001.pkg")
                TORRENTS.append({"id": NEXT_ID, "name": name or "Mock.Torrent.pkg", "dir": b.get("dir", "/data/homebrew"), "state": "downloading", "sub": "",
                                 "size": 4 * GB, "done": 0, "down": 18 * 1024 * 1024, "up": 512 * 1024, "sent": 0, "ratio": 0.0,
                                 "seeds": 24, "peers": 61, "files": 1, "single": True, "path": b.get("dir", "/data/homebrew") + "/" + (name or "Mock.Torrent.pkg"),
                                 "pkg": "", "arc": "", "why": "", "failed": False, "error": "", "finished": 0, "goal": -2})
                NEXT_ID += 1
                return self.send(200, {"ok": True, "id": NEXT_ID - 1})
            if u.path == "/api/torrents/settings":
                for k in ("up_limit", "ratio", "awake", "map_port", "accepted"):
                    if k in b:
                        TOR_ENGINE[k] = b[k]
                return self.send(200, {"ok": True})
            if len(parts) == 5 and parts[2] == "torrents":
                t = next((x for x in TORRENTS if x["id"] == int(parts[3])), None)
                if not t:
                    return self.send(404, {"ok": False, "error": "no such torrent"})
                act = parts[4]
                if act == "pause":
                    t["sub"], t["down"], t["up"] = "paused", 0, 0
                elif act == "resume":
                    t["sub"], t["state"] = "", "downloading"
                elif act == "seed":
                    t["state"] = "seeding" if b.get("on") else "finished"
                return self.send(200, {"ok": True})
            if u.path == "/api/support":
                if b.get("action") not in ("closed", "opened"):
                    return self.send(400, {"ok": False, "error": "action must be closed or opened"})
                SUPPORT = False
                return self.send(200, {"ok": True})
            if u.path == "/api/settings":
                if "limit" in b:
                    SETTINGS["limit"] = b["limit"]
                if "theme" in b and b["theme"] in (
                    "prospero", "arcade", "sky", "akira", "turbo", "neko", "cartucho",
                    "horizonte", "psdm_cartucho", "psdm_sky", "psdm_akira", "psdm_arcade", "psdm_neko", "psdm_turbo",
                ):
                    SETTINGS["theme"] = b["theme"]
                if "speed_unit" in b and b["speed_unit"] in ("mbps", "mbs"):
                    SETTINGS["speed_unit"] = b["speed_unit"]
                if "show_covers" in b:
                    SETTINGS["show_covers"] = bool(b["show_covers"])
                if "accent" in b and b["accent"] in ("default", "auto", "cyan", "blue", "indigo", "purple", "emerald", "gold", "crimson", "pink"):
                    SETTINGS["accent"] = b["accent"]
                for k in ("pkg_auto_delete", "pkg_auto_install", "arc_auto_extract", "arc_auto_delete", "pkg_stream_install", "auto_update_check", "beta_updates", "cd_debrid", "cd_mode", "cd_torrent", "cd_action", "history_days"):
                    if k in b:
                        SETTINGS[k] = b[k]
                return self.send(200, {"ok": True})
            if u.path == "/api/update":
                if any(d["state"] in ("running", "queued") for d in DOWNLOADS) or JOB:
                    return self.send(400, {"ok": False, "error": "busy"})
                UPDATE_AT = time.time()
                return self.send(200, {"ok": True})
            if u.path == "/api/favorites":
                SETTINGS["favorites"] = [f for f in SETTINGS["favorites"] if f != b["path"]] + ([b["path"]] if b.get("on") else [])
                return self.send(200, {"ok": True})
            if u.path == "/api/fs/job/cancel":
                if JOB:
                    JOB["state"] = "cancelled"
                return self.send(200, {"ok": True})
            if u.path == "/api/exit":
                return self.send(200, {"ok": True})
        self.send(404, "not found", "text/plain")


class DualStackServer(ThreadingHTTPServer):
    address_family = socket.AF_INET6

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        super().server_bind()


def main():
    global LIVE_MODE, LIVE, SUPPORT
    args = [a for a in sys.argv[1:] if a != "--live"]
    LIVE_MODE = ("--live" in sys.argv[1:]) or (os.environ.get("PS5DM_LIVE") == "1")
    port = int(args[0]) if args else 8130
    if LIVE_MODE:
        import live_engine
        DOWNLOADS.clear()
        TORBOX.clear()
        REALDEBRID.clear()
        ALLDEBRID.clear()
        PREMIUMIZE.clear()
        UPDATE.update(available=False, latest=VERSION)
        SUPPORT = False
        SETTINGS.update(
            torbox=False, torbox_default=False, torbox_licensed=False, torbox_plan="", torbox_days=0,
            realdebrid=False, realdebrid_default=False, realdebrid_licensed=False, realdebrid_days=0, realdebrid_user="",
            alldebrid=False, alldebrid_default=False, alldebrid_licensed=False, alldebrid_days=0, alldebrid_user="",
            premiumize=False, premiumize_default=False, premiumize_licensed=False, premiumize_days=0, premiumize_user="",
        )
        LIVE = live_engine.LiveEngine(add_log, SETTINGS, lambda: MOCK_INSTALLED)
        add_log("LIVE REAL MODE enabled (TorBox, Real-Debrid, AllDebrid, Direct HTTP/HTTPS sink)")
    try:
        srv = DualStackServer(("::", port), H)
    except OSError:
        srv = ThreadingHTTPServer(("127.0.0.1", port), H)
    mode_lbl = "LIVE REAL SANDBOX" if LIVE_MODE else "mock"
    print(f"{mode_lbl} ProsperoDrop on http://localhost:{port}/ (Site) and http://127.0.0.1:{port}/ (TV)")
    srv.serve_forever()


if __name__ == "__main__":
    main()
