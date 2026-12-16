# IPTV Viewer — Design

Date: 2026-12-15

A standalone, installable Windows IPTV viewer built in C++20 / Win32 on libVLC, fed by
the iptv-org catalog, with a TV guide (EPG) and a scanner that hides unreachable streams.

## Stack

- C++20, Win32 API + Common Controls, MSVC, CMake (VS 2026 bundled).
- libVLC 3.0.x (official win64 SDK headers + import lib, runtime DLLs + plugins).
- nlohmann/json (single header). XmlLite (Windows built-in, streaming) for XMLTV.
- WinHTTP for all HTTP.
- Inno Setup installer.
- Bundled portable Node LTS + iptv-org/epg grabber (pinned commit, `npm ci` at package time).

## Modules

| Module    | Responsibility |
|-----------|----------------|
| Http      | WinHTTP GET to memory/file, gzip, timeouts, per-request UA/Referer, redirects, cancellation |
| Catalog   | Fetch + cache iptv-org API JSON (channels, feeds, streams, logos, guides, countries, categories, blocklist); join to Channel→Streams; drop blocklisted/NSFW; M3U import |
| Scanner   | Worker pool (default 32) probing streams; Online/Offline/Unknown + latency + reason; persisted `scan.json` |
| Epg       | Streaming XMLTV parse (.xml/.gz); programmes per channel; binary cache; grabber runner |
| Player    | libVLC instance/player in a child HWND; volume, mute, fullscreen; error events → failover |
| UI        | Main window: filter bar, virtual ListView, video pane, Now/Next strip, status bar; Guide window |

Data dir: `%LOCALAPPDATA%\IPTVViewer\` (catalog cache, scan.json, guide.xml, epg cache, settings, app.log).

## Scanner

Probe per stream, honoring stream `user_agent` / `referrer`:

1. Reach: GET, 6 s timeout, follow redirects. HTTP ≥ 400 / DNS / TLS / timeout → Offline.
2. Validate first ≤ 64 KB:
   - `#EXTM3U` master → follow first variant; media playlist → GET first segment, needs 2xx + bytes.
   - MPEG-TS sync (0x47 at 188-byte stride) or other binary → Online.
   - HTML / empty → Offline (geo / captive page).
   - rtmp/rtsp/udp → Unknown (no HTTP probe).

Results keyed by URL with status, latency, checked-at, reason. Scans current filter or all;
cancellable; rows update live via PostMessage. "Hide unreachable" toggle. Results older than
24 h are stale (dimmed). Playback failure marks the stream Offline and fails over to the next stream.

## TV guide

- Bundled grabber: build `custom.channels.xml` from `guides.json` for Favorites or Online channels
  in the current filter (cap 300), picking one site per channel (prefer language match, then the
  site covering the most selected channels). Run
  `node -r @swc-node/register scripts/commands/epg/grab.ts --channels=… --output=…\guide.xml --days=2 --maxConnections=3`
  hidden; stream stdout to a log pane; cancellable; optional schedule (default 12 h while running).
  The log pane shows the grabber's status lines; Node's multi-hundred-line error dumps (for example
  HTTP 429 from rate-limited sites) are condensed to one line per site and error, with repeat counts
  at the end.
- Extra XMLTV sources (URLs/files, .gz OK) in Settings, merged.
- Parse with XmlLite; times `YYYYMMDDhhmmss ±zzzz` → UTC; drop programmes ended > 6 h ago.
- Match XMLTV channel id to iptv-org channel id (`X.us`, `X.us@Feed` falls back to base); M3U by `tvg-id`.
- UI: Now/Next strip with progress; Guide window (Ctrl+G) — channel rows, 30-min timeline, now line,
  scrolling, tooltip with description, double-click to play.

## Error handling

- Timeouts everywhere; catalog falls back to cache with a banner; empty state with Retry.
- libVLC EncounteredError / EndReached / buffering stall > 15 s → next stream → "Stream unavailable" overlay.
- Grabber missing/failed → logged, previous guide kept.
- Malformed JSON/XML entries skipped, never fatal.
- Rolling app.log; MiniDumpWriteDump on crash.
- UI thread only renders; workers post results; shutdown cancels workers (≤ 2 s).

## Testing

`tests` console exe (tiny assert harness, CTest): M3U parser, XMLTV time parsing, XMLTV
programme parser, catalog joins, scanner classification against an in-process loopback HTTP
fixture server, grabber channels.xml writer. Manual smoke: load catalog, scan a country, play,
open guide.

## Build & packaging

`scripts/fetch-deps.ps1` → VLC 3.0.x win64 7z (SDK + runtime), nlohmann/json, portable Node LTS,
iptv-org/epg at pinned commit + `npm ci`. `cmake --preset release`; `scripts/package.ps1` → Inno
Setup → `dist/IPTVViewer-Setup.exe`.

## Out of scope (v1)

Recording/DVR, catch-up/timeshift, casting, accounts, portable mode.
