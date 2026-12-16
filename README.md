# IPTV Viewer

A native Windows IPTV player built on **libVLC** (the engine behind VLC). It browses the
~12,000 free-to-air channels collected by [iptv-org](https://github.com/iptv-org), checks which
streams actually work, and shows a **TV guide** with what's on now and next.

- **Stream scanner**: tests every stream and hides the dead ones, so the list shows only channels
  that play.
- **TV guide**: built-in listings grabber; Now/Next under the video and a full timeline grid.
- **Filters**: search, country, category, language, "Online only" and favorites.
- **Remembers everything**: filters, favorites, volume, buffer, last channel and scan results
  survive restarts and even crashes.
- **Self-contained**: one installer, no VLC, Node.js or admin rights needed.

IPTV Viewer is free. If it's useful to you, you can support its development:

[![Buy me a coffee](https://img.shields.io/badge/Buy%20me%20a%20coffee-support-FFDD00?logo=buymeacoffee&logoColor=black&style=for-the-badge)](https://buymeacoffee.com/evanmccormick)

## Download and install

1. Download **`IPTVViewer-Setup-<version>.exe`** from the
   [latest release](https://github.com/EvanMcCormick/IPTV/releases/latest).
2. Run it. It installs for your user account only, so it doesn't ask for administrator rights.
3. Windows may show **"Windows protected your PC"**, because the installer isn't code-signed.
   Click **More info → Run anyway**.

**Requirements:** 64-bit Windows 10 or 11, and an internet connection (the channel list is
downloaded on first start, then refreshed every 12 hours).

To uninstall, use **Settings › Apps › Installed apps › IPTV Viewer**. Your settings and scan
results stay in `%LOCALAPPDATA%\IPTVViewer`; delete that folder to remove them too.

## Getting started

1. **Pick some filters** at the top: for example a country and a language.
2. **Press F5** to scan. Every stream matching your filters is tested in the background
   (32 at a time); dead channels disappear as results arrive. Tick **Online only** to see just the
   channels that passed.
3. **Double-click a channel** to play it. If a stream fails or stalls, the player moves on to that
   channel's next stream by itself.
4. **Star your favorites** (click ★ or press Space). Tick **★ Favorites** to list only them.
5. **Open the TV guide** with **Ctrl+G** and click **Grab guide now**. It fetches two days of
   listings for your favorites (or, with no favorites, the online channels in the list).
   Now/Next then appears under the video and in the list's "On now" column.

Everything you change is saved immediately and restored next time.

## Features

- **Channel browser**: channels, streams, logos and guide sources from
  [iptv-org/api](https://github.com/iptv-org/api). Filter by country, category and language
  (taken from each playable stream's feed), search by name, and keep favorites.
  **File › Import playlist** adds your own M3U/M3U8 playlists, from a file or a URL.
- **Playback**: HLS, MPEG-TS, DASH, RTMP, RTSP and anything else VLC plays, with per-stream
  User-Agent and Referer. **View › Buffer** trades delay for smoothness, from 0.3 s (lowest
  delay) to 20 s (unstable connections), and applies to the playing stream immediately.
  **Full screen** with F11, Alt+Enter, the Fullscreen button or a double-click on the video. To leave it,
  press Esc, or move the mouse to the top of the screen and click **Exit full screen**; right-click the
  video for the same option plus Mute, Next stream and Stop.
- **Scanner**: HLS streams are checked down to the first video segment, so a playlist that loads
  but whose video 404s counts as dead. Geo-block and HTML error pages are detected too. Results
  are kept for 24 hours (**Scan › Rescan stale results** refreshes older ones) and saved as they
  arrive. **Scan › Hide unreachable** controls whether dead channels are listed.
- **TV guide**: bundles the [iptv-org/epg](https://github.com/iptv-org/epg) grabber with a
  portable Node.js. Grabs re-run automatically every 12 hours while the app is open. The guide
  window shows a timeline with a now-line; hover a programme for its description, double-click
  to watch. **Guide › Extra XMLTV sources** merges in other guides (`.xml` or `.xml.gz`, URL or
  file).

## Keyboard shortcuts

| Key | Action |
|---|---|
| Enter / double-click | Play channel |
| Space / click ★ | Toggle favorite |
| F5 | Scan channels matching the filters (including ones hidden by Online only) |
| Ctrl+G | TV guide |
| F11 or Alt+Enter / Esc | Full screen / leave full screen |
| Right-click the video | Full screen, Mute, Next stream, Stop |
| Ctrl+F | Search |
| Ctrl+N | Next stream for this channel |
| Ctrl+M / Ctrl+S | Mute / stop |
| Ctrl+O | Import a playlist file |

## Troubleshooting

- **A channel won't play.** Many iptv-org streams are geo-blocked or short-lived. Try **Next
  stream** (Ctrl+N), rescan with F5, or raise **View › Buffer** on a slow connection.
- **The guide is empty for a channel.** Not every channel has a listings source in iptv-org; the
  info strip says "No guide source for this channel" when that's the case. Some listing sites
  also rate-limit the grabber: the guide log then shows one line such as
  `! 213× programtv.onet.pl: HTTP 429 Too Many Requests`. The listings still load; only extra
  details such as descriptions may be missing.
- **Logs and crash reports** are in `%LOCALAPPDATA%\IPTVViewer` (`app.log`, `*.dmp`);
  **File › Open data folder** opens it.

## Building from source

Requirements: Visual Studio 2026 (IDE or Build Tools) with the C++ workload and CMake,
PowerShell 7, and git.

```powershell
scripts\fetch-deps.ps1     # VLC 3.0.24 SDK + runtime, nlohmann/json, miniz, Node.js LTS, iptv-org/epg
scripts\package.ps1        # build, run tests, stage files, make dist\IPTVViewer-Setup-<version>.exe
```

For development: `cmake --preset vs`, `cmake --build --preset release`, `ctest --preset release`.
The app runs from `build\Release\IPTVViewer.exe`.

```
src/core   util, http (WinHTTP + watchdog), catalog (iptv-org JSON + M3U), scanner, epg (XMLTV + grabber), settings
src/app    Win32 UI: main window, guide window, libVLC player
tests      core tests with an in-process loopback HTTP fixture server
installer  Inno Setup script (per-user install, no admin)
docs       design notes
```

## Credits and licenses

IPTV Viewer's own source code is released under the [MIT License](LICENSE). It uses:

- [libVLC](https://www.videolan.org/vlc/libvlc.html) 3.0.24, VideoLAN, LGPL-2.1, loaded dynamically.
- [iptv-org](https://github.com/iptv-org) channel data and EPG grabber: public domain (Unlicense).
- [Node.js](https://nodejs.org) (MIT), [nlohmann/json](https://github.com/nlohmann/json) (MIT),
  [miniz](https://github.com/richgel999/miniz) (MIT).

The license texts for IPTV Viewer and every bundled component are installed in the `licenses` folder
of the install directory.

## Support

If IPTV Viewer saves you time, [buy me a coffee](https://buymeacoffee.com/evanmccormick).
Bug reports and ideas are welcome in [Issues](https://github.com/EvanMcCormick/IPTV/issues).

## Disclaimer

IPTV Viewer hosts no streams. It plays publicly listed links collected by iptv-org; whether a
stream works, and whether it's legal to watch where you are, varies by region and broadcaster.
