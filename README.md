<p align="center">
  <img src="docs/images/banner.png" alt="ProsperoDrop PS5" width="100%">
</p>

<p align="center">
  <a href="https://github.com/G8Faelz/ProsperoDrop/releases/latest"><img src="https://img.shields.io/github/v/release/G8Faelz/ProsperoDrop?style=flat-square&color=0ea5e9&label=Release" alt="Latest Release"></a>
  <img src="https://img.shields.io/badge/PS5_Firmware-14.00--14.42-2563eb?style=flat-square" alt="PS5 Firmware 14.00-14.42">
  <img src="https://img.shields.io/badge/PS4_Edition-Planned-64748b?style=flat-square" alt="PS4 Edition Planned">
  <img src="https://img.shields.io/badge/TorBox-Strongly_Recommended-818cf8?style=flat-square" alt="TorBox Recommended">
  <img src="https://img.shields.io/badge/Languages-7-38bdf8?style=flat-square" alt="7 Languages">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--or--later-34d399?style=flat-square" alt="GPL-3.0-or-later"></a>
</p>

<p align="center">
  A fast, multi-connection download manager, TorBox client, archive extractor, file manager, and PKG installer for jailbroken PlayStation 5 consoles — built for <strong>PS5 firmware 14.00–14.42</strong>.
</p>

<p align="center">
  <a href="https://github.com/G8Faelz/ProsperoDrop/releases/latest"><strong>Download Latest Release (<code>ProsperoDrop-PS5-v2.2.2.elf</code>)</strong></a> ·
  <a href="#step-by-step-installation--setup">Installation Guide</a> ·
  <a href="#tested-environment--jailbreak-stack-ps5-1442">Tested Environment</a> ·
  <a href="#support">Support</a>
</p>

> **GPL-3.0 Fork Notice:** ProsperoDrop PS5 is a modified fork of [PS5 Download Manager](https://github.com/jpemendonca/PS5-Download-Manager) (`v2.1.1`) by **jpemendonca**, modified and maintained by **G8Faelz** (2026) under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Please report ProsperoDrop PS5 issues on this repository — not on the upstream project.

---

## Platforms & Roadmap

| Platform | Edition | Status | Release Asset |
|---|---|---|---|
| **PlayStation 5** | **ProsperoDrop PS5** | Available now (`14.00–14.42`, live-tested on `14.42` & PS5 Pro `14.00`) | `ProsperoDrop-PS5-v2.2.2.elf` |
| **PlayStation 4** | **ProsperoDrop PS4** | Planned / coming soon | Future release |

---

## Supported Firmwares (`14.00–14.42`)

Compiled with updated [`ps5-payload-sdk`](https://github.com/ps5-payload-dev/sdk) kernel offsets covering **all released `14.x` firmwares**:

- **`14.00`, `14.10`, `14.20`, `14.22`, `14.23`, `14.40`, `14.42`** (plus earlier firmwares supported by the SDK).
- **Live hardware verified:** **`14.42`** (direct HTTP streaming PKG installs, `.torrent` upload, TorBox auth & CDN failover, archive extraction, PKG installs, Media tab tile, and auto-deletion) and **PS5 Pro `14.00`** (ElNino — community confirmation by `jonathan-gomes` on GitHub Issues). Versions `14.10–14.40` share the verified SDK kernel offsets — feedback from users on those firmwares is welcome on GitHub Issues!

---

## Step-by-Step Installation & Setup

### 1. Prerequisites
- A jailbroken PlayStation 5 running firmware **`14.00–14.42`**.
- A payload loader (such as **PLDMGR / Payload Manager**, **elfldr**, or **elnino-autoloader**).
- *(For best speeds & zero hoster limits)* A **[TorBox](https://torbox.app)** account — **strongly recommended**.

### 2. Download & Launch
1. Download **`ProsperoDrop-PS5-v2.2.2.elf`** from the [latest release](https://github.com/G8Faelz/ProsperoDrop/releases/latest).
2. Send it to your PS5 using your payload loader (or copy it to your USB/PLDMGR folder) and launch it.
   - In **PLDMGR**, it displays cleanly as **`ProsperoDrop PS5`** with badge **`v2.2.2`**.
3. Wait for the PS5 notification confirming: `ProsperoDrop PS5 2.2.2 running — http://<PS5_IP>:8135`.

### 3. Open the Dashboard
- **On the PS5 TV:** open the **ProsperoDrop PS5** tile in the **Media** tab (`PDRP00001`).
- **On your phone or PC (easiest for pasting links):** scan the QR code shown on the TV, or open **`http://<PS5_IP>:8135`** in your browser.

### 4. Strongly Recommended — Connect TorBox (10 seconds)
> **Why TorBox?** Free file hosters enforce harsh speed caps, countdown timers, captchas, and cooldowns (for example, `1Fichier` free tier limits speed and imposes long waits between files; `VikingFile` uses captchas; `Uptobox` is no longer online). With **TorBox**, ProsperoDrop PS5 downloads through TorBox's high-speed CDN using **8–16 adaptive parallel connections**, routinely hitting **`80–110 MB/s`** on Gigabit Ethernet with zero captchas or wait timers.

1. Under the link box on the dashboard, expand the **TorBox** panel.
2. Click **Connect with code**.
3. Open **[tor.box/link](https://tor.box/link)** on your phone or PC and enter the displayed code.
4. When you see **`ProsperoDrop PS5 is connected`**, return to the dashboard.
5. Keep **Use TorBox by default** checked so pasted links and magnets route through TorBox automatically.

### 5. Download, Direct Stream Install, Auto-Install & Auto-Delete
1. Paste your link (direct URL, supported hoster, or magnet link with TorBox) — or click **Upload `.torrent`** / drag and drop a **`.torrent`** file directly into **New download**. If the link is password-protected, click **Has password?** to enter it right above the Download button.
2. Choose your destination folder (e.g., `/data/homebrew` or an external drive).
3. Press **Download**:
   - **Direct Streaming Install (`1× space`) for `.pkg`/`.fpkg`:** with TorBox active, `.pkg` and `.fpkg` files stream straight through a **`256 MiB` RAM ring** on localhost directly into the PS5 installer — **zero temporary `.pkg` saved on `/data`**, only downloading the game once instead of twice.
   - **Classic download → extract → install for archives:** `.rar`, `.7z`, `.zip`, and split-part archives automatically use the traditional download, extraction, and PKG auto-install pipeline (with saved passwords and part ordering).
   - On the TV, the page automatically scrolls to **Downloads** after adding a link or launching from **My TorBox files**.
   - When a downloaded `.pkg` finishes, **Auto-install PKG after download (3s)** starts a 3-second countdown and automatically installs it (press **Later** to cancel).
   - Once the PS5 confirms installation, **Auto-delete PKG after installation** cleans up the `.pkg` file automatically to free disk space.
   - *(Prefer manual control? Toggle either option off anytime via **Settings** in the header — your preference is saved across restarts. When auto-delete is off, the post-install delete prompt auto-closes after 3 seconds so it never blocks the TV screen.)*

### Using Direct Links Without TorBox
You can still use ProsperoDrop PS5 without TorBox:
- **Works great natively:** direct HTTP/HTTPS file links, **PixelDrain**, **MediaFire**, **Google Drive**, **Dropbox**, and **GitHub** (including LFS).
- **Captcha pages:** the built-in PS5 browser catcher opens supported pages so you can solve the check and hand the file link to ProsperoDrop PS5.
- **Limited without TorBox:** free hosters with strict per-IP cooldowns or speed limits (like `1Fichier` free tier) will hit server-side limits; `Uptobox` is defunct.

---

## Tested Environment & Jailbreak Stack (PS5 14.42)

Tested and validated live on **PS5 Firmware `14.42`** using **TorBox** and the following open-source jailbreak stack. Huge thanks to all developers and contributors behind these projects:

| Component | Repository / Service | Role |
|---|---|---|
| **elnino** | [BreadJS/elnino](https://github.com/BreadJS/elnino) | PS5 `14.x` jailbreak |
| **elnino-autoloader** | [amrly02/elnino-autoloader](https://github.com/amrly02/elnino-autoloader/releases) | Autoloader for `14.x` payloads |
| **elnino-autoloader (fork)** | [eymenhuda/elnino-autoloader](https://github.com/eymenhuda/elnino-autoloader/releases) | Updated autoloader releases |
| **kstuff-ng-fastrace** | [eymenhuda/kstuff-ng-fastrace](https://github.com/eymenhuda/kstuff-ng-fastrace) | Kernel patches / FPKG support |
| **nexHEN** | [ItsJokerZz/nexHEN](https://github.com/ItsJokerZz/nexHEN/releases) | Homebrew enabler (`14.x`) |
| **TorBox** | [torbox.app](https://torbox.app) | Debrid / web-download & magnet acceleration (`tor.box/link` device code, passworded hosters, multi-connection CDN downloads) |

### Live PS5 Validation Highlights

- **Direct HTTP Streaming PKG Install — `60.13 GiB` (`v2.2.2` Build 98, PS5 `14.42`, BunnyCDN):** *Assassin's Creed Black Flag Resynced* (`64,568,544,593` bytes) streamed & installed directly in **`21m 12s`** (`20:27:50` → `20:49:02`) at **`50.2 MB/s` (`~402 Mbps`)** sustained end-to-end (peak **`81.8 MB/s` / `~654 Mbps`**), with **`0` retries**, **`0` HTTP 429s**, **`0` fallbacks**, **`6,435` Keep-Alive connections reused** (`22` fresh), **`~0%` wasted bandwidth** (`64,817,437,346` B net vs `64,568,610,129` B sent — only the `256 MiB` RAM ring ahead), **`0 bytes` temp `.pkg` saved to `/data`** (true 1× space), and **3/3 seamless proactive 7-minute TorBox link refreshes** (`20:34:36`, `20:41:37`, `20:48:39`). Peak pool usage: HTTP `62 / 8192 KB`, SSL `880 / 16384 KB`. Confirmed PS5 notification: `Instalado: [SPSX]-Assassins.Creed.Black.Flag.Resynced-PPSA28183-EUR-v01.006.038-FPKG.pkg`.
- **`.torrent` File Upload + Direct Streaming Install — `7.01 GB` (`v2.2.2` Build 104, PS5 `14.42`):** *Kirby and the Forgotten Land.pkg* (`7,010,153,258` bytes) uploaded as a `.torrent` file from the browser, resolved through TorBox, and stream-installed in **`1m 49s` (`109 s`, `~515 Mbps` average)**. Recorded in Download History (`state: "installed"`, `elapsed: 109`) and verified persisted across payload restart (`history: 1 record(s)`).
- **TorBox CDN Resilience & Failover (`v2.2.2` Builds 95–99, PS5 `14.42`):**
  - **Build 95** proved the `256 MiB` RAM ring + `64 MiB` Keep-Alive batches ran at **`65.3 MB/s`** average with `0` HTTP 429s and `3,634` Keep-Alive reuses up to `39.2 GB` (`42.3 GB` decimal) before hitting TorBox's 10-minute signed-URL `HTTP 404` expiry.
  - **Build 96** proved proactive 7-minute link refreshes worked seamlessly AND proved PS5's `SceBgft` installer waits >6 minutes without losing progress when upstream node `nexus-082.latm.tb-cdn.cx` timed out (`0x80431068`).
  - **Build 99** added automatic TorBox CDN failover (`GET /v1/api/speedtest` 64 KB probe + `PUT /v1/api/user/settings/editsettings`).
- **Hoster Mirrors & Fallback Audit (`v2.2.1`–`v2.2.2`):** audited against live `GET /v1/api/webdl/hosters` (`171` total / `155` active): normalized all 7 VikingFile mirrors (`vikingfile.com`, `vik1ngf1le.online`, `vik1ngfile.online`, `vik1ngf1le.site`, `vik1ngfile.site`, `vikingf1le.us.to`, `vik1ngf1le.us.to`), `pixeldrain.dev`, and `bzzhr.to` / `bzzhr.co`; automatic TorBox bypass + 7-language notice for `filekeeper.net` and `mocha.my`.
- **Community Confirmation — PS5 Pro FW `14.00` (ElNino):** confirmed running really well by **`jonathan-gomes`** on GitHub Issues.
- Boot, Media tab tile registration (`PDRP00001`), and embedded HTTPS root store (`121` roots loaded).
- **TorBox** `tor.box/link` device linking, default routing, password-protected hoster links, and automatic waiting for cached download links before transferring to the PS5.
- Multi-connection **TorBox** CDN downloads (`v2.1.4`, prior to the `v2.1.5` `8–16` boost): `1.9 GB` PKG at **`82.45 MB/s`**, `4.8 GB` PKG (`Project Songbird`) at **`85.30 MB/s`**, and `34.9 GB` PKG (`ASTRO BOT`) at **`89.97 MB/s`** average with **`0` refused connections**; also verified `76.8 GB` PKG (`RESIDENT EVIL requiem`).
- Full hands-free flow on `v2.1.4`: `Project Songbird` auto-installed in `3.3 s` after download finished, confirmed completion `6 s` after `playable`, and auto-deleted cleanly `73 ms` later.
- Live GitHub **self-update** confirmed on PS5 `14.42`: `v2.1.4` detected `v2.1.5`, downloaded from `release-assets.githubusercontent.com`, verified SHA-256, handed over via `elfldr` port `9021`, and stopped cleanly in `1.5 s`.

---

## What's new in `v2.2.2`

### New in `v2.2.2`
- **Direct HTTP Streaming PKG Installer (`1× space`):** with TorBox active, `.pkg` and `.fpkg` files stream directly from TorBox into the PS5 installer via a loopback server (`127.0.0.1:8136`) backed by a **`256 MiB` RAM ring** and **`64 MiB` Keep-Alive batches** — no temp `.pkg` written to `/data`, eliminating duplicate downloads and double disk space. Archives (`.rar`, `.7z`, `.zip`, split parts) automatically stay on the classic download → extract → install pipeline.
- **Proactive TorBox link refresh & automatic CDN failover:** refreshes signed TorBox stream URLs every **7 minutes** and reactively on `HTTP 400/401/403/404/410` (plus `HTTP 429/403` handling when `http_get` returns `NULL`, `MAX_TRIES = 20`, and `503` on failed loopback fetches). On stream stalls or timeouts, probes TorBox speedtest endpoints (`GET /v1/api/speedtest`, 64 KB) and automatically switches CDN (`PUT /v1/api/user/settings/editsettings`).
- **`.torrent` file upload & drag-and-drop:** upload `.torrent` files directly from the **New download** card or drag-and-drop them onto the page to resolve and download/stream via TorBox (`POST /v1/api/torrents/createtorrent`).
- **Speeds in Mbps, smoothed ETA & install duration in history:** displays download/stream speeds in **Mbps**, highlights free console storage in the theme's cyan accent color, smooths ETA fluctuations, records total install duration (`elapsed`) in Download History (persisted across restarts), updates active download cards in place (no border blinking), and preserves the **Technical details** toggle across live refreshes.
- **UX polish & fixes:** streamlined **New download** card (removed redundant **Change** button, positioned password input cleanly above the Download button), green/status TorBox indicator icon in the header, automatic scroll to **Downloads** when adding links or starting from **My TorBox files**, TorBox processing alert and **Install on PS5** label in the TorBox Library, and fixed deleted Download History entries reappearing after refresh/restart.

### Included from `v2.2.1`
- **Expanded hoster mirror normalization:** supports all 7 **VikingFile** mirrors (`vikingfile.com`, `vik1ngf1le.online`, `vik1ngfile.online`, `vik1ngf1le.site`, `vik1ngfile.site`, `vikingf1le.us.to`, `vik1ngf1le.us.to`), **`pixeldrain.dev`**, and **`bzzhr.to` / `bzzhr.co`**, plus expanded TorBox recommendation matching.
- **Unsupported TorBox hoster handling:** automatically bypasses TorBox and displays a 7-language warning notice (`preview_hoster_notb`) for `filekeeper.net` and `mocha.my`.

---

## What's new in `v2.2.0` (and over upstream `v2.1.1`)

### New in `v2.2.0`
- **Single-link & multi-link batch mode:** switch between **Single link** and **Multiple links** right inside **New download**, paste one URL per line (optionally `link | password`), edit per-link passwords, or set a shared fallback password.
- **100% automatic archive extraction & chaining:** opt-in **Auto-extract downloaded archives (3s)** and **Auto-delete archive after extraction** (both configurable in **Settings**) automatically extract `.rar`, `.7z`, `.zip`, and `tar` archives (including split parts once the final part completes), reuse passwords entered for the download, and chain newly extracted `.pkg` files straight into auto-install.
- **TorBox Library ("My TorBox files"):** browse your existing completed TorBox web downloads and torrents directly inside ProsperoDrop PS5 with search, low-space warnings, multi-file selection, and one-click download to the PS5.
- **Free disk space indicator:** live free/total space bar directly beneath **Save to**, plus low-space warnings in TorBox items and the TorBox Library before downloading.
- **Upgraded auto-updater:** wider `OVER = 128` boundary overlap in `copy_version()`, fixed `test_update.c` mark write length, manual **Check for updates** button (`POST /api/update/check`), and release **changelog** preview inside the update confirmation modal.
- **Embedded live log viewer & TV polish:** live filterable log viewer inside the **Help** tab alongside version/firmware diagnostics and manual update check; upgraded luminous DualSense focus rings + smooth `scrollIntoView` on TV; clean `src/platform.h` / `src/platform_ps5.c` abstraction layer ready for future **ProsperoDrop PS4**.
- **Higher sustained TorBox speeds:** `4 MiB` write buffering for `<= 16` connections (4× fewer `pwrite()` calls on `/data`) and a zero-error steady floor of `8` connections for TorBox so short CDN dips don't drag down average speed.
- **LAN reachability hardening:** smarter PS5 LAN IP detection (preferring active running LAN interfaces and avoiding stale/link-local `169.254.x.x` addresses), `5 s` socket send/receive timeouts so a stalled client can't hang the server, `EINTR`-safe writes, instant rejection of accidental `https://` handshakes, and a larger listen backlog (`32`).

### Included from `v2.1.2`–`v2.1.5`
- **Faster TorBox downloads:** auto mode starts at **8 connections** and scales adaptively up to **16** (`torbox.app` & `tb-cdn.cx`), with automatic 1-second backoff on CDN refusals and a steady dip guard (`>= 4` conns).
- **Fixed stuck post-install delete modal:** suppressed when auto-delete is ON and auto-dismissed after **3 seconds** when OFF.
- **PS5 Firmware 14.00–14.42 support** via updated `ps5-payload-sdk`.
- **Versioned release filenames (`ProsperoDrop-PS5-v<version>.elf`)** so `PLDMGR` displays **`ProsperoDrop PS5`** cleanly with its version badge.
- **TorBox upgrades:** `tor.box/link` device code (`ProsperoDrop PS5 is connected`), default TorBox routing, link passwords, mirror normalization (`1Fichier`, `VikingFile`, `PixelDrain`), direct-download fallback, and two-stage cache-ready handoff.
- **Hands-free PKG workflow (ON by default):** 3-second auto-install countdown, automatic switch to **Install PKG**, `5 s` playable completion check, and automatic post-install PKG deletion.
- **Dynamic TV UX & identity:** auto-scroll to active Downloads/Extractions, new **Prospero** default theme (Horizonte and Electric removed; polished pill header controls), custom `512x512` icon, port **`8135`**, `/data/prosperodrop`, GitHub self-update (`ProsperoDrop*.elf`), and local-only **Diagnostics** copy.

---

## Features

- **Downloads & Direct Streaming:** direct HTTP streaming PKG install (`1× space`, `256 MiB` RAM ring, Keep-Alive batches, automatic TorBox link refresh & CDN failover), `.torrent` file upload & drag-and-drop, up to 64 parallel connections (32 default; TorBox adaptive `8–16`), pause/resume across restarts, queue, retry, speed limit, favourite folders, saved links, Mbps speed display, smoothed ETA, and download history with install duration. Keeps the console awake while working.
- **Archives:** extracts `zip`, `rar` (RAR5 and non-solid RAR4), `7z`, `tar`, `tar.gz`, and `tar.xz`, including passwords and split parts.
- **PKGs:** scans `/data` and external drives, shows game icons and installation order (base game → update → DLC), checks console free space, installs via `sceAppInstUtilInstallByPackage`, and optionally auto-deletes the `.pkg` after confirmation.
- **File Manager:** browse, create folders, rename, copy, move, and delete inside `/data`, `/mnt/usb0`–`/mnt/usb7`, `/mnt/ext0`, and `/mnt/ext1`. Manual deletes always ask first.
- **7 Languages:** English, Portuguese, Spanish, French, German, Russian, and Japanese (follows console language with a manual selector).
- **Themes:** **Prospero** (default), Cartucho, Sky, Akira, Arcade, Neko, and Turbo.

---

## Good to know

- **No authentication on your LAN:** anyone on the same local network can open port `8135`. Use only on a trusted network. (Port `8136` is used strictly on `127.0.0.1` loopback for direct streaming PKG installation.)
- **Can't open the page on your phone or PC?** Make sure the address starts with **`http://`** (not `https://` — browsers sometimes auto-upgrade it), verify the port is **`:8135`** (not `:8130`), keep both devices on the same network/subnet (disable **Guest Wi-Fi / AP isolation** on your router), turn off any **VPN** on the phone/PC, and allow **Local Network** permission on iOS browsers.
- **Self-update:** checks `https://api.github.com/repos/G8Faelz/ProsperoDrop/releases/latest` at startup and every 6 hours, matches `ProsperoDrop*.elf`, verifies SHA-256 against the GitHub release digest, saves to `/data/prosperodrop/update/ProsperoDrop.elf`, and hands over via `elfldr` (port `9021`).
- **Diagnostics:** clicking **Diagnostics** in the footer copies scrubbed diagnostics and logs locally without uploading anything. Query strings and TorBox keys are stripped.
- **Log file:** stored at `/data/prosperodrop/prosperodrop.txt` and viewable under the Log tab.

---

## Support

If ProsperoDrop PS5 saves you time and you'd like to support ongoing updates:

- **Pix (Brazil):** [livepix.gg/g8faelz](https://livepix.gg/g8faelz)
- **International (Card / PayPal):** [ko-fi.com/g8faelz](https://ko-fi.com/g8faelz)

Please also consider supporting the original creator of *PS5 Download Manager*, **jpemendonca**.

---

## Building

Fetch the extraction libraries once with `bash tools/get-deps.sh`. In Linux/WSL with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) in `/opt/ps5-payload-sdk`:

```bash
make test
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk && make
```

To preview the web dashboard on a PC without a PS5:

```bash
python tools/mock_server.py
```

Then open `http://localhost:8135` (or `http://127.0.0.1:8135` for the TV layout).

---

## Credits

- [**PS5 Download Manager**](https://github.com/jpemendonca/PS5-Download-Manager) by **jpemendonca** — the original project this fork is built upon.
- **PS5 `14.x` Jailbreak Community** — **BreadJS** ([elnino](https://github.com/BreadJS/elnino)), **amrly02** ([elnino-autoloader](https://github.com/amrly02/elnino-autoloader/releases)), **eymenhuda** ([elnino-autoloader](https://github.com/eymenhuda/elnino-autoloader/releases) & [kstuff-ng-fastrace](https://github.com/eymenhuda/kstuff-ng-fastrace)), and **ItsJokerZz** ([nexHEN](https://github.com/ItsJokerZz/nexHEN/releases)).
- [**ProsperoMgr**](https://github.com/notmaj0r/ProsperoMgr) by **notmaj0r** — reference for file management, GitHub updates, and package review UX.
- [**OmniPad CE**](https://github.com/jpemendonca/OmniPad-CE) and **BlueBird** — original payload shell, logging, notifications, and tile setup.
- [**ps5-payload-sdk**](https://github.com/ps5-payload-dev/sdk) — PS5 firmware `14.00`–`14.42` toolchain support.
- [libarchive](https://github.com/libarchive/libarchive), [mbedTLS](https://github.com/Mbed-TLS/mbedtls), [zlib](https://github.com/madler/zlib), [XZ Utils](https://github.com/tukaani-project/xz), [zstd](https://github.com/facebook/zstd), and Mozilla root certificates.

---

## License

Licensed under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Third-party notices are listed in [`docs/THIRD_PARTY.md`](docs/THIRD_PARTY.md).
