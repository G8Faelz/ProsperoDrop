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
  <a href="https://github.com/G8Faelz/ProsperoDrop/releases/latest"><strong>Download Latest Release (<code>ProsperoDrop-PS5-v2.2.0.elf</code>)</strong></a> ·
  <a href="#step-by-step-installation--setup">Installation Guide</a> ·
  <a href="#tested-environment--jailbreak-stack-ps5-1442">Tested Environment</a> ·
  <a href="#support">Support</a>
</p>

> **GPL-3.0 Fork Notice:** ProsperoDrop PS5 is a modified fork of [PS5 Download Manager](https://github.com/jpemendonca/PS5-Download-Manager) (`v2.1.1`) by **jpemendonca**, modified and maintained by **G8Faelz** (2026) under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Please report ProsperoDrop PS5 issues on this repository — not on the upstream project.

---

## Platforms & Roadmap

| Platform | Edition | Status | Release Asset |
|---|---|---|---|
| **PlayStation 5** | **ProsperoDrop PS5** | Available now (`14.00–14.42`, live-tested on `14.42` with TorBox) | `ProsperoDrop-PS5-v2.2.0.elf` |
| **PlayStation 4** | **ProsperoDrop PS4** | Planned / coming soon | Future release |

---

## Supported Firmwares (`14.00–14.42`)

Compiled with updated [`ps5-payload-sdk`](https://github.com/ps5-payload-dev/sdk) kernel offsets covering **all released `14.x` firmwares**:

- **`14.00`, `14.10`, `14.20`, `14.22`, `14.23`, `14.40`, `14.42`** (plus earlier firmwares supported by the SDK).
- **Live hardware verified:** **`14.42`** (real downloads, TorBox auth, PKG installs, Media tab tile, and auto-deletion). Versions `14.00–14.40` share the verified SDK kernel offsets — feedback from users on those firmwares is welcome on GitHub Issues!

---

## Step-by-Step Installation & Setup

### 1. Prerequisites
- A jailbroken PlayStation 5 running firmware **`14.00–14.42`**.
- A payload loader (such as **PLDMGR / Payload Manager**, **elfldr**, or **elnino-autoloader**).
- *(For best speeds & zero hoster limits)* A **[TorBox](https://torbox.app)** account — **strongly recommended**.

### 2. Download & Launch
1. Download **`ProsperoDrop-PS5-v2.2.0.elf`** from the [latest release](https://github.com/G8Faelz/ProsperoDrop/releases/latest).
2. Send it to your PS5 using your payload loader (or copy it to your USB/PLDMGR folder) and launch it.
   - In **PLDMGR**, it displays cleanly as **`ProsperoDrop PS5`** with badge **`v2.2.0`**.
3. Wait for the PS5 notification confirming: `ProsperoDrop PS5 2.2.0 running — http://<PS5_IP>:8135`.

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

### 5. Download, Auto-Install & Auto-Delete
1. Paste your link (direct URL, supported hoster, or magnet link with TorBox). If the link is password-protected, enter the password in the optional password field right under **Use TorBox**.
2. Choose your destination folder (e.g., `/data/homebrew` or an external drive).
3. Press **Download**.
   - On the TV, the page automatically scrolls to **Downloads**.
   - When a `.pkg` finishes, **Auto-install PKG after download (3s)** starts a 3-second countdown and automatically installs it (press **Later** to cancel).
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

### Live PS5 14.42 Validation Highlights

- Boot, Media tab tile registration (`PDRP00001`), and embedded HTTPS root store (`121` roots loaded).
- **TorBox** `tor.box/link` device linking, default routing, password-protected hoster links, and automatic waiting for cached download links before transferring to the PS5.
- Multi-connection **TorBox** CDN downloads (prior to the `v2.1.5` `8–16` boost): `1.9 GB` PKG at **`82.45 MB/s`**, `4.8 GB` PKG (`Project Songbird`) at **`85.30 MB/s`**, and `34.9 GB` PKG (`ASTRO BOT`) at **`89.97 MB/s`** average with **`0` refused connections**; also verified `76.8 GB` PKG (`RESIDENT EVIL requiem`).
- Full hands-free flow on `v2.1.4`: `Project Songbird` auto-installed in `3.3 s` after download finished, confirmed completion `6 s` after `playable`, and auto-deleted cleanly `73 ms` later.
- Live GitHub **self-update** confirmed on PS5 `14.42`: `v2.1.4` detected `v2.1.5`, downloaded from `release-assets.githubusercontent.com`, verified SHA-256, handed over via `elfldr` port `9021`, and stopped cleanly in `1.5 s`.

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

- **Downloads:** up to 64 parallel connections (32 default; TorBox adaptive `8–16`), pause/resume across restarts, queue, retry, speed limit, favourite folders, saved links, and download history. Keeps the console awake while working.
- **Archives:** extracts `zip`, `rar` (RAR5 and non-solid RAR4), `7z`, `tar`, `tar.gz`, and `tar.xz`, including passwords and split parts.
- **PKGs:** scans `/data` and external drives, shows game icons and installation order (base game → update → DLC), checks console free space, installs via `sceAppInstUtilInstallByPackage`, and optionally auto-deletes the `.pkg` after confirmation.
- **File Manager:** browse, create folders, rename, copy, move, and delete inside `/data`, `/mnt/usb0`–`/mnt/usb7`, `/mnt/ext0`, and `/mnt/ext1`. Manual deletes always ask first.
- **7 Languages:** English, Portuguese, Spanish, French, German, Russian, and Japanese (follows console language with a manual selector).
- **Themes:** **Prospero** (default), Cartucho, Sky, Akira, Arcade, Neko, and Turbo.

---

## Good to know

- **No authentication on your LAN:** anyone on the same local network can open port `8135`. Use only on a trusted network.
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
