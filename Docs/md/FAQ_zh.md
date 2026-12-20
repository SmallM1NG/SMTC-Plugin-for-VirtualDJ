# FAQ ❓

中文 · [English](FAQ.md)

**1.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">为什么有些歌曲没有封面?</b>

&emsp;**A:** 本地曲目优先读取文件标签中的内嵌封面. 开启 Use Cover Cache 后, 标签没有可用封面时会回退到 VirtualDJ 封面缓存. 网络曲目需要 VirtualDJ 主数据库中存在可用的封面链接, 插件会自动下载封面.

有效封面宽高任一超过 5000 像素或文件超过 10 MB 时, 插件会等比例缩小后再发布. 如果没有封面, 下载失败, 输入文件超过 20 MB 或图片无法解码, 插件会保持无封面, 不定时重试. 切走再切回来, 重新启用插件或重新启用 Share Cover 时会再次尝试.

**2.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">修改歌曲标签后为什么没有立即更新?</b>

&emsp;**A:** 标题, 艺术家和专辑通常只在切歌, 切换来源, 重新启用插件或重新启用 Share Text 时读取. 如果宿主查询失败, 同一曲目最多每 1 秒重试一次未完成的元数据, 直到成功或切换曲目.

**3.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">上一首和下一首按哪个列表切歌?</b>

&emsp;**A:** 按照 VirtualDJ 浏览器当前歌曲列表切歌. 列表边界和播放中的歌曲能否被替换由 VirtualDJ 决定.

**4.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">播放进度如何共享和控制?</b>

&emsp;**A:** 开启 Share Progress 后, 插件持续查询实际进度, 正常播放由接收端按播放速率推进; 状态或时间轴变化时立即发布, 实际位置与预测位置偏差超过 100 ms 时校正, 播放期间还会按 Timeline Sync (`1 s`–`5 s`, `1 Beat`, `4 Beats` 或 `8 Beats`, 默认 `4 Beats`) 定期同步一次时间轴, 让中途打开或刷新的接收端 (如 Wallpaper Engine) 自动对齐. `1 Beat` 逐拍同步, 最小间隔 200 ms, 最长等待 10 秒, 无可用网格时回退 5 秒. `4 Beats` 和 `8 Beats` 直接跟随 VirtualDJ 实时节拍网格 (兼容首拍之前的负拍位), 并将周期同步限制在 1–10 秒内: 1 秒下限用于在高 BPM/高倍速 (`4 Beats` 高于 240 BPM 或 `8 Beats` 高于 480 BPM), 刚发布完紧贴小节线或拖动节拍网格时防止高频刷屏, 不会延迟切歌, 播放/暂停, 变速, 拖动或跳转等即时更新; 慢歌最长 10 秒兜底, 无可用节拍网格时回退 5 秒. 查询间隔由 Polling Interval 控制, 默认 100 ms. Timeline Mode 默认 Original + Pitch, 共享原始歌曲时间轴和实际播放速率. Adjusted 模式共享随 VirtualDJ 速度折算的位置和总时长, 速率保持 1.

例如原始时长 300 秒的歌曲在 1.25 倍速下, Original + Pitch 仍共享 300 秒并发布速率 1.25; Adjusted 共享 240 秒并发布速率 1. 歌词软件是否按速率推算进度取决于该软件的实现. 由于 Wallpaper Engine 不会向网页壁纸传递播放速率 (`PlaybackRate`), 变速播放搭配 Wallpaper Engine 时: 歌词壁纸建议保持默认 Original + Pitch (保证原曲时长匹配并定期对齐歌词), 仅看进度条与真实剩余时长时可选 Adjusted.

同时开启 Allow Seeking 后, 支持该功能的软件可以通过 SMTC 请求跳转. 两种模式下插件均按请求位置与已发布总时长的比例定位, 不再额外乘除播放速率, 保持原来的播放或暂停状态. 关闭 Allow Seeking 后仍可共享进度; 关闭 Share Progress 后不再允许跳转.

进度条是否显示, 以及点击或拖动如何操作, 由读取 SMTC 的软件决定. 空 Deck, 无有效时长或反向播放时不共享进度, 也不开放跳转.

**5.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">如何查看运行日志?</b>

&emsp;**A:** 日志保存在 DLL 同目录的 **SMTC.log** 中. 日志使用英语, 包含 UTC 时间, 条目类型和具体内容. 每次实际发布播放进度更新时, `Progress` 调试日志会记录本次更新原因, 当前模式与同步档位, 距上次发布的查询次数, 位置, 时长, 播放速率及节拍模式下的拍位; 暂停或无更新时不刷日志. 超过 10 MB 后自动清空并重新写入.

**6.** <b style="font-size: 1.15em">Q:</b> <b style="font-size: 1.15em">共享曲目历史保存在哪里?</b>

&emsp;**A:** 插件会在 DLL 同目录创建 **SMTC Target History** 文件夹. 每条共享曲目追加到按 `YYYY-MM-DD.txt` 命名的文件中: 第一行记录本地时间与 `艺术家 - 标题`, 第二行记录曲目路径. 超过 7 天的文件会自动删除.
