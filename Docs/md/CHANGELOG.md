# Changelog

**English** · [中文](CHANGELOG_zh.md)

## v0.2.2

### 🤨 What's Changed

#### ✨ Added

- Added `1 Beat` to `Timeline Sync` for high-precision synchronization. The slider now has 8 options (`1 s`–`5 s`, `1 Beat`, `4 Beats`, and `8 Beats`), with `4 Beats` still the default. `1 Beat` follows each beat on VirtualDJ's beatgrid, with a minimum interval of 200 ms. More frequent updates may reduce stability. The minimum interval for `4 Beats` and `8 Beats` remains 1 second.

> Check `Timeline Sync` after upgrading. Your saved slider position may now select a different option.

## v0.2.1

### 🤨 What's Changed

#### ✨ Added

- Added the `Timeline Sync` slider with 7 options (`1 s`–`5 s`, `4 Beats` and `8 Beats`; default `4 Beats`) to periodically resynchronize playback progress while playing. Beat modes follow VirtualDJ's live beatgrid within a 1–10 s range (falling back to 5 s when unavailable), helping receivers such as Wallpaper Engine resync automatically when switching or reloading mid-track.

#### ⚡ Improved

- Improved `SMTC.log` readability and diagnostics: added a startup session banner and configuration snapshot, enriched session and timeline clear logs, and changed progress logs to emit only on actual timeline updates with readable timestamps, drift, trigger reasons and beat position.

## v0.2.0

### 🤨 What's Changed

#### ✨ Added

- Replaced the settings interface with XML and added a dockable 220 × 360 custom settings panel.
- Added a TARGET Deck number showing the Deck actually published to SMTC.
- Added the Current source. It selects from Decks 1-4 using audible state and an adjustable volume threshold.
- Added Use Cover Cache. When enabled, local tracks without an embedded cover can retrieve a cover from VirtualDJ's `Cache/Covers` directory.
- Added Publish Together. When enabled, it waits up to 5 seconds and publishes metadata with its cover. When disabled, metadata is published immediately and the cover is added when ready.
- Added automatic resizing for oversized covers.
- Added a dated `SMTC Target History` folder beside the DLL. It records published track information and time, and automatically removes files older than 7 days.

#### ⚡ Improved

- Improved metadata recovery by retaining successful fields, retrying incomplete host queries at most once per second and revalidating track identity after multi-field reads.
- Improved Current and Sandbox handling so preview tracks do not publish a new SMTC target.

#### 🐛 Fixed

- Fixed stale text, cover and timeline remaining visible after all Decks were cleared.
- Fixed a prepared cover being lost when toggling Publish Together or when final host validation temporarily failed.
- Fixed partial metadata failures replacing already valid title, artist or album fields with incomplete values.

## v0.1.3

### 🤨 What's Changed

- Added bilingual Chinese and English comments to plugin-owned source files.

## v0.1.2

### 🤨 What's Changed

- Added playback progress sharing with two timeline formats: Original + Pitch / Adjusted. Original + Pitch is the default and shares the original timeline with the actual playback rate; Adjusted shares a speed-adjusted timeline with a playback rate of 1. Actual progress is polled continuously without republishing normal advancement. State or timeline changes trigger updates, and position drift above 100 ms triggers correction.
- Added playback position control through SMTC, preserving the playing or paused state.
- Added cover, track information, playback progress and playback position control switches. There are now five switches, arranged in this order: master enable, cover, information, progress and position control. All are enabled by default.
- Added progress log summaries approximately every 5 seconds, recording queries, publication attempts and update reasons.

## v0.1.1

### 🤨 What's Changed

- Set cover limits to 5000 × 5000 pixels and 10 MB.
- Limited online cover downloads to one redirect, with 1-second timeouts per stage and a 5-second overall download deadline.
- Added timeouts and shutdown handling for Windows asynchronous operations to prevent prolonged waits from delaying media controls or plugin shutdown.

## v0.1.0

- First public version.
- For detailed instructions, please check the [README](../../README.md).
