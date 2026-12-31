<p align="center">
  <img src="assets/banner.jpg" alt="PartyLink Banner" width="780" />
</p>

<h1 align="center">PartyLink for PS5</h1>

<p align="center">
  <strong>English</strong> · <a href="README.es.md">Español</a>
</p>

<p align="center">
  <strong>🚀 The world's FIRST native PlayStation 5 homebrew app that connects jailbroken and retail (non-jailbroken) PlayStation consoles on official PSN Voice Parties — 100% standalone on PS5, background voice in-game, without linking your PSN account to the console.</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Release-v1.1.1-0070d1?style=for-the-badge" alt="Release v1.1.1" />
  <a href="https://prosperostore.net/app/PPSA99501/"><img src="https://img.shields.io/badge/Prospero_Store-1--Click_Install-f59e0b?style=for-the-badge" alt="Prospero Store" /></a>
  <img src="https://img.shields.io/badge/Platform-PS5%20Homebrew%20(PPSA99501)-1e293b?style=for-the-badge" alt="PS5 Homebrew" />
  <img src="https://img.shields.io/badge/Voice-Opus%2048%20kHz%20WebRTC-22c55e?style=for-the-badge" alt="Opus 48 kHz" />
  <img src="https://img.shields.io/badge/Video-HD%20Clips%20960x540@60fps-38bdf8?style=for-the-badge" alt="HD Video Clips" />
  <img src="https://img.shields.io/badge/Languages-7%20(ES%2FEN%2FFR%2FDE%2FPT%2FAR%2FZH)-a855f7?style=for-the-badge" alt="7 Languages" />
  <img src="https://img.shields.io/badge/License-MIT-slate?style=for-the-badge" alt="MIT License" />
</p>

---

## Overview

**PartyLink** (`PPSA99501`) is a native PlayStation 5 homebrew application paired with an auto-launching background daemon (`partylink.elf`). It lets you join official **PlayStation Network voice parties**, chat with friends on retail PS5, PS4, or the PlayStation App, view messages and HD video clips, and keep talking **in the background while playing games** — all without signing your PSN account into the jailbroken console's system profile.

It runs **100% standalone on the PS5** (no PC required at runtime) and also serves a companion mobile/desktop web interface at `http://<PS5-IP>:8095/`.

> [!IMPORTANT]
> **What PartyLink Is (and Is NOT)**
> PartyLink is **NOT** an online multiplayer mod or PSN bypass — it does **not** allow playing online multiplayer games on a jailbroken PS5. It is strictly a standalone social & voice-party client so you can talk and chat with friends on non-jailbroken PS5, PS4, and the PlayStation App without needing Discord.

> [!WARNING]
> **Account Safety, Technical Isolation & Ban Risk Disclaimer**
> Connecting to PlayStation Network from a jailbroken console always carries inherent risk, and **nobody can guarantee a 100% ban-free experience.**
> - **How it works under the hood:** The PS5 OS itself **never** signs into PSN or links your account to the console profile, so you can keep Sony firmware update servers blocked via DNS as usual. PartyLink uses its own standalone HTTPS/WebRTC client (`mbedTLS`) talking strictly to **PlayStation App mobile endpoints** via mobile OAuth (`npsso`) — it never touches the console's system PSN stack, never sends your Console ID (`IDPS`) or firmware version, and intentionally **does not** publish outgoing Share Screen streams.
> - Using your main PSN account is strictly **at your own risk**. The author uses it personally and has had no account issues to date; if any issue ever occurs, it will be reported publicly immediately.

> [!NOTE]
> **Open-Source & Transparency**
> PartyLink is a free, non-profit community project created with AI-assisted development to learn and contribute to the PS5 homebrew scene. All source code is open for anyone to audit, build, translate, or improve.

---

## Screenshots

<p align="center">
  <img src="assets/screenshots/04_sala_de_voz.jpg" alt="Active Voice Party with Live Mic Spectrum and Per-Friend Volume" width="780" />
  <br />
  <em>Active Voice Party — live microphone spectrum, per-friend volume/mute controls, and background game-mixed audio</em>
</p>

| Social Hub (Friends & Parties) | Settings, Themes & Interactive Notifications |
| :---: | :---: |
| <img src="assets/screenshots/01_social.jpg" alt="Social Hub" width="420" /> | <img src="assets/screenshots/05_ajustes_notificacion.jpg" alt="Settings and Notifications" width="420" /> |
| **Group Chat & Shared Images** | **HD Video Clip Previews & Playback** |
| <img src="assets/screenshots/02_chats_imagenes.jpg" alt="Group Chat Images" width="420" /> | <img src="assets/screenshots/03_chats_videoclip.jpg" alt="HD Video Clip Preview" width="420" /> |

---

## Key Features

- **Native 60 FPS PS5 App (`PPSA99501`):** Full DualSense-controlled interface with smooth navigation, friend profiles (avatars, bio, PS Plus badge, trophy summary), social actions (add, accept/decline requests, remove, block), and auto-launching background daemon.
- **Background Party Voice (`48 kHz Opus` over WebRTC):**
  - Captures your DualSense/headset mic (`libSceAudioIn`) and mixes incoming party voice over active games (`libSceAudioOut` via `ScePartyDaemon`) — **voice stays connected even after you close PartyLink to play a game**.
  - Native ICE + DTLS-SRTP (`AES-128-GCM`) + Opus 48 kHz + `rtcBridge` logical E2E DataChannel for fast, stable, continuous multi-user voice calls.
  - Per-friend volume (`0–200%`) and mute persisted across sessions, microphone input gain slider, master volume, mute/deafen, and audio output routing (**Headset / Controller / TV**).
- **Real-Time Sony Push WebSocket (`np-pushpacket`):**
  - Genuine online presence (you appear online to friends on PS5 / PlayStation App) and live presence for friends on **PS5, PS4, PlayStation App, and PC**.
  - Interactive in-app PlayStation-style notifications with animated countdown bar, custom duration/sound settings, and quick actions (**Join Party** / **Reply**). System notifications appear automatically when PartyLink is in the background.
- **Messaging & Rich Media:**
  - Real-time group and DM chat, sticker packs, image viewer, voice message playback, and automatic YouTube link previews (thumbnail + title).
  - **Built-in HD Video Clip Player (`960×540 @ 60 fps` + 48 kHz AAC):** Play shared PSN gameplay clips directly on the PS5 with play/pause and timeline scrubbing, while automatically muting menu ambient music.
- **Real-Time Voice Changer, Soundboard & RNNoise:** 8 voice presets (Normal, Demon, Chipmunk, Robot, clean Walkie-Talkie, Cave, Announcer, Church) + custom profiles, 10 built-in soundboard SFX with automatic DualSense anti-feedback ducking + custom `.WAV` uploads, RNNoise noise suppression, and Noise Gate.
- **Share Screen Viewer (Work in Progress — Not Yet Supported):** Watching friends' incoming Share Screen streams is currently under development and not yet working reliably.
- **Companion Web UI (`http://<PS5-IP>:8095/`), Built-in Network Test & Optional In-App Updater:** Control parties, volume, voice FX, soundboard (including all 10 built-in `.WAV`s + custom uploads), chat, and settings from your phone or PC without leaving your game. Includes **7 languages** (`ES`, `EN`, `FR`, `DE`, `PT`, `AR` with full RTL shaping, `ZH` Simplified Chinese), **8 built-in dual-gradient themes**, a **built-in DNS/Network/elfldr diagnostic**, and optional SHA-256 verified GitHub updates.

---

## Installation Guide

### Option A — 1-Click Install via Prospero Store (Recommended)
Open **Prospero Store** on your PS5, search for **PartyLink (`PPSA99501`)**, and press **Install** (or view the catalog page at https://prosperostore.net/app/PPSA99501/).

### Requirements
- A jailbroken PlayStation 5 with **`elfldr` running on port `9021`** (required so PartyLink can auto-launch its background daemon `partylink.elf`), **FTP** (`ftpsrv` / `etaHEN`), and **Itemzflow** or **Homebrew Launcher**.
- Active internet connection on the PS5.
- **Works WITH NanoDNS / Nomadic / Al-Azif DNS Enabled (Automatic PSN DNS Bypass):** As of **`v1.1.1`**, you can **keep NanoDNS (`62.210.38.117`), Al-Azif, or any update-blocking DNS enabled** on your PS5! Whenever the PS5 system DNS sinkholes PSN mobile API domains (`0.0.0.0`, `127.0.0.1`, etc.), PartyLink automatically resolves ONLY its internal PSN API calls via UDP (`8.8.8.8` / `1.1.1.1` / `9.9.9.9`) + HTTPS DoH fallback (`8.8.8.8:443`), while keeping Sony firmware updates 100% blocked at the OS level (`UpdDNS:BLK`).
- **Activated PlayStation Network Account:** Any PSN account that has logged in **at least once** on a retail PS4 or PS5 (even if you later removed the local user from the console). *Note: Brand-new accounts created only on web/mobile cannot create or join Sony parties until they sign in once on a retail PlayStation.*

> [!IMPORTANT]
> **Firmware Compatibility:** Confirmed working on **PS5 Firmware 14.00** and **14.23** (with NanoDNS enabled!). Built with the latest `ps5-payload-sdk` including **14.40 / 14.42** offset support. If you test on another firmware, please open an Issue with your FW, `elfldr` version, and `/data/partylink/last_error.log` or `http://<PS5-IP>:8095/api/log`!

---

### Option B: Manual Installation (FTP / USB)

1. **Download the latest release**
   Go to the [Releases](https://github.com/PXVLOMUSIC/partylink-ps5/releases) page and download **`PartyLink-v1.1.1-PPSA99501.zip`**.

2. **Extract the archive**
   Unzip the file on your PC. You will get a single folder named `PPSA99501` containing:
   ```text
   PPSA99501/
   ├── eboot.bin
   ├── sce_sys/
   │   ├── icon0.png
   │   ├── pic0.png
   │   └── param.json
   └── assets/
       ├── partylink.elf
       ├── audio/
       ├── fonts/
       └── images/
   ```

3. **Copy `PPSA99501` to your PS5**
   - **Via FTP (recommended):** Connect to your PS5 with FileZilla or WinSCP (typically port `2121`) and upload the entire `PPSA99501` folder to:
     ```text
     /data/homebrew/PPSA99501
     ```
   - **Via USB:** Copy `PPSA99501` to a USB drive and copy it to `/data/homebrew/PPSA99501` using Itemzflow's file manager or PS5-Xplorer.

4. **Launch PartyLink**
   - Open **Itemzflow** (or **Homebrew Launcher**), refresh your apps if needed, and launch **PartyLink**.
   - On startup, PartyLink automatically launches its bundled background daemon (`assets/partylink.elf`). You do **not** need to send any payload manually from a PC.

---

### Option B: Standalone Background Daemon Only (Phone/PC Web UI)

If you prefer not to open the TV app and only want to manage parties from your phone or PC browser:

1. Download **`partylink.elf`** from [Releases](https://github.com/PXVLOMUSIC/partylink-ps5/releases).
2. Send it to `elfldr` on port `9021`:
   ```bash
   python scripts/deploy_ps5.py <PS5-IP> partylink.elf
   ```
3. Open `http://<PS5-IP>:8095/` in any browser on the same local network.

---

### First-Time PSN Login (`npsso` Token)

PartyLink uses Sony's standard 64-character `npsso` session cookie to authenticate via mobile OAuth. You only need to do this **once** (tokens refresh automatically in the background).

1. On your phone or PC browser, sign in at **[playstation.com](https://www.playstation.com/)**.
2. In the same browser, open:
   ```text
   https://ca.account.sony.com/api/v1/ssocookie
   ```
3. You will see a short JSON response like:
   ```json
   {"npsso":"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"}
   ```
4. Copy the 64-character value inside the quotes (without the quotes).
5. Enter your `npsso` token using either method:
   - **From your phone/PC (easiest):** Open `http://<PS5-IP>:8095/`, go to **Settings → PSN Account**, paste your `npsso`, and click **Save**.
   - **Directly on PS5:** Open **PartyLink → Settings → PSN Account** and enter the token.

Your credentials are stored **locally on your PS5 only** in `/data/partylink/config.json` (permissions `0600`) and are never sent anywhere except official Sony PSN endpoints.

> [!TIP]
> **Staying in a Party While Playing Games**
> When you exit PartyLink (returning to the PS5 Home Screen or launching a game) **without leaving the party**, your voice call stays active in the background. When you want to disconnect, open PartyLink (or `http://<PS5-IP>:8095/` on your phone) and press **Leave Party**.

---

## DualSense Controls

| Button | Action |
| --- | --- |
| **D-Pad / Left Stick** | Navigate menus, lists, and cards (hold D-Pad for fast scroll) |
| **L1 / R1** | Switch main tabs (**Friends**, **Groups**, **Active Call**, **Settings**) |
| **Cross (`X`)** | Select / Open profile / Join party / Play or Pause media |
| **Circle (`O`)** | Back / Close modal / Exit video player |
| **L2 / R2** | Seek backward / forward in the HD Video Clip player |
| **Options** | Quick refresh / context actions |

---

## Architecture

```text
┌────────────────────────────── PlayStation 5 ──────────────────────────────┐
│                                                                           │
│  PartyLink Native App (PPSA99501 — ps5-bigapp)                            │
│    ├─ 60 FPS Native UI, DualSense Controls, In-App Interactive Toasts     │
│    ├─ HD Video Clip Decoder (960×540@60fps H.264 + 48 kHz AAC)            │
│    └─ Auto-launches bundled daemon ──► assets/partylink.elf               │
│                                                                           │
│  Background Daemon (partylink.elf — ps5-payload)                          │
│    ├─ ScePartyDaemon Audio Cave (48 kHz Mic In + Game-Mixed Voice Out)    │
│    ├─ WebRTC Engine (ICE + DTLS-SRTP + Opus 48 kHz + rtcBridge E2E DC)    │
│    ├─ Sony Push WebSocket (np-pushpacket: online presence & live events)  │
│    └─ Embedded REST & Web UI Server (http://<PS5-IP>:8095/)               │
└───────────────────────────────────────────────────────────────────────────┘
```

---

## Building from Source

Requires **[ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk)** (tested on WSL2 Ubuntu 24.04).

### 1. Build the Background Daemon (`partylink.elf`)
```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
export PATH=$PS5_PAYLOAD_SDK/bin:$PATH

# Build static Opus & mbedTLS dependencies (first time only)
./scripts/build_libopus_ps5.sh
./scripts/build_mbedtls_ps5.sh

# Compile partylink.elf
cd ps5-payload
make all
```

### 2. Build the Native PS5 App (`PPSA99501`)
Copy `ps5-payload/build/partylink.elf` into `ps5-bigapp/assets/partylink.elf`, then build `ps5-bigapp/` using its `Makefile` (`ps5-bigapp/Makefile`) to generate `dist/PPSA99501/eboot.bin`.

---

## Contributing

Bug reports, pull requests, new UI translations, and code improvements are very welcome! If you run into an issue, please open a GitHub Issue with your PS5 firmware version and a short description of how to reproduce it.

---

## Acknowledgments

- **[@Ghassenmega7](https://x.com/Ghassenmega7)** — Special thanks for hands-on testing, diagnostics, and confirming **PS5 Firmware 14.23** support and the automatic **NanoDNS** PSN bypass in `v1.1.1`.

---

## License & Disclaimer

Released under the **[MIT License](LICENSE)**.

This project is intended strictly for educational and homebrew research purposes on hardware you own. It does not include any Sony proprietary SDKs or copyrighted assets. PlayStation, PS5, DualSense, and PlayStation Network are registered trademarks of Sony Interactive Entertainment Inc.
