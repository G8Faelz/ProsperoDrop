<p align="center">
  <img src="docs/images/banner.png" alt="ProsperoDrop PS5" width="100%">
</p>

<p align="center">
  <a href="https://github.com/G8Faelz/ProsperoDrop/releases/latest"><img src="https://img.shields.io/github/v/release/G8Faelz/ProsperoDrop?style=flat-square&color=0ea5e9&label=Release" alt="Latest Release"></a>
  <img src="https://img.shields.io/badge/PS5_Firmware-14.00--14.42-2563eb?style=flat-square" alt="PS5 Firmware 14.00-14.42">
  <img src="https://img.shields.io/badge/PS4_Edition-Planned-64748b?style=flat-square" alt="PS4 Edition Planned">
  <img src="https://img.shields.io/badge/TorBox-Device_Link_%26_WebDL-818cf8?style=flat-square" alt="TorBox Support">
  <img src="https://img.shields.io/badge/Languages-7-38bdf8?style=flat-square" alt="7 Languages">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--or--later-34d399?style=flat-square" alt="GPL-3.0-or-later"></a>
</p>

<p align="center">
  A fast, multi-connection download manager, TorBox client, archive extractor, file manager, and PKG installer for jailbroken PlayStation 5 consoles — built and tested for <strong>PS5 firmware 14.00–14.42</strong>.
</p>

<p align="center">
  <a href="https://github.com/G8Faelz/ProsperoDrop/releases/latest"><strong>Download Latest Release (<code>ProsperoDrop-PS5-v2.1.4.elf</code>)</strong></a> ·
  <a href="#tested-environment--jailbreak-stack-ps5-1442">Tested Environment</a> ·
  <a href="#how-to-use-it">How to Use</a> ·
  <a href="#support">Support</a>
</p>

> **GPL-3.0 Fork Notice:** ProsperoDrop PS5 is a modified fork of [PS5 Download Manager](https://github.com/jpemendonca/PS5-Download-Manager) (`v2.1.1`) by **jpemendonca**, modified and maintained by **G8Faelz** (2026) under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Please report ProsperoDrop PS5 issues on this repository — not on the upstream project.

---

## Platforms & Roadmap

| Platform | Edition | Status | Release Asset |
|---|---|---|---|
| **PlayStation 5** | **ProsperoDrop PS5** | Available now (`14.00–14.42`, tested live on `14.42` with TorBox) | `ProsperoDrop-PS5-v2.1.4.elf` |
| **PlayStation 4** | **ProsperoDrop PS4** | Planned / coming soon | Future release |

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

- Boot, Media tab tile registration, and embedded HTTPS root store (`121` roots loaded).
- **TorBox** account linking via `tor.box/link`, default TorBox routing, password-protected hoster links, and automatic waiting for cached download links before transferring to the PS5.
- Multi-connection **TorBox** CDN downloads: `1.9 GB` PKG at **`82.45 MB/s`** average and `34.9 GB` PKG (`ASTRO BOT`) at **`89.97 MB/s`** average with **`0` refused connections**.
- PKG installation via `sceAppInstUtilInstallByPackage` with fast completion (`6 s` after `playable`) and automatic post-install deletion of the `34.9 GB` `.pkg` file.

---

## What's new over upstream `v2.1.1` (included in `v2.1.4`)

- **PS5 Firmware 14.00–14.42 support:** rebuilt with updated `ps5-payload-sdk` (`crt1.o` through `14.42`), audited and running live on PS5 `14.42`.
- **Versioned release filenames:** every release ELF includes the platform and version (`ProsperoDrop-PS5-v<version>.elf`, e.g., **`ProsperoDrop-PS5-v2.1.4.elf`**) so you always know which version you have and Payload Manager (`PLDMGR`) displays **`ProsperoDrop PS5`** with a clean **`v2.1.4`** badge. Self-update supports versioned filenames automatically.
- **Upgraded TorBox integration:**
  - Quick account linking via **`tor.box/link`** device code (in addition to manual API key entry).
  - Optional **default TorBox routing** for pasted links.
  - Optional **password field** for password-protected hoster links.
  - Hoster mirror normalization (`1Fichier`, `VikingFile`, `PixelDrain`) and a one-click **direct-download fallback** for unsupported hosters.
  - Reliable two-stage handoff: waits until TorBox reports a ready cached download link before starting the PS5 download, showing Stage 1 (TorBox) and Stage 2 (PS5) progress clearly.
- **Automated PKG installation flow (ON by default):**
  - **Auto-install PKG after download (3s)** and **Auto-delete PKG after installation** are **enabled out of the box** so you can paste a link and walk away (download → 3s countdown → install → clean-up).
  - You can disable either option anytime from the **Settings** button in the header (or uncheck delete-after in the manual install prompt), and your preference is saved across restarts.
  - Automatically switches to the **Install PKG** tab to show installation progress, with faster completion confirmation (`5 s` playable check instead of `30 s`).
  - Post-install modal offers to delete the `.pkg` file whenever auto-delete is disabled.
- **Dynamic TV experience & fresh identity:**
  - Auto-scrolls the TV browser directly to active **Downloads** or **Extractions** when jobs start from phone, PC, or TV.
  - New **Prospero** default theme (midnight obsidian, electric cyan/cobalt, rounded glass download cards, luminous progress bars) plus all classic themes.
  - Custom app icon (`512x512`) and isolated Media tab tile (`PDRP00001`), web port **`8135`**, and state directory **`/data/prosperodrop`** (can live alongside the original app).
  - Self-updates point to `G8Faelz/ProsperoDrop` releases with SHA-256 verification.
  - Privacy-first **Diagnostics** button: copies scrubbed diagnostics and log locally to your clipboard (never auto-sends to any external server) with a link/QR to open an issue on GitHub.

---

## How to use it

1. Download **`ProsperoDrop-PS5-v2.1.4.elf`** (format `ProsperoDrop-PS5-v<version>.elf`) from the [latest release](https://github.com/G8Faelz/ProsperoDrop/releases/latest).
2. Send it to your PS5 with your payload loader and launch it. A notification shows the address (`http://<PS5_IP>:8135`).
3. Open **ProsperoDrop PS5** from the Media tab tile, or open `http://<PS5_IP>:8135` on your phone or PC. On the TV, scan the QR code to paste links easily.
4. Paste a link (direct URL, supported hoster, or magnet link with TorBox), pick a destination folder, and press **Download**.
5. By default, **Auto-install PKG after download (3s)** and **Auto-delete PKG after installation** are already **ON** (you can toggle them off anytime via **Settings** in the header).
6. Manage files, extract archives, and install PKGs straight from the dashboard.

---

## Features

- **Downloads:** up to 64 parallel connections (32 default; TorBox capped cleanly), pause/resume across restarts, queue, retry, speed limit, favourite folders, saved links, and download history. Keeps the console awake while working.
- **Archives:** extracts `zip`, `rar` (RAR5 and non-solid RAR4), `7z`, `tar`, `tar.gz`, and `tar.xz`, including passwords and split parts.
- **PKGs:** scans `/data` and external drives, shows game icons and installation order (base game → update → DLC), checks console free space, installs via `sceAppInstUtilInstallByPackage`, and optionally auto-deletes the `.pkg` after confirmation.
- **File Manager:** browse, create folders, rename, copy, move, and delete inside `/data`, `/mnt/usb0`–`/mnt/usb7`, `/mnt/ext0`, and `/mnt/ext1`. Manual deletes always ask first.
- **TorBox:** connect with `tor.box/link` or API key to accelerate magnet and supported hoster links. Your key stays on the console and is sent only to `api.torbox.app`.
- **7 Languages:** English, Portuguese, Spanish, French, German, Russian, and Japanese (follows console language with a manual selector).
- **Themes:** **Prospero** (default), Cartucho, Sky, Akira, Arcade, Neko, and Turbo.

---

## Good to know

- **No authentication on your LAN:** anyone on the same local network can open port `8135`. Use only on a trusted network.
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
