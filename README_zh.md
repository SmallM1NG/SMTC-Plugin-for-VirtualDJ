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

<p align="center"><a href="README.md">English</a> · <b>中文</b></p>

<p align="center"><a href="#项目介绍">项目介绍</a> · <a href="#功能展示">功能展示</a> · <a href="#如何安装">如何安装</a> · <a href="#如何使用">如何使用</a> · <a href="#其他内容">其他内容</a></p>
<p align="center"><a href="Docs/md/CURRENT_zh.md">Current 模式</a> · <a href="Docs/md/FAQ_zh.md">FAQ</a> · <a href="Docs/md/DEVELOPMENT_zh.md">开发相关</a> · <a href="Docs/md/CHANGELOG_zh.md">更改日志</a></p>

---

<a id="项目介绍"></a>
## 项目介绍 ℹ️

这是一款可以将你的 VirtualDJ 接入 Windows SMTC (系统媒体传输控制) 的插件.

插件可以向 Windows 共享当前曲目的标题, 艺术家, 专辑, 封面, 播放状态, 当前位置和总时长, 也支持通过系统媒体按钮控制播放, 暂停, 上一首和下一首, 以及通过支持进度控制的软件跳转播放位置. 支持 SMTC 的软件都可以获取信息或调用控制, 例如 Wallpaper Engine.

使用 VirtualDJ 内置的可停靠设置面板, 支持选择 Deck 1-4, Left, Right, Master 或 Current 作为信息与控制来源. 默认使用 Current, 跟随观众实际听到的 Deck.

本地曲目封面从文件标签中读取, 网络曲目封面通过 VirtualDJ 主数据库中的封面链接获取.

> 本项目以 [GPLv3](LICENSE) 开源, 使用, 修改或分发时请遵守该协议.

> 在找 Discord RPC 插件? 请前往 [Discord RPC Plugin for VirtualDJ](https://github.com/SmallM1NG/Discord-RPC-Plugin-for-VirtualDJ).

<a id="功能展示"></a>
## 功能展示 ✨

<div align="center"><img width="1024" src="Docs/imgs/demo.webp" alt="VirtualDJ SMTC 功能展示"></div>

---

<a id="如何安装"></a>
## 如何安装 📥

本插件仅支持 **Windows x64** 的 **VirtualDJ 2021 及以上版本**, 需拥有 **VirtualDJ Pro** 许可证才可使用.

<ol>
<li>

从 [Releases](https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/latest) 下载最新发行版 **dll** 文件 (当前为 [v0.2.1](https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/tag/v0.2.1)).

</li>
<li>

将 **SMTC.dll** 放入 VirtualDJ 数据目录的 **Plugins64\AutoStart** 文件夹中.

2023之前的版本, 通常在 `C:\Users\用户名\Documents\VirtualDJ\Plugins64\AutoStart`  
2023之后的版本, 通常在 `C:\Users\用户名\AppData\Local\VirtualDJ\Plugins64\AutoStart`  
如果你更改了数据目录, 请放入你自定义的数据目录内.

</li>
<li>

启动 VirtualDJ, 在 Master 效果列表中看到 **SMTC** 字样, 则为安装成功.

</li>
</ol>

---

<a id="如何使用"></a>
## 如何使用 ▶️

### 1. 自动启动

插件默认会随 VirtualDJ 启动而自行开启, 无需手动开启.

### 2. 调整设置

如果你想调整来源等设置, 在 Master 效果列表内找到 **SMTC** 字样, 点击旁边的小齿轮打开插件的可停靠设置面板.

<p align="center">
  <img src="Docs/imgs/settings.png" alt="SMTC 设置入口示意">
</p>

- **Enable SMTC**: 控制插件功能的启用和停用.
- **TARGET**: 显示当前实际推送到 SMTC 的 Deck 编号. 未发布曲目时显示 `—`.
- **图钉**: 在停靠与浮动显示之间切换设置面板.
- **X**: 关闭设置面板, 不会停用 SMTC 功能.
- **Share Cover**: 控制是否共享封面, 默认启用. 关闭时清除封面并取消获取任务, 重新启用后获取当前曲目封面.
- **Share Text**: 控制是否共享标题, 艺术家和专辑, 默认启用. 关闭时清除这些信息并停止文字标签查询, 重新启用后读取当前曲目.
- **Share Progress**: 控制是否共享播放进度, 默认启用. 开启后按 Timeline Mode 共享当前位置和总时长; 可配合 Allow Seeking 开启跳转.
- **Allow Seeking**: 控制是否允许通过 SMTC 跳转播放位置, 默认启用. 需要同时开启 Share Progress; 播放或暂停状态保持不变.
- **Use Cover Cache**: 默认关闭. 开启后, 本地曲目没有可用内嵌封面时还会查找 VirtualDJ 的 `Cache/Covers`. 在线曲目的封面获取方式不变.
- **Publish Together**: 默认开启. 最多等待 5 秒, 将新曲目信息和封面一起发布. 找不到封面或等待超时则发布无封面的曲目信息. 关闭后立即发布曲目信息, 封面就绪后再补充.
- **Source**: 选择 Deck 1-4, Left, Right, Master 或 Current 作为曲目信息和播放控制的来源, 默认使用 Current. Sandbox 预听期间, 所有来源均保留进入前已发布的曲目和播放状态. 退出 Sandbox 后恢复 Windows 媒体控制.
- **Polling Interval**: 设置曲目信息和播放状态的查询间隔, 可选 100-1000 ms (每 100 ms 一档), 共十档, 默认 100 ms. 数值越小, 更新越及时, 查询次数也越多.
- **Volume Threshold**: Current 模式下, 新进入混音的曲目达到设定的有效音量才会被选中, 默认 80%. 设为 0% 后, 曲目可听即可入队. 入队后调低音量, 只要曲目仍可听就会留在队列中. 如果所有 Deck 都不可听, 上次发布的曲目只要仍加载在原 Deck, 就会继续同步实际播放状态和进度.
- **Timeline Mode**: 选择进度时间轴, 默认 Original + Pitch. Original + Pitch 共享原始位置, 原始总时长和实际播放速率, 更适合歌词时间轴; Adjusted 共享随速度折算的位置和总时长, 播放速率保持 1.
- **Timeline Sync**: 设置播放期间定期重新同步进度的时间间隔, 共 7 档: `1 s`, `2 s`, `3 s`, `4 s`, `5 s`, `4 Beats` (默认) 和 `8 Beats`. `4 Beats` 和 `8 Beats` 直接跟随 VirtualDJ 的节拍网格, 每跨过 4 拍或 8 拍小节线触发一次同步 (限制在 1–10 秒内, 无可用节拍网格时回退 5 秒). 暂停期间不触发定期同步.

设置会在 VirtualDJ 关闭时自动保存.

> 如果想关闭插件功能, 请点击插件设置内的关闭按钮, 不要点击 VirtualDJ 提供的插件关闭功能 (小绿点). 这会导致插件在列表中不可见, 需要重启 VirtualDJ 才能恢复.

> 搭配 **Wallpaper Engine** 使用时需注意其接口限制: 壁纸端拿不到系统时间轴的更新时刻 (`LastUpdatedTime`) 和播放倍速 (`PlaybackRate`). 播放中途切换或刷新壁纸时, 进度可能会短暂显示为旧位置, 播放期间会在下一个 `Timeline Sync` 周期自动重新同步. 变速播放时请按需求选择 `Timeline Mode`: 使用**歌词壁纸**建议保持默认 **Original + Pitch** (保证歌词按原曲时长正常匹配, 并按 `Timeline Sync` 周期自动对齐歌词时间); 若只看**进度条与剩余时长**且希望推进更平滑, 可切换为 **Adjusted**.

---

<a id="其他内容"></a>
## 其他内容 📚

<p align="center"><a href="Docs/md/CURRENT_zh.md">Current 模式</a> · <a href="Docs/md/FAQ_zh.md">FAQ</a> · <a href="Docs/md/DEVELOPMENT_zh.md">开发相关</a> · <a href="Docs/md/CHANGELOG_zh.md">更改日志</a></p>

---

### BUG 汇报 😨

请详细描述遇到的问题: 具体行为, 是否可以复现, 并提供 SMTC 插件版本, VirtualDJ 版本, Windows 版本, 复现步骤, 相关截图以及运行日志文件.

---

### 鸣谢 🙌

为此项目测试的朋友们

---

### LINK 🔗

<p align="center">
  <a href="https://space.bilibili.com/475951038">BILIBILI</a>
  ·
  <a href="https://cn.virtualdj.com/wiki/Developers.html">VirtualDJ 开发者文档</a>
</p>

---

### 捐赠 🧋

<p align="center">
  🥰请我喝奶茶喵 谢谢你喵🥰
</p>

<p align="center">
  <a href="https://ko-fi.com/P0Z2287YCM"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="ko-fi"></a>
</p>

<p align="center">
  <img width="420" src="Docs/imgs/alipay_wechat.jpg" alt="请我喝奶茶">
</p>
