<p align="center">
  <img width="72%" alt="SMTC Plugin for VirtualDJ" src="Docs/imgs/title.png">
</p>

<p align="center"><b>SMTC-Plugin-for-VirtualDJ</b></p>
<p align="center">
	<a href="https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/SmallM1NG/SMTC-Plugin-for-VirtualDJ?color=brightgreen&label=Latest&style=for-the-badge"></a>
	<img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus&logoColor=white&style=for-the-badge">
	<img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-0078D6.svg?logo=windows&logoColor=white&style=for-the-badge">
	<img alt="VirtualDJ 2021+" src="https://img.shields.io/badge/VirtualDJ-2021%2B-E60000.svg?style=for-the-badge">
	<a href="LICENSE"><img alt="License: GPLv3" src="https://img.shields.io/badge/License-GPLv3-red.svg?style=for-the-badge"></a>
	<a href="https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/stargazers"><img alt="Stars" src="https://img.shields.io/github/stars/SmallM1NG/SMTC-Plugin-for-VirtualDJ?style=for-the-badge"></a>
</p>

<p align="center"><b>English</b> · <a href="README_zh.md">中文</a></p>

<p align="center"><a href="#project-introduction">Project Introduction</a> · <a href="#feature-showcase">Feature Showcase</a> · <a href="#how-to-install">How to Install</a> · <a href="#how-to-use">How to Use</a> · <a href="#additional-information">Additional Information</a></p>
<p align="center"><a href="Docs/md/CURRENT.md">Current Mode</a> · <a href="Docs/md/FAQ.md">FAQ</a> · <a href="Docs/md/DEVELOPMENT.md">Development</a> · <a href="Docs/md/CHANGELOG.md">Changelog</a></p>

---

<a id="project-introduction"></a>
## Project Introduction ℹ️

This plugin connects your VirtualDJ to Windows SMTC (System Media Transport Controls).

It shares the current track's title, artist, album, cover, playback state, position and duration with Windows. System media buttons can control play, pause, previous track and next track, and applications supporting position control can request a seek. SMTC-compatible applications, such as Wallpaper Engine, can access this information or send playback commands.

The plugin uses a dockable settings panel inside VirtualDJ and lets you choose Deck 1-4, Left, Right, Master or Current as the source for track information and playback control. Current is the default and follows the Deck that is actually being heard.

Local covers are read from embedded file tags. Covers for online tracks are retrieved using cover links in VirtualDJ's main database.

> This project is open source under [GPLv3](LICENSE). Please comply with the license when using, modifying or distributing it.

> Looking for the Discord RPC plugin? Check out [Discord RPC Plugin for VirtualDJ](https://github.com/SmallM1NG/Discord-RPC-Plugin-for-VirtualDJ).

<a id="feature-showcase"></a>
## Feature Showcase ✨

<div align="center"><img width="1024" src="Docs/imgs/demo.webp" alt="VirtualDJ SMTC demo"></div>

---

<a id="how-to-install"></a>
## How to Install 📥

This plugin supports only **VirtualDJ 2021 and later on Windows x64** and requires a **VirtualDJ Pro** license.

<ol>
<li>

Download the **dll** file from the latest [release](https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/latest) (currently [v0.2.1](https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/tag/v0.2.1)).

</li>
<li>

Place **SMTC.dll** in the **Plugins64\AutoStart** folder inside your VirtualDJ data directory.

Versions before 2023 typically use `C:\Users\YourUsername\Documents\VirtualDJ\Plugins64\AutoStart`.  
Versions after 2023 typically use `C:\Users\YourUsername\AppData\Local\VirtualDJ\Plugins64\AutoStart`.  
If you changed the data directory, use your custom data directory.

</li>
<li>

Start VirtualDJ. Installation is successful when **SMTC** appears in the Master effects list.

</li>
</ol>

---

<a id="how-to-use"></a>
## How to Use ▶️

### 1. Automatic Startup

The plugin starts automatically with VirtualDJ by default. No manual activation is required.

### 2. Adjust Settings

To adjust the source or other settings, find **SMTC** in the Master effects list and click the small gear icon next to it to open the plugin's dockable settings panel.

<p align="center">
  <img src="Docs/imgs/settings.png" alt="SMTC settings entry reference">
</p>

- **Enable SMTC**: Enable or disable the plugin's functionality.
- **TARGET**: Show the Deck currently being published to SMTC. It displays `—` when no track is published.
- **Pin**: Switch the settings panel between docked and floating display.
- **X**: Close the settings panel without disabling SMTC.
- **Share Cover**: Share the cover, enabled by default. Disabling clears the cover and cancels retrieval; re-enabling retrieves the cover for the current track.
- **Share Text**: Share the title, artist and album, enabled by default. Disabling clears these fields and stops text tag queries; re-enabling reads the current track.
- **Share Progress**: Enable or disable playback progress sharing, enabled by default. Position and duration follow Timeline Mode. Turn on Allow Seeking to also allow position changes.
- **Allow Seeking**: Allow seeking through SMTC, enabled by default. Requires Share Progress. Seeking preserves the playing or paused state.
- **Use Cover Cache**: Disabled by default. When enabled, a local track without a usable embedded cover also searches VirtualDJ's `Cache/Covers`. Online cover retrieval is unchanged.
- **Publish Together**: Enabled by default. It waits up to five seconds and publishes new track information with its cover in one update. A missing cover or timeout publishes the track without a cover. When disabled, track information is published immediately and the cover is added when ready.
- **Source**: Select Deck 1-4, Left, Right, Master or Current as the source for track information and playback control. The default is Current. During Sandbox preview, every source keeps its last published track and playback state. Windows media commands resume when you leave Sandbox.
- **Polling Interval**: Set how often track information and playback state are queried, at 100-1000 ms in 100 ms steps (10 options). The default is 100 ms. Shorter intervals provide faster updates but increase the number of queries.
- **Volume Threshold**: In Current mode, a newly audible track takes over when its effective volume reaches this value (default 80%). Set it to 0% to admit any audible track. Lowering the volume after admission keeps the track selected while it remains audible. If all decks go off air, the last published track still follows its deck’s playback state and position while it remains loaded.
- **Timeline Mode**: Select the progress time base, defaulting to Original + Pitch. Original + Pitch shares the original position and duration with the actual playback rate, matching lyric timestamps. Adjusted shares speed-adjusted position and duration with a playback rate of 1.
- **Timeline Sync**: Set how often playback progress is periodically resynchronized while playing, with 7 options: `1 s`, `2 s`, `3 s`, `4 s`, `5 s`, `4 Beats` (default) and `8 Beats`. `4 Beats` and `8 Beats` follow VirtualDJ's beatgrid directly (triggering on every 4-beat or 8-beat bar boundary, bounded to 1–10 seconds, and falling back to 5 seconds when no beatgrid is available). No periodic sync runs while paused.

Settings are saved automatically when VirtualDJ closes.

> To disable the plugin's functionality, use the disable button in the plugin settings. Do not disable the plugin using VirtualDJ's small green indicator. Doing so will hide the plugin from the list, and you will need to restart VirtualDJ to restore it.

> When using **Wallpaper Engine**, note that its web wallpaper API does not pass SMTC's last-updated timestamp (`LastUpdatedTime`) or playback rate (`PlaybackRate`) to wallpapers. Switching or reloading a wallpaper mid-track may briefly show an older position before resyncing automatically on the next `Timeline Sync` cycle during playback. When playing with pitch changes, choose `Timeline Mode` by use case: keep the default **Original + Pitch** for **lyric wallpapers** (preserves original track duration for lyric matching and realigns timestamps on each `Timeline Sync` cycle), or switch to **Adjusted** for a smoother **progress bar and real-time remaining duration**.

---

<a id="additional-information"></a>
## Additional Information 📚

<p align="center"><a href="Docs/md/CURRENT.md">Current Mode</a> · <a href="Docs/md/FAQ.md">FAQ</a> · <a href="Docs/md/DEVELOPMENT.md">Development</a> · <a href="Docs/md/CHANGELOG.md">Changelog</a></p>

---

### Bug Reports 😨

Please describe the issue in detail: what happens, whether it can be reproduced, and provide the SMTC plugin version, VirtualDJ version, Windows version, steps to reproduce, relevant screenshots and the log file.

---

### Acknowledgements 🙌

The friends who tested this project

---

### LINK 🔗

<p align="center">
  <a href="https://space.bilibili.com/475951038">BILIBILI</a>
  ·
  <a href="https://www.virtualdj.com/wiki/Developers.html">VirtualDJ Developer Documentation</a>
</p>

---

### Donate 🧋

<p align="center">
  🥰Treat me to bubble tea, meow! Thank you, meow!🥰
</p>

<p align="center">
  <a href="https://ko-fi.com/P0Z2287YCM"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="ko-fi"></a>
</p>

<p align="center">
  <img width="420" src="Docs/imgs/alipay_wechat.jpg" alt="Treat me to bubble tea">
</p>
