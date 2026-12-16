# IPTV Viewer

A native Windows IPTV player (C++20 / Win32) built on **libVLC**, fed by the
[iptv-org](https://github.com/iptv-org) catalog, with a **TV guide** and a **stream scanner**
that hides channels whose streams are unreachable.

## Features

- **Channel browser**: ~10k channels from `iptv-org/api` (channels, streams, logos, guides),
  with search, country, category and language filters, "Online only", favorites (★), and M3U/M3U8
  import (file or URL). Languages come from iptv-org's feed data, per playable stream; imported
  playlists can supply them with `tvg-language`.
- **Playback via libVLC 3**: HLS, MPEG-TS, DASH, RTMP and so on. Per-stream User-Agent and Referer.
  When a stream fails or stalls, it switches to the channel's next stream automatically.
  View › Buffer sets how much to buffer, from 0.3 s (lowest delay) to 20 s (unstable connections),
  and applies to the playing stream immediately. Fullscreen with F11 or a double-click.
- **Remembers everything**: filters, Online only, favorites, buffer, volume and the last channel are
  saved as soon as they change, and scan results every few seconds while a scan runs. A crash or
  forced close loses almost nothing, and the next start opens exactly where you left off.
- **Scanner**: probes each stream with 32 parallel workers and gives up after 6 s. HLS is checked down to
  the first media segment, so "playlist loads but segments 404" counts as dead. Geo-block and HTML
  pages are detected too. Results are cached for 24 h, and unreachable channels are hidden
  (Scan › Hide unreachable).
- **TV guide**: bundles the [iptv-org/epg](https://github.com/iptv-org/epg) grabber with a portable
  Node.js. It grabs listings for your favorites (or the online channels listed) and shows
  Now/Next under the video, plus a full timeline grid (Ctrl+G). You can merge in extra XMLTV sources
  (`.xml` / `.xml.gz`, URL or file) under Guide › Extra XMLTV sources.

## Shortcuts

| Key | Action |
|---|---|
| Enter / double-click | Play channel |
| Space / click ★ | Toggle favorite |
| F5 | Scan channels matching the filters (including ones hidden by Online only) |
| Ctrl+G | TV guide |
| F11 / Esc | Fullscreen / exit fullscreen |
| Ctrl+F | Search |
| Ctrl+N | Next stream for this channel |
| Ctrl+M / Ctrl+S | Mute / stop |

## Build

Requirements: Visual Studio 2026 (Build Tools or IDE) with C++ and CMake, PowerShell 7, git.

```powershell
scripts\fetch-deps.ps1     # VLC 3.0.24 SDK+runtime, nlohmann/json, miniz, Node LTS, iptv-org/epg
scripts\package.ps1        # build, run tests, stage, make dist\IPTVViewer-Setup-1.0.0.exe
```

For development: `cmake --preset vs`, `cmake --build --preset release`, `ctest --preset release`.

## Layout

```
src/core   util, http (WinHTTP + watchdog), catalog (iptv-org JSON + M3U), scanner, epg (XMLTV + grabber), settings
src/app    Win32 UI: main window, guide window, libVLC player
tests      core tests with an in-process loopback HTTP fixture server
installer  Inno Setup script (per-user install, no admin)
```

User data lives in `%LOCALAPPDATA%\IPTVViewer` (catalog cache, `scan.json`, `guide.xml`,
`settings.json`, `app.log`, crash dumps).

## Notes

Streams are third-party links collected by iptv-org; availability and legality vary by region.
libVLC is LGPL-2.1 and loaded dynamically. The iptv-org data and grabber are public domain.
