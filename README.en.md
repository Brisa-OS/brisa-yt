[🇧🇷 Português](README.md) · 🇺🇸 English

# Brisa YT

**YouTube on weak tablets.** All the heavy work happens on your own server: search, lists, thumbnails and a video that
is already the right size for the tablet's hardware decoder. The tablet receives only text, 160×90 PNG thumbnails
(~12 KB) and H.264 + AAC video at the chosen height (180p to 720p).

Part of **[Brisa OS](https://github.com/Brisa-OS/brisa-os)**, a lightweight, touch-first Linux system for old tablets.

```
tablet: "yt" app (C + cairo)                   server: brisa-yt container (Python + yt-dlp + ffmpeg)
  search / favourite channels  --- text (TSV) --->   yt-dlp: search, channel videos, history
  thumbnails                   <--- PNG 160x90 ---   resized and cached
  play (Videos app, VPU)       <--- live Matroska -- H.264 at the requested height: remux only (almost no CPU);
                                                     otherwise x264 Baseline
```

> **Disclaimer.** A personal and educational project, **not affiliated with YouTube or Google** in any way. Users
> are responsible for following the [YouTube Terms of Service](https://www.youtube.com/t/terms) and respecting
> creators' rights. Brisa YT does not store or redistribute videos: it only adapts, on the fly, the video the user
> asked to watch. Do not use it to download, republish or distribute third-party content.
> Search and extraction use [yt-dlp](https://github.com/yt-dlp/yt-dlp) (a third-party project, licensed under the
> [Unlicense](https://github.com/yt-dlp/yt-dlp/blob/master/LICENSE)) and [FFmpeg](https://ffmpeg.org/) (LGPL/GPL).

## Features

- Home with *New*, *My channels* (from your account) and *Favourites*; Videos and Channels tabs; history with
  "continue watching"; settings for quality, order, Shorts and double tap.
- **Works without an account by default.** Optionally, the server can use a cookies file of **your own** in the
  Netscape format understood by yt-dlp (`/dados/cookies.txt` in the container's data volume; see the
  [yt-dlp FAQ](https://github.com/yt-dlp/yt-dlp/wiki/FAQ#how-do-i-pass-cookies-to-yt-dlp)). Your password never
  passes through Brisa YT.
- Small HTTP API with a token (`X-YT-Token`): search, channel, favourites, thumbnail, video, status.

## Parts

| Folder | Contents |
|---|---|
| `servidor/` | Docker server (Python + yt-dlp + ffmpeg), example `docker-compose.exemplo.yml`, yt-dlp updater, Docker firewall rules |
| `cliente/` | `yt` app for the tablet (C + cairo); playback goes through the Brisa Videos app |
| `loja/` | Brisa store recipe |
| `docs/` | design notes (in Portuguese) |

Setup: copy `servidor/docker-compose.exemplo.yml` to `docker-compose.yml`, put `YT_TOKEN=<long random text>` in
`/etc/brisa-yt/yt.env` (root, 600), open TCP 8097 only between the tablet and the server, and run
`sudo docker compose up -d --build`. On the tablet: `/mnt/sd/yt.conf` with `servidor=http://SERVER_IP:8097` and
`token=`. The token lives only on the server and on the tablet's SD card, never in the repository.

## Hardware

Brisa OS was built and tested on **one specific device**. Other hardware needs adapting (the DTS, U-Boot, drivers
and touch calibration are this tablet's), but the interface, the store and the apps do not depend on it: see
[which tablets are most likely to work](https://github.com/Brisa-OS/brisa-os/blob/main/docs/en/compatibility.md) and
[how to port it](https://github.com/Brisa-OS/brisa-os/blob/main/docs/en/porting.md).

| Item | Part |
|---|---|
| Tablet | **Ainol Novo 7 Rainbow** (7"), generic **SC3076N_V02** mainboard (revision V02, 2012; used by several brands) |
| SoC | **Allwinner A13** (sun5i): single **ARM Cortex-A8** core at 1 GHz, **Mali-400 MP1** GPU (Mesa/lima) |
| PMIC | X-Powers **AXP209** |
| RAM | **512 MB** DDR3 (2× SK Hynix H5TQ2G83EFR, 16-bit bus) |
| Storage | 4 GB **Hynix H27UBG8T2BTR** NAND (MLC, used in SLC mode = ~2 GB) + microSD |
| Display | 7" RGB LCD, **800×480**, LED backlight |
| Touch | capacitive, LT70020A1 sensor with a **Silead GSL1680** controller (I2C) |
| Wi-Fi | **Realtek RTL8188EUS** (USB, 802.11n; swapped in by the author, `rtl8xxxu` driver). Original: MediaTek MT7601U |
| Battery | 3.7 V, 2300 mAh |
| Buttons | Power, Volume −/+, Home (LRADC) |
| Ports | micro-USB OTG (also used in FEL mode for flashing), microSD, DC charger, headphones |

Details, board photos and the reverse-engineering diary (in Portuguese): [`docs/01-hardware.md`](https://github.com/Brisa-OS/brisa-os/blob/main/docs/01-hardware.md).

## Authors

Created together by **Alan Grossi** and **Claude** (Anthropic) in 2026: Alan defines the product, builds and tests
the hardware and approves every release; Claude, through Claude Code, writes the code, the build scripts and the
documentation. Commits carry both names.

## License

GPL-3.0 or later.
