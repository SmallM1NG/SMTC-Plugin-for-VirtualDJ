# Development

**English** · [中文](DEVELOPMENT_zh.md)

This document describes the v0.2.2 implementation. See the [FAQ](FAQ.md) for user-facing behavior and the [changelog](CHANGELOG.md) for release-level changes.

## Build requirements

The project targets Windows x64 and uses C++20. Install Visual Studio with Desktop development with C++, MSVC v145 and a Windows SDK. TagLib and zlib are linked statically and can be installed through vcpkg:

```powershell
.\vcpkg.exe install taglib:x64-windows-static
```

Set `VCPKG_ROOT` to the vcpkg root and reopen Visual Studio. The project reads `installed/x64-windows-static`; use the `TagLibRoot` property when supplying a separate build. Release uses `/MT` and Debug uses `/MTd`, so dependencies must match both the x64 architecture and the selected runtime.

Open [SMTC.vcxproj](../../Plugin/SMTC/SMTC.vcxproj), select **Release / x64**, and build the project. The DLL is written to `artifacts/x64/Release/SMTC.dll`. The required VirtualDJ SDK headers are included in the project.

## Source layout

Plugin code is stored under `Plugin/SMTC`.

| File | Responsibility |
| --- | --- |
| [SMTC.cpp](../../Plugin/SMTC/SMTC.cpp) | Plugin entry point, settings, lifecycle, VirtualDJ queries, SMTC session, media controls, timeline and target history |
| [BridgeCore.h](../../Plugin/SMTC/BridgeCore.h) | Source mapping, Current selection, polling intervals, track identity, timeline conversion and command validation |
| [Cover.h](../../Plugin/SMTC/Cover.h) / [Cover.cpp](../../Plugin/SMTC/Cover.cpp) | Asynchronous cover processing, embedded tags, VirtualDJ cover cache, main database lookup and downloads |
| [Logger.h](../../Plugin/SMTC/Logger.h) | English log formatting, synchronized writes and file-size handling |
| [UI/SMTC.xml](../../Plugin/SMTC/UI/SMTC.xml) / [UI/SMTC.png](../../Plugin/SMTC/UI/SMTC.png) | Dockable VirtualDJ settings layout and its background image |
| [SMTC.rc](../../Plugin/SMTC/SMTC.rc) / [SMTC.def](../../Plugin/SMTC/SMTC.def) | DLL version resources and exports |

`SMTC.cpp` is arranged by responsibility: process-wide helpers, the callback mailbox, plugin lifecycle and settings, VirtualDJ queries, cover coordination, timeline publication, target history, one polling iteration and finally the bridge-worker entry point. State beside the parameter fields belongs to VirtualDJ's callback thread unless it is atomic; publication, retry and history state is owned by the bridge worker. The cover worker communicates only through tickets and a single latest-result slot.

## Runtime architecture

The plugin implements VirtualDJ's Basic interface and uses the host query and command callbacks. It does not register DSP or StartStop interfaces. VirtualDJ owns parameter persistence, while the custom XML panel exposes the registered controls. Enable SMTC starts and stops the bridge without unloading the plugin.

The panel is embedded from `UI/SMTC.xml` and `UI/SMTC.png` as DLL resources. It uses VirtualDJ's `effect_button` and `effect_slider` actions, so the XML is only a presentation layer over the registered parameters. The fixed 220 × 360 layout can float or dock through `effect_dock_gui`; no separate native window or settings process is created. TARGET reads `$SMTC_PublishedDeck`, which the bridge updates only after a concrete Deck has been selected for publication. It therefore shows the actual published Deck rather than the Source setting itself.

The controls are registered in panel order: Enable SMTC, Share Cover, Share Text, Share Progress, Allow Seeking, Use Cover Cache, Publish Together, Source, Polling Interval, Volume Threshold, Timeline Mode and Timeline Sync, followed by the developer and version buttons. VirtualDJ persists their values. All switches default to enabled except Use Cover Cache; Source defaults to Current, Timeline Mode defaults to Original + Pitch and Timeline Sync defaults to 4 Beats.

The bridge thread initializes a multithreaded COM apartment, creates a hidden top-level window and obtains its SMTC instance through `ISystemMediaTransportControlsInterop::GetForWindow`. The same thread owns the window, message pump and all VirtualDJ host calls. `DisplayUpdater` publishes text and the cover, `PlaybackStatus` publishes playing or paused state, and the timeline properties expose progress and seeking.

Shutdown closes the command mailbox, signals the bridge thread, cancels cover work, removes Windows event subscriptions, closes the SMTC session and destroys the hidden window. Windows callbacks retain only the shared mailbox and session manager, not the Plugin object.

| Execution context | Owned work and state |
| --- | --- |
| VirtualDJ callback thread | Plugin lifecycle, registered parameter mirrors and UI callbacks |
| Bridge worker | Host queries and commands, SMTC session, publication state, retries and target history |
| Cover worker | Tag parsing, cover-cache reads, database scans, downloads, WIC validation and resizing |
| Windows SMTC callbacks | Enqueue immutable media-button and seek requests through the shared mailbox |

## State queries and metadata

VirtualDJ is polled at one of ten intervals from 100 to 1000 ms; the default is 100 ms. `MsgWaitForMultipleObjects` lets the bridge wait for the stop event, wake event, polling deadline and window messages at the same time. Media buttons and completed cover work wake the thread immediately.

Each read resolves the source to a concrete Deck, then queries `loaded`, `play` and `get_filepath`. Track identity includes the resolved Deck, loaded or confirmed-empty state, path and settings revision. Unchanged tracks reuse metadata instead of querying text on every poll.

On a new identity, the plugin reads `get_title_remix` first so suffixes such as Extended Mix are retained. It falls back to `get_title`, `get_filename`, and finally a Deck placeholder. It then rechecks the loaded state and path because VirtualDJ queries are not transactional. A snapshot spanning a track change is discarded.

If a title, artist or album query fails temporarily, fields already obtained are retained. The same track retries metadata at most once per second instead of once per polling interval. A new path or settings revision bypasses the old retry deadline and starts immediately.

An inconclusive source read keeps the last published card, playback state and timeline but blocks controls until the target can be verified. A confirmed empty Deck clears all published metadata and the cover.

## Sources and media commands

Deck 1-4 map directly. Left and Right resolve through `deck left get_deck` and `deck right get_deck`; Master resolves through `get_activedeck`. Queries and commands use the resolved number captured for that operation.

Current, the default source, scans Decks 1-4. An audible Deck enters the candidate queue when it meets the configured volume threshold; zero disables volume filtering. The newest admitted candidate wins, with the lower Deck number winning simultaneous admission. Once admitted, a candidate remains until its path changes or it is no longer audible. If no candidate remains but the published path is still loaded, that Deck continues supplying playback state and progress even below the threshold. Four confirmed empty Decks clear the complete SMTC card, including text, cover and timeline, while any inconclusive load query preserves the current display.

All source modes check Sandbox before reading or controlling a Deck. During preview, the bridge retains the published card, TARGET, playback state, rate and timeline anchor, rejects media requests and cancels an unpublished Publish Together candidate. It resamples the selected source after Sandbox ends.

The Windows callbacks only enqueue requests. The mailbox holds at most 32 entries. Before execution, the bridge rechecks enabled state, settings revision, track identity and, for navigation and seeking, the current Windows media session.

| Media action | VirtualDJ command |
| --- | --- |
| Play | `deck N play` |
| Pause | `deck N pause` |
| Next | `deck N load_next keepplay` |
| Previous | `deck N load_previous keepplay` |

Previous and Next follow the current VirtualDJ browser list. `keepplay` preserves playback state.

## Cover retrieval and publication

Cover processing runs on a separate worker so tag parsing and network downloads never block state polling. Each track visit starts at most one cover request. Changing track, disabling Share Cover or stopping the plugin invalidates older work by ticket and cover revision.

Local tracks first read embedded TagLib pictures, preferring Front Cover. Use Cover Cache is disabled by default. When enabled, a missing usable tag falls back to the VirtualDJ data directory's `Cache/Covers` folder. Matching uses the local filename or `Artist - Title.jpg` with the `BI-`, `IT-`, `DC-` and `URL-` prefixes.

For `netsearch://` tracks, `get_vdj_folder` locates the main `database.xml`. Streaming XML parsing matches either a Song `FilePath` or Link `NetSearch` value, then reads the Link `Cover` URL. WinHTTP permits one redirect, uses one-second resolve, connect, send and receive timeouts, and shares a five-second overall deadline. XML DTD processing is prohibited, and file size, nesting depth and scan time are bounded.

WIC validates downloaded, cached or embedded cover data. Inputs up to 20 MB are accepted for normalization. A cover already within 10,000,000 bytes and 5000 pixels on either axis keeps its original encoded bytes. When either publication limit is exceeded, WIC proportionally resizes the image and encodes it as lossless PNG, reducing the dimensions again when necessary until the result fits both limits. Images that cannot be decoded or normalized are not published.

Publish Together is enabled by default. It retains the previous card for up to five seconds and publishes the new metadata and cover in one update. A missing or timed-out cover publishes an empty thumbnail. When disabled, metadata and progress are published first and the cover is applied when ready. A prepared thumbnail that survives a transient host validation failure is reused by the next valid poll; disabling Publish Together also consumes the matching prepared thumbnail, while an identity mismatch discards it.

Cover failures are not retried periodically. Revisiting the track, re-enabling the plugin or re-enabling Share Cover creates a new attempt.

## Playback timeline and seeking

Share Progress controls timeline publication, while Allow Seeking independently controls whether receivers may request a new position. Timeline Mode selects which time base is exposed to Windows.

| Mode | Position and duration queries | SMTC PlaybackRate |
| --- | --- | --- |
| Original + Pitch | `deck N get_time 'elapsed' 'absolute'` and `deck N get_time 'total' 'absolute'` | `deck N get_pitch_value` divided by 100 |
| Adjusted | `deck N get_time 'elapsed'` and `deck N get_time 'total'` | Fixed at 1 |

Original + Pitch preserves the source media timeline and publishes the actual rate. Adjusted publishes the speed-adjusted position and duration with a rate of 1. Both modes reject reverse playback and convert VirtualDJ milliseconds to Windows 100 ns TimeSpan units.

The bridge predicts progress from the last successful anchor, a monotonic clock and the published rate. Normal advancement with drift up to 100 ms does not republish between sync intervals. Track, mode, seek range, playback state, rate or duration changes publish immediately; drift above 100 ms triggers correction. During active playback, the anchor also refreshes according to `Timeline Sync` (`1 s`–`5 s`, `1 Beat`, `4 Beats` or `8 Beats`; default `4 Beats`). Beat modes read `deck N get_beatpos` and detect 1-, 4- or 8-beat boundaries via `std::floor(beatpos / beats)` (handling negative beat positions before beat 1 uniformly), enforcing a 200 ms minimum for `1 Beat` and a 1-second minimum for `4 Beats` and `8 Beats` (throttling beat-bar periodic refreshes at > 240/480 BPM, right after a publish near a bar line, or while dragging the beatgrid, without delaying immediate state/rate/seek/drift updates), a 10-second cap, and a 5-second fallback when `get_beatpos` is unavailable or stationary. Switching mid-track from fixed-second mode to a beat mode (or recovering `get_beatpos`) seeds the anchor's beat position on the next poll so bar-aligned sync resumes on the next bar without waiting 5 seconds; fixed-second modes skip `get_beatpos` queries, and paused playback does not trigger periodic refreshes.

`PlaybackPositionChangeRequested` converts the requested position to a fraction of the published duration and queues it with the track identity and seek revision. Consecutive drag requests are coalesced. The bridge revalidates the source, track, switch state, duration and reverse state, then sends `deck N song_pos percentage%`. It does not apply PlaybackRate a second time and preserves playing or paused state.

## Target history

After a new card is successfully published, the bridge queues it for `SMTC Target History` beside the DLL. With Share Text enabled, the write waits for complete metadata for up to two seconds. Metadata recovery, disabling Share Text, switching to another track, clearing the Deck or stopping the bridge flushes the pending entry. If the deadline expires, the entry uses the fields already obtained and falls back to the filename when no title is available. A separate visit identity prevents recovery republishing from appending the same visit twice while still allowing a later visit to the same track. Failed file writes remain queued and retry every five seconds in publication order; the queue is bounded to 1024 records.

Files are named `YYYY-MM-DD.txt` using local dates. The first line is `HH:mm:ss Artist - Title`; the next line is the original track path. The bridge removes files older than seven days once per day and retries cleanup after one minute if maintenance fails.

## Error handling and logging

A failed SMTC update is logged, clears published state and disables request acceptance; later polls continue recovery attempts. If the bridge thread exits, the panel asks the user to re-enable SMTC. Re-enabling joins the stopped worker and creates a replacement. A cover worker that exits is restarted by the next cover request.

Bridge-thread WinRT operations use bounded waits that check the stop event every 25 ms or less. Results are read only after successful completion. Timeout or shutdown requests cancellation without waiting indefinitely.

`Logger.h` serializes English records to `SMTC.log` beside the DLL. Each record contains a UTC timestamp, severity, category, process ID, thread ID and message. If the next write would exceed 10 MiB, the file is cleared before that record is written. Open or write failures disable file logging without changing plugin behavior.

On enable, the `Lifecycle` category writes a session banner and full active configuration snapshot. Whenever the bridge publishes a timeline update, the `Progress` category writes a DEBUG record listing the Deck, playback state, trigger reason(s) (`identity`, `detached`, `seek`, `state`, `rate`, `duration`, `periodic`, `periodic(beat)`, `periodic(cap)`, `periodic(fallback)`, `drift`), formatted `MM:SS.cc` and millisecond position/duration, rate, rounded signed `drift` (baseline-reset to `+0ms` on track identity changes), sync mode, `Timeline Mode`, `beat` position (in beat modes), valid queries and elapsed seconds since the previous publication; `Timeline cleared` logs the clear reason and resets the progress log baseline whenever a previously published timeline is cleared. No `Progress` entries are written while paused or when no timeline publication occurs.
