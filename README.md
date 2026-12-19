# ncm-smtc

[![CI](https://github.com/anfsity/ncm-smtc/actions/workflows/ci.yml/badge.svg)](https://github.com/anfsity/ncm-smtc/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/anfsity/ncm-smtc)](https://github.com/anfsity/ncm-smtc/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Non-intrusive Windows **SMTC (System Media Transport Controls)** bridge for **NetEase Cloud Music 3.x**.

Verified on NetEase Cloud Music **3.0.1 – 3.1.45** (tested on `3.0.1`, `3.1.0`, `3.1.31`, `3.1.37`, `3.1.45`; Windows x64).

---

## What It Does

NetEase Cloud Music 3.x ships a minimal built-in SMTC wrapper (`winrt_utils.dll`) with no timeline progress, no seek support, and empty album metadata. `ncm-smtc` replaces it externally without DLL hijacking or modifying the installation directory:

- **Full metadata**: title, all artists, album title, and 512×512 cover artwork.
- **Lyric-accurate timeline**: real progress, total duration, post-seek re-anchoring, and configurable latency compensation (`--timeline-offset-ms`, default `-500ms`).
- **Bidirectional controls**: Play, Pause, Next, Previous, progress-bar Seek, Shuffle, Repeat, and Playback Rate from media keys, Windows Quick Settings, and SMTC clients (e.g. Lyricify, BetterLyrics).
- **Resilient**: auto-reconnects across restarts, recovers from page reloads, and disables NetEase's built-in SMTC on connect to avoid duplicate sessions.

---

## How It Works

```text
NetEase Cloud Music 3.x (--remote-debugging-port=<port>)
  │  GET /json/list ──► orpheus://orpheus/pub/app.html
  ▼
CDP WebSocket (WinHTTP)
  ├─ Runtime.addBinding("__ncmSmtcPush")
  ├─ bootstrap.js (embedded via #embed)
  │    ├─ Native audioplayer.* hooks on an unused LegacyHacker slot (pc-new / nej)
  │    └─ React Fiber BFS ──► Redux `playing` store subscription
  └─ player.setSMTCEnable(false)
  ▼
PlayerStateMachine
  │  Reconciles inverted Redux/native play states, throttles 33Hz ticks, applies offset
  ▼
Windows SMTC (C++/WinRT headless MediaPlayer)
  └─ Reverse controls ──► player.onaction / audioplayer.seek / Redux (+ DOM fallback)
```

NetEase registers its own renderer handlers in the `websdk` slot of `LegacyHacker`; `ncm-smtc` dynamically attaches to an unused slot (`pc-new` / `nej`) or chains cleanly without overwriting existing handlers, and normalizes native event payloads to named JSON objects before crossing CDP.

---

## Download & Usage

Download `ncm-smtc-<version>-win-x64.zip` from [**GitHub Releases**](https://github.com/anfsity/ncm-smtc/releases) (standalone static binary, no VC++ Redistributable required).

### Quick Install & Uninstall (Recommended)

Extract the zip and run the bundled PowerShell script:

```powershell
# Installs ncm-smtcw.exe (background) + ncm-smtc.exe (CLI) to %LOCALAPPDATA%\ncm-smtc,
# patches NetEase shortcuts + autostart, registers ncm-smtcw.exe directly in the Windows
# Startup list (no console window or conhost wrapper), and starts it now.
# Run in an elevated PowerShell if you also want Public Desktop / All-Users Start Menu shortcuts patched.
.\install.ps1
```

Optional parameters: `.\install.ps1 -Port 19222 -TimelineOffsetMs -500` (`-NoAutostart`, `-NoStart`, `-SkipShortcuts`, `-KeepBuiltinSmtc`).

To completely uninstall and restore all NetEase shortcuts and autostart entries:

```powershell
.\uninstall.ps1
# or from the install directory:
& "$env:LOCALAPPDATA\ncm-smtc\uninstall.ps1"
```

### Manual Usage

Launch NetEase Cloud Music with `--remote-debugging-port=<port>` on any free localhost port, then run `ncm-smtc.exe`:

```powershell
& "C:\Program Files\NetEase\CloudMusic\cloudmusic.exe" --remote-debugging-port=19222
.\ncm-smtc.exe --port 19222
```

| Option | Default | Description |
| :--- | :--- | :--- |
| `-p, --port <1-65534>` | `19222` | CEF remote debugging port |
| `--timeline-offset-ms <ms>` | `-500` | SMTC timeline shift (`-5000..5000`); negative delays SMTC to match audio output |
| `--keep-builtin-smtc` | `false` | Do not disable NetEase's built-in SMTC on connect |
| `--reconnect-ms <ms>` | `2000` | Reconnect interval in ms (`100..60000`) |
| `--log-level <level>` | `info` | `debug`, `info`, `warn`, or `error` |
| `--log-file <path>` | *(none)* | Mirror UTF-8 logs to a file (auto-rotates to `.old` at 2 MiB) |
| `-v, --version` | — | Print version and exit |
| `-h, --help` | — | Show help message |

---

## Build

Requires Windows x64, **Clang 22+/23** (`clang++`, `clang-scan-deps`), **VS 2022 Build Tools** (MSVC STL + Windows SDK), and **[Pixi](https://pixi.sh)** (or CMake ≥ 3.31 + Ninja).

```powershell
pixi run test           # configure, build dev preset, run unit tests
pixi run build-release  # build standalone static-CRT build/release/ncm-smtc.exe and ncm-smtcw.exe
pixi run -e format format-check
```

Or with CMake presets directly:

```powershell
cmake --preset dev && cmake --build --preset dev && ctest --preset dev --output-on-failure
cmake --preset release && cmake --build --preset release
```

Built with C++26 Modules (`Clang`), `WinHTTP`, `C++/WinRT`, [glaze](https://github.com/stephenberry/glaze), [Boost.UT](https://github.com/boost-ext/ut), and [clice](https://github.com/clice-io/clice).

---

## License

[MIT](LICENSE)
