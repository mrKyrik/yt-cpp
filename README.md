# yt-cpp

A fast Windows terminal client and CLI wrapper for **YouTube**, **YouTube Music**, and **any `yt-dlp`-supported site** (Vimeo, Twitch, X/Twitter, SoundCloud, TikTok, direct `.mp4`/`.m3u8` links, and more).

It renders TrueColor ASCII/silhouette video directly in the console, displays high-resolution half-block (`▀`) album covers using WinHTTP + WIC + GDI, supports instant audio playback with background prefetching, includes a built-in download manager, and supports full `yt-dlp` parameter pass-through and self-updates from GitHub Releases.

---

## Quick Install (Windows PowerShell)

Install the latest standalone release binary to `%LOCALAPPDATA%\yt-cpp\bin` and add it to your User `PATH`:

```powershell
irm https://raw.githubusercontent.com/mrKyrik/yt-cpp/main/install.ps1 | iex
```

Open a new terminal and verify:

```powershell
yt-cpp -v
```

Update anytime from GitHub Releases (SHA-256 verified):

```powershell
yt-cpp -u
# or: yt-cpp --update
```

To uninstall:

```powershell
irm https://raw.githubusercontent.com/mrKyrik/yt-cpp/main/uninstall.ps1 | iex
```

---

## Features

- **Full CLI & TUI Workflow**
  - Direct playback from any YouTube URL/ID, any `yt-dlp`-supported site URL, or direct media link (`.mp4`, `.m3u8`, `.webm`, `.mp3`, etc.).
  - Direct download panel (`-d <url>`) or headless terminal download (`-d <url> -f <preset|selector> --now`).
  - Read-only version & dependency check (`-v` / `--version`) and atomic SHA-256-verified self-updater (`-u` / `--update`).
  - Full `yt-dlp` inspection compatibility (`-F`/`--list-formats`, `-j`/`--dump-json`, raw `-f` format selectors, and `-- <args...>` pass-through).
- **Multi-Site & Custom Cookie Support**
  - Pass `--cookies <path>` (Netscape format) or `--cookies-from-browser <browser[:profile]>` (e.g. `firefox`, `chrome:Profile 1`, `edge`, `brave`) for **any** platform.
  - Non-YouTube URLs bypass YouTube-specific `player_client` options automatically.
- **Two Interactive Modes**
  - **Video mode** (default): Recommended (`:ytrec`), Liked Videos (`:ytfav`), Watch Later (`:ytwatchlater`), Radio, Search, and full-screen TrueColor silhouette video playback at 30 FPS.
  - **Music mode** (`yt-cpp -m`): Personalized YouTube Music Mix interleaved with your playlists, Liked Music (`LM`), Radio (`RDAMVM`), Search, and Audio + dynamic album cover mode.
- **Persistent Google Sign-in**
  - Built-in **Google Pop-up login** using Edge, Brave, or Chrome over a pure C++ Winsock2 HTTP/WebSocket Chrome DevTools Protocol (CDP) client.
  - Stores cookies/profile in `%LOCALAPPDATA%\yt-cpp\` (auto-refreshed every 18 minutes in the background).
- **Low-Latency Playback & Prefetching**
  - Persistent Python `yt-dlp` IPC worker supporting `yt_dlp.parse_options(...)` for arbitrary flags.
  - Background prefetcher resolves track `+1` immediately and track `+2` in the final 30 seconds, prebuffering **5 seconds of PCM audio** and the **first video frame** in RAM.
  - Real-time audio engine with fade-in/out, volume/mute, and optional dynamic `libmpv-2.dll` / `mpv-2.dll` support (`ffmpeg` + Windows `waveOut` fallback).
- **Native Thumbnail & Typography Pipeline**
  - WinHTTP + WIC cover art rendering (`▀` half-blocks) and GDI anti-aliased big titles in the queue overlay.

---

## Requirements

- **OS:** Windows 10 / 11
- **Terminal:** Windows Terminal (recommended) or any VT100 console supporting 24-bit TrueColor and UTF-8
- **Runtime Tools:**
  - `python` on `PATH` with [`yt-dlp`](https://github.com/yt-dlp/yt-dlp) (`pip install -U yt-dlp`)
  - `ffmpeg` on `PATH`
  - Optional: `libmpv-2.dll` or `mpv-2.dll` for fast `libmpv` seeking
  - Optional: Microsoft Edge, Brave, or Google Chrome (for Google Pop-up sign-in)

Check your setup anytime with:

```powershell
yt-cpp --check-deps
```

---

## CLI Reference

```text
yt-cpp [OPTIONS] [URL|VIDEO_ID] [-- <extra yt-dlp args>]
```

### General
| Flag | Description |
|---|---|
| `-h`, `--help` | Show help message and examples |
| `-v`, `--version` | Show installed version, dependency versions, and latest GitHub Release (read-only) |
| `-u`, `--update` | Download, SHA-256 verify, and install the latest GitHub Release |
| `--check-deps` | Check `python`, `yt-dlp`, `ffmpeg`, `libmpv`, and Chromium availability |

### Playback & Browsing
| Flag | Description |
|---|---|
| `-m`, `--music` | Launch in YouTube Music mode |
| `--url <url\|id>` | Play any YouTube/yt-dlp URL, video ID, or direct media URL (also positional) |
| `-a`, `--audio` | Play in Audio + Cover mode (or default to audio preset with `-d`) |
| `-s`, `--search <query>` | Launch directly into search results |
| `--radio <url\|id>` | Start radio feed from a YouTube video URL/ID |

### Download & Inspection
| Flag | Description |
|---|---|
| `-d`, `--download <url\|id>` | Open the interactive download panel directly for a URL/video ID |
| `-f`, `--format <preset\|selector>` | Preset (`mp3-320`, `mp3-192`, `m4a`, `flac`, `1080p`, `720p`, `480p`, `best`) or raw `yt-dlp` format selector |
| `--now` | With `-d`, download directly in the terminal (no TUI) and exit |
| `-o`, `--output <dir>` | Output directory for downloads (default: `./downloads`) |
| `-F`, `--list-formats` | Run `yt-dlp -F` for the target URL and exit |
| `-j`, `--dump-json` | Run `yt-dlp -j` for the target URL and exit |

### Authentication & Multi-Site Pass-Through
| Flag | Description |
|---|---|
| `--cookies <path>` | Use a Netscape `cookies.txt` file for **any** platform (skips login screen) |
| `--cookies-from-browser <spec>` | Read cookies from a browser (e.g. `firefox`, `chrome`, `chrome:Profile 1`, `edge`, `brave`) |
| `--guest` | Skip login screen and start in Guest mode |
| `--proxy <url>` | Forward `--proxy` to `yt-dlp` (HTTP / SOCKS5) |
| `--referer <url>` | Forward `--referer` header to `yt-dlp` |
| `--user-agent <ua>` | Forward `--user-agent` header to `yt-dlp` |
| `--add-header <K:V>` | Add a custom HTTP header (repeatable) |
| `--limit-rate <rate>` | Forward `--limit-rate` to `yt-dlp` (e.g. `2M`, `500K`) |
| `--write-subs` | Enable subtitle download |
| `--sub-langs <langs>` | Subtitle language codes (e.g. `en,tr`) |
| `--ytdlp-arg <arg>` | Pass a raw extra argument to `yt-dlp` (repeatable) |
| `-- <args...>` | Forward all remaining arguments verbatim to `yt-dlp` |

### Examples

```powershell
# Interactive YouTube / YouTube Music
yt-cpp
yt-cpp -m

# Play a YouTube video or audio+cover directly
yt-cpp "https://youtu.be/dQw4w9WgXcQ"
yt-cpp "https://youtu.be/dQw4w9WgXcQ" -a

# Open download panel or download immediately in terminal
yt-cpp -d "https://youtu.be/dQw4w9WgXcQ"
yt-cpp -d dQw4w9WgXcQ -f mp3-320 --now -o "C:\Music"

# Non-YouTube site with custom cookies and extra yt-dlp flags
yt-cpp --cookies "C:\cookies\vimeo.txt" "https://vimeo.com/123456789"
yt-cpp --cookies-from-browser firefox "https://example.com/video" -- --proxy socks5://127.0.0.1:1080 --geo-bypass

# Inspect formats / metadata JSON (yt-dlp style)
yt-cpp -F "https://www.youtube.com/watch?v=dQw4w9WgXcQ"
yt-cpp -j "https://www.youtube.com/watch?v=dQw4w9WgXcQ"

# Check version / update
yt-cpp -v
yt-cpp -u
```

---

## Keyboard Shortcuts (TUI)

### Main Feed Browser
| Key | Action |
|---|---|
| `↑` / `↓` or `W` / `S` | Move selection |
| `Enter` | Play video (or open playlist) |
| `A` | Play audio + cover art mode |
| `D` | Open download panel |
| `I` | Open scrollable Info pop-up (full description, Channel/Album jump, Radio, Browser) |
| `G` / `4` | Start radio from selected item |
| `1` – `3` | Switch feed tabs |
| `/` / `5` | Search YouTube / YouTube Music |
| `R` | Refresh current feed (cycles mix seed in Music mode) |
| `Backspace` | Return to previous feed |
| `L` | Switch account / back to login screen |
| `Q` | Quit |

### During Playback
| Key | Action |
|---|---|
| `Space` / `K` | Pause / Resume |
| `←` / `→` | Seek `-5s` / `+5s` (accumulates rapid presses) |
| `↑` / `↓` or `+` / `-` | Volume up / down |
| `M` | Mute / Unmute |
| `V` | Toggle Video ↔ Audio+Cover mode (keeps timestamp) |
| `N` / `P` | Next / Previous track in queue |
| `G` | Load seamless radio into upcoming queue (without stopping playback) |
| `O` | Add any URL/ID or search result to queue (`Play Next` or `Append`) |
| `I` | Open scrollable Info pop-up (full description, Channel/Album jump, Browser) |
| `[` / `]` | Adjust synced lyrics offset `-0.5s` / `+0.5s` (Audio mode) |
| `L` | Toggle interactive Queue overlay (`+` inside Queue also adds a track) |
| `D` | Toggle Download panel |
| `Tab` | Show playback timeline OSD |
| `Q` / `ESC` | Stop playback and return to list |

---

## Build from Source

### CMake + MSVC (Standalone Release Binary)

```powershell
cmake -S . -B build -A x64 -DYT_CPP_STATIC_CRT=ON
cmake --build build --config Release
```

### CMake + Ninja (MinGW)

```powershell
cmake -S . -B build -G Ninja
cmake --build build
```

### `build.bat` / `make`

```powershell
.\build.bat
# or
make
```

---

## Project Structure

```text
yt-cpp/
├── .github/workflows/release.yml # Builds standalone MSVC yt-cpp.exe & SHA256SUMS on v* tags
├── install.ps1                   # One-line GitHub Release installer
├── uninstall.ps1                 # Clean uninstaller (+ optional -RemoveData)
├── CMakeLists.txt
├── Makefile
├── build.bat
├── .gitignore
├── README.md
└── src/
    ├── platform.hpp              # Ordered Win32 / Winsock2 / WinHTTP / WIC / GDI includes
    ├── app_state.hpp/.cpp        # Version, global paths, extra yt-dlp args, VideoItem model
    ├── cli.hpp/.cpp              # CLI flag parser, help text, URL/ID classifier
    ├── cli_updater.hpp/.cpp      # Dependency checker, GitHub release check, SHA-256 self-updater
    ├── utils.hpp/.cpp            # Terminal size, UTF-8 helpers, formatting, URL upgrades
    ├── net_cdp.hpp/.cpp          # Winsock2 HTTP & WebSocket client for CDP
    ├── json_cookies.hpp/.cpp     # JSON parser, Netscape cookie serializer, Chromium locator
    ├── process.hpp/.cpp          # Win32 pipe-based subprocess launcher and cleanup
    ├── winhttp_wic.hpp/.cpp      # WinHTTP pool, WIC decoder/scaler, GDI big text, ThumbManager
    ├── auth.hpp/.cpp             # Pop-up Google login flow and background cookie refresher
    ├── ytdlp_worker.hpp/.cpp     # Persistent Python yt-dlp worker (fetch/meta/resolve + extra args)
    ├── prefetch.hpp/.cpp         # Background +1/+2 prefetch and 5s PCM/first-frame RAM cache
    ├── audio.hpp/.cpp            # Duration parser, dynamic libmpv loader, waveOut PCM player
    ├── input_hud.hpp/.cpp        # Input polling, adaptive 3-tier OSD, animated loading screen
    ├── lyrics_info.hpp/.cpp      # LRCLIB + YT Captions lyrics engine & minimal metrics card
    ├── overlays.hpp/.cpp         # Scrollable [I] Info overlay, Add-to-Queue pop-up, toast banners
    ├── queue.hpp/.cpp            # PlaybackContext, QueueUiState, interactive queue overlay
    ├── downloader.hpp/.cpp       # Download presets, background worker, CLI --now mode, panel UI
    ├── player.hpp/.cpp           # TrueColor silhouette video player and audio+cover player
    ├── tui.hpp/.cpp              # Keyboard helpers, login screen, preview panel, async feed task
    └── main.cpp                  # CLI dispatch, direct playback/download, main event loop
```
