# FAQ ❓

**English** · [中文](FAQ_zh.md)

**1.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">Why do some tracks have no cover?</b>

&emsp;**A:** Local tracks use embedded covers first. Enable Use Cover Cache to fall back to VirtualDJ's cover cache when the tag has no usable cover. Online tracks require a valid cover link in VirtualDJ's main database, which the plugin uses to download the cover automatically.

Covers exceeding 5000 pixels on either axis or 10 MB are proportionally resized before publication. If no cover is found, a download fails, the input exceeds 20 MB or the image cannot be decoded, the plugin leaves the cover empty without periodic retries. Switching away and back, re-enabling the plugin or re-enabling Share Cover triggers another attempt.

**2.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">Why do edited track tags not update immediately?</b>

&emsp;**A:** The title, artist and album are normally read only when the track changes, the source changes, the plugin is re-enabled or Share Text is re-enabled. If a host query fails, the same track retries incomplete metadata at most once per second until it succeeds or the track changes.

**3.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">Which list do previous and next follow?</b>

&emsp;**A:** Track navigation follows the current song list in the VirtualDJ browser. VirtualDJ determines what happens at list boundaries and whether a playing track can be replaced.

**4.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">How is playback progress shared and controlled?</b>

&emsp;**A:** With Share Progress enabled, the plugin polls actual progress while receivers advance from the published anchor and rate. State or timeline changes are published immediately, position drift above 100 ms triggers correction, and active playback periodically refreshes the timeline according to Timeline Sync (`1 s`–`5 s`, `1 Beat`, `4 Beats`, or `8 Beats`; default `4 Beats`) so newly opened or reloaded receivers (such as Wallpaper Engine) resync automatically. `1 Beat` follows each beat with a 200 ms minimum, a 10 s cap and a 5 s fallback without a usable grid. In `4 Beats` and `8 Beats` modes, refreshes follow VirtualDJ's live beatgrid directly (including negative beat positions before beat 1) within a 1–10 s range: the 1 s lower bound throttles periodic refreshes at very high BPM/pitch (above 240 BPM for `4 Beats` or 480 BPM for `8 Beats`), right after an event near a bar line, or while dragging the beatgrid, without delaying real state, rate, seek, or jump updates; slow tracks cap at 10 s, and tracks without a usable beatgrid fall back to 5 s. Polling Interval controls how often queries run; the default is 100 ms. Timeline Mode defaults to Original + Pitch, sharing the original media timeline and actual playback rate. Adjusted shares position and duration adjusted for the speed in VirtualDJ, with a playback rate of 1.

For a 300-second track played at 1.25 times speed, Original + Pitch publishes a duration of 300 seconds and a rate of 1.25; Adjusted publishes 240 seconds and a rate of 1. How lyric applications extrapolate position using the rate depends on their implementation. Because Wallpaper Engine does not forward playback rate (`PlaybackRate`) to web wallpapers, keep the default Original + Pitch for lyric wallpapers when pitching (so original duration matching and periodic timestamp alignment work properly), or use Adjusted for a smoother progress bar and real-time remaining duration.

With Allow Seeking also enabled, compatible applications can request a seek through SMTC. In either mode, the plugin seeks by the ratio of the requested position to the published duration, without applying the playback rate again, and preserves the playing or paused state. Disabling Allow Seeking leaves progress sharing available; disabling Share Progress also prevents seeking.

The application reading SMTC decides whether to show a progress bar and how clicks or dragging behave. Empty Decks, unknown duration and reverse playback do not expose progress or seeking.

**5.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">Where can I find the log?</b>

&emsp;**A:** Logs are saved as **SMTC.log** in the same folder as the DLL. They are written in English and include UTC timestamps, entry types and detailed messages. Whenever playback progress is published, a `Progress` DEBUG entry records the update reason(s), mode, sync setting, queries since the previous update, position, duration, playback rate and (in beat sync modes) beat position. Once the log exceeds 10 MB, it is cleared and writing starts again.

**6.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">Where is the shared-track history stored?</b>

&emsp;**A:** The plugin creates an **SMTC Target History** folder beside the DLL. Each shared track is appended to a `YYYY-MM-DD.txt` file: the first line contains the local time and `Artist - Title`, and the second line contains the track path. Files older than 7 days are removed automatically.
