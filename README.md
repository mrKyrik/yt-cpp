# yt-cpp

A fast, zero-dependency (C++ side) Windows terminal client for **YouTube** and **YouTube Music**. It renders TrueColor ASCII/silhouette video directly in the console, displays high-resolution half-block (`▀`) album covers using WinHTTP + WIC + GDI, supports instant audio playback with background prefetching, and includes a built-in download manager.

---

## Features

- **Two Modes**
  - **Video mode** (default): Recommended feed (`:ytrec`), Liked Videos (`:ytfav`), Watch Later (`:ytwatchlater`), Radio, Search, and full-screen TrueColor silhouette video playback at 30 FPS.
  - **Music mode** (`yt-cpp.exe --music` / `-m` / `music`): Personalized YouTube Music Mix interleaved with your own playlists, Liked Music (`LM`), Radio (`RDAMVM`), Search, and Audio + dynamic album cover mode.
- **Persistent Google Sign-in**
  - Built-in **Google Pop-up login** using an installed Chromium browser (Edge, Brave, or Chrome) over a pure C++ Winsock2 HTTP/WebSocket Chrome DevTools Protocol (CDP) client.
  - Automatic background headless cookie refresh every 18 minutes (stored locally in `yt_cpp_cookies.txt` and `yt_cpp_profile/`).
  - Also supports Firefox browser cookies, a manual Netscape `cookies.txt` path, or Guest mode.
- **Low-Latency Playback & Prefetching**
  - Persistent Python `yt-dlp` worker process over stdin/stdout JSON-line pipes (avoids Python startup overhead on every query).
  - Background prefetcher resolves track `+1` immediately and track `+2` in the final 30 seconds, prebuffering **5 seconds of PCM audio** and the **first video frame** in RAM for instant transitions.
  - Real-time audio engine with smooth fade-in/fade-out, live volume/mute control, and optional dynamic `libmpv-2.dll` / `mpv-2.dll` support (falls back cleanly to `ffmpeg` + Windows `waveOut`).
- **Native Thumbnail & Typography Pipeline**
  - Downloads cover art via persistent **WinHTTP**, decodes/scales via **WIC**, and renders crisp half-block (`▀`) graphics in the terminal (zero extra `ffmpeg` subprocesses for covers).
  - Renders oversized anti-aliased track titles with **GDI** on high-resolution terminals inside the queue overlay.
- **Interactive Queue & Adaptive OSD**
  - 3-tier dynamically scaled volume bar, playback timeline, and animated `±5s` seek indicators.
  - Queue overlay (`L`) with track jumping, deletion, and reordering (`T` or `Shift+↑/↓`).
- **Background Downloader**
  - Press `D` from the main list or during playback to queue downloads into `downloads/`.
  - Presets: MP3 320 kbps, MP3 192 kbps, M4A/AAC, FLAC, 1080p MP4, 720p MP4, 480p MP4, and Best Available MP4.

---

## Requirements

- **OS:** Windows 10 / 11 (uses Winsock2, WinHTTP, WIC, GDI, `waveOut`, and VT100 console sequences)
- **Terminal:** Windows Terminal (recommended) or any console supporting 24-bit TrueColor, UTF-8, and synchronized output (`?2026h`/`?2026l`)
- **Compiler:** MinGW-w64 `g++` (C++17) or MSVC (Visual Studio 2019+)
- **Runtime Tools:**
  - `python` on `PATH` with [`yt-dlp`](https://github.com/yt-dlp/yt-dlp) installed (`pip install yt-dlp`)
  - `ffmpeg` on `PATH` (for video/audio decoding and download conversion)
  - Optional: `libmpv-2.dll` or `mpv-2.dll` in the working directory or `PATH` for fast `libmpv` seeking
  - Optional: Microsoft Edge, Brave, or Google Chrome (for Google Pop-up sign-in)

---

## Build

### Option 1: CMake (Ninja / MinGW / MSVC)

```powershell
cmake -B build -G Ninja
cmake --build build
```

The executable is placed at `build/yt-cpp.exe`.

### Option 2: `build.bat` (MinGW `g++`)

```powershell
.\build.bat
```

### Option 3: `make` (MSYS2 / MinGW)

```bash
make
```

---

## Usage

```powershell
# Video mode
.\yt-cpp.exe

# Music mode
.\yt-cpp.exe --music
# (also accepts -m or music)
```

> **Note:** On first Google Pop-up sign-in, `yt-cpp` creates `yt_cpp_cookies.txt` and `yt_cpp_profile/` in the current working directory. Both are listed in `.gitignore` so personal credentials are never committed.

---

## Keyboard Shortcuts

### Main Feed Browser
| Key | Action |
|---|---|
| `↑` / `↓` or `W` / `S` | Move selection |
| `Enter` | Play video (or open playlist) |
| `A` | Play audio + cover art mode |
| `D` | Open download panel |
| `G` / `4` | Start radio from selected item |
| `1` – `3` | Switch feed tabs |
| `/` / `5` | Search YouTube / YouTube Music |
| `R` | Refresh current feed (cycles mix seed in Music mode) |
| `Backspace` | Return to previous feed |
| `L` | Switch account / back to login screen |
| `Q` | Quit |

### During Playback (Video & Audio Modes)
| Key | Action |
|---|---|
| `Space` / `K` | Pause / Resume |
| `←` / `→` | Seek `-5s` / `+5s` (accumulates rapid presses) |
| `↑` / `↓` or `+` / `-` | Volume up / down |
| `M` | Mute / Unmute |
| `V` | Toggle Video ↔ Audio+Cover mode (keeps timestamp) |
| `N` / `P` | Next / Previous track in queue |
| `G` | Start radio from current track |
| `L` | Toggle interactive Queue overlay |
| `D` | Toggle Download panel |
| `Tab` / `I` | Show playback timeline OSD |
| `Q` / `ESC` | Stop playback and return to list |

### Queue Overlay (`L`)
| Key | Action |
|---|---|
| `↑` / `↓` or `W` / `S` | Navigate queue |
| `Enter` | Jump to selected track |
| `T` | Toggle Move mode (`↑`/`↓` moves track, `T`/`Enter` drops) |
| `Shift+↑` / `Shift+↓` | Move selected track immediately |
| `X` / `Del` / `Backspace` | Remove selected track from queue |
| `L` / `ESC` | Close queue overlay |

---

## Project Structure

```text
yt-cpp/
├── CMakeLists.txt
├── Makefile
├── build.bat
├── .gitignore
├── README.md
└── src/
    ├── platform.hpp        # Ordered Win32 / Winsock2 / WinHTTP / WIC / GDI includes
    ├── app_state.hpp/.cpp  # Shared globals, constants, console handler, VideoItem model
    ├── utils.hpp/.cpp      # Terminal size, UTF-8 helpers, formatting, URL upgrades
    ├── net_cdp.hpp/.cpp    # Winsock2 HTTP & WebSocket client for Chrome DevTools Protocol
    ├── json_cookies.hpp/.cpp # JSON parser, Netscape cookie serializer, Chromium locator
    ├── process.hpp/.cpp    # Win32 pipe-based subprocess launcher and cleanup
    ├── winhttp_wic.hpp/.cpp # WinHTTP pool, WIC decoder/scaler, GDI big text, ThumbManager
    ├── auth.hpp/.cpp       # Pop-up Google login flow and background cookie refresher
    ├── ytdlp_worker.hpp/.cpp # Persistent Python yt-dlp IPC worker, feeds & stream resolver
    ├── prefetch.hpp/.cpp   # Background +1/+2 prefetch and 5s PCM/first-frame RAM cache
    ├── audio.hpp/.cpp      # Duration parser, dynamic libmpv loader, waveOut PCM player
    ├── input_hud.hpp/.cpp  # Input polling, adaptive 3-tier OSD, animated loading screen
    ├── queue.hpp/.cpp      # PlaybackContext, QueueUiState, interactive queue overlay
    ├── downloader.hpp/.cpp # Download presets, background worker thread, download panel
    ├── player.hpp/.cpp     # TrueColor silhouette video player and audio+cover player
    ├── tui.hpp/.cpp        # Keyboard helpers, login screen, preview panel, async feed task
    └── main.cpp            # Entry point, CLI flags, main event loop, clean shutdown
```

---

## Architecture Overview

```text
main.cpp
 ├── auth / net_cdp / json_cookies  ──▶ Chromium (CDP) ──▶ yt_cpp_cookies.txt
 ├── ytdlp_worker (pipe IPC)        ──▶ python -u yt_cpp_worker.py (yt_dlp)
 ├── winhttp_wic                    ──▶ WinHTTP ──▶ WIC ──▶ Half-Block (▀) cache
 ├── prefetch                       ──▶ ffmpeg (5s PCM + first RGB frame in RAM)
 ├── player / audio                 ──▶ libmpv (optional) or ffmpeg + waveOut
 └── downloader                     ──▶ python -m yt_dlp ──▶ downloads/
```

---

## Notes

- This project is intended for personal terminal playback on Windows.
- `yt_cpp_cookies.txt`, `yt_cpp_profile/`, and `downloads/` are excluded by `.gitignore` — always double-check `git status` before pushing.
- If you previously used older single-file builds (`yt_siluet_v3.cpp`), remove the duplicate `AsyncResolveState` / `read_exact_interruptible` definitions that existed there — they have already been cleaned up in this modular codebase.
