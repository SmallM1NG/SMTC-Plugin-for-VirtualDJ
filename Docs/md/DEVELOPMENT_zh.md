# 开发相关

[English](DEVELOPMENT.md) · **中文**

本文说明 v0.2.2 的实现. 用户可见行为参见 [FAQ](FAQ_zh.md), 版本变更参见[更改日志](CHANGELOG_zh.md).

## 构建基础

工程需要 Windows x64, Visual Studio C++ 桌面开发组件, MSVC v145 和 Windows SDK, 使用 C++20. 第三方依赖为 TagLib 与 zlib, 可通过 vcpkg 安装:

```powershell
.\vcpkg.exe install taglib:x64-windows-static
```

设置环境变量 `VCPKG_ROOT` 为 vcpkg 根目录并重新打开 Visual Studio. 工程会读取 `installed/x64-windows-static`; 自行编译依赖时, 可用 `TagLibRoot` 指定安装目录. Release 使用 /MT, Debug 使用 /MTd, 依赖的架构和运行库需要一致.

打开 [SMTC.vcxproj](../../Plugin/SMTC/SMTC.vcxproj), 选择 **Release / x64** 并生成项目. DLL 输出到 `artifacts/x64/Release/SMTC.dll`. SDK 头文件和依赖配置已包含在工程中.

## 源码结构

插件代码位于 `Plugin/SMTC`. VirtualDJ 官方 SDK 头文件已包含在该目录中.

| 文件 | 职责 |
| --- | --- |
| [SMTC.cpp](../../Plugin/SMTC/SMTC.cpp) | 插件入口, 设置, 生命周期, VirtualDJ 查询, SMTC 会话, 媒体控制, 时间轴与目标历史 |
| [BridgeCore.h](../../Plugin/SMTC/BridgeCore.h) | 来源映射, Current 选择, 轮询间隔, 曲目身份, 时间轴转换与命令校验 |
| [Cover.h](../../Plugin/SMTC/Cover.h) / [Cover.cpp](../../Plugin/SMTC/Cover.cpp) | 异步封面任务, 内嵌标签, VirtualDJ 封面缓存, 主数据库查询与下载 |
| [Logger.h](../../Plugin/SMTC/Logger.h) | 英文日志格式, 同步写入与文件大小管理 |
| [UI/SMTC.xml](../../Plugin/SMTC/UI/SMTC.xml) / [UI/SMTC.png](../../Plugin/SMTC/UI/SMTC.png) | 可停靠的 VirtualDJ 设置布局及其背景图 |
| [SMTC.rc](../../Plugin/SMTC/SMTC.rc) / [SMTC.def](../../Plugin/SMTC/SMTC.def) | DLL 版本资源与导出定义 |

`SMTC.cpp` 按职责依次排列为进程级辅助函数, 回调邮箱, 插件生命周期与设置, VirtualDJ 查询, 封面协调, 时间轴发布, Target History, 单次轮询和桥接线程入口. 参数字段附近的普通状态由 VirtualDJ 回调线程管理, 需要跨线程读取的状态使用原子变量; 发布, 重试和历史记录状态只属于桥接线程. 封面线程仅通过 ticket 和单槽最新结果与桥接线程通信.

## 运行结构

插件使用 VirtualDJ 的 Basic 接口, 通过宿主提供的查询和命令接口取得状态并执行控制. 插件使用可停靠的 XML 设置面板, 不创建独立原生窗口, 也不注册 DSP 或 StartStop 接口. Enable SMTC 参数负责启动和停止桥接功能, 不卸载插件本身.

设置面板由 `UI/SMTC.xml` 与 `UI/SMTC.png` 作为 DLL 资源嵌入. 控件使用 VirtualDJ 的 `effect_button` 和 `effect_slider` 动作, 因此 XML 只负责展示已注册参数, 不另外实现一套设置状态. 固定 220 × 360 的界面通过 `effect_dock_gui` 在浮动与停靠状态间切换, 不创建独立原生窗口或设置进程. TARGET 读取 `$SMTC_PublishedDeck`, 该变量只在桥接线程确定实际发布 Deck 后更新, 因此显示的是当前真正推送到 SMTC 的 Deck, 不是 Source 设置本身.

控件按面板顺序注册为 Enable SMTC, Share Cover, Share Text, Share Progress, Allow Seeking, Use Cover Cache, Publish Together, Source, Polling Interval, Volume Threshold, Timeline Mode 和 Timeline Sync, 最后注册开发者与版本按钮. 参数值由 VirtualDJ 保存. 除 Use Cover Cache 默认关闭外, 其他开关默认启用; Source 默认 Current, Timeline Mode 默认 Original + Pitch, Timeline Sync 默认 4 Beats.

桥接线程初始化多线程 COM apartment, 创建隐藏顶层窗口, 再通过 `ISystemMediaTransportControlsInterop::GetForWindow` 获取该窗口对应的 SMTC 对象. 窗口与消息泵由同一线程管理. `DisplayUpdater` 发布标题, 艺术家, 专辑和封面, `PlaybackStatus` 发布播放或暂停状态. 播放时间轴由 Share Progress 开关控制, 默认启用.

停止时先关闭命令邮箱并通知线程退出, 再取消封面任务, 解绑按钮与位置变更事件, 关闭 SMTC 会话并销毁窗口. Windows 回调捕获共享邮箱而非插件对象, 避免回调直接访问已释放的插件实例.

| 执行环境 | 负责的工作与状态 |
| --- | --- |
| VirtualDJ 回调线程 | 插件生命周期, 参数镜像与设置面板回调 |
| 桥接线程 | 宿主查询与命令, SMTC 会话, 发布状态, 重试与目标历史 |
| 封面线程 | 标签解析, 封面缓存读取, 数据库扫描, 下载, WIC 校验与缩放 |
| Windows SMTC 回调 | 通过共享邮箱写入不可变的媒体按钮与位置请求 |

## 状态查询与元数据更新

VirtualDJ 状态通过轮询获取, 间隔为 100-1000 ms (每 100 ms 一档), 共十档, 默认 100 ms. 桥接线程使用 `MsgWaitForMultipleObjects` 同时等待停止事件, 唤醒事件, 轮询超时和窗口消息. 媒体按钮与封面完成事件会主动唤醒线程, 无需等待下一次轮询超时.

每次查询先解析来源 Deck, 再读取 `loaded`, `play` 和 `get_filepath`. 曲目身份包含实际 Deck 编号, 加载状态, 空 Deck 状态, 路径和设置修订号. 信息共享开启且身份不变时复用标题, 艺术家和专辑, 减少文字查询与重复发布.

身份变化时优先读取 `get_title_remix`, 保留 Extended Mix 等版本信息; 无结果时依次回退到 `get_title`, `get_filename` 和 Deck 占位标题. 元数据读取结束后再次检查加载状态与路径, 丢弃查询期间已切歌的快照. 宿主查询并非事务, 这层检查用于降低混用两首曲目信息的可能性.

标题, 艺术家或专辑查询出现临时失败时, 插件保留已经取得的字段, 同一曲目最多每 1 秒重试一次, 不按 100 ms 轮询间隔持续请求. 换曲或来源修订变化会立即开始新曲目的查询, 不受旧曲目退避时间影响.

如果无法确认所选曲目或其加载状态, 插件保留上一次发布的卡片, 播放状态和时间轴, 直到再次确认控制目标后才恢复接收命令. 指定的物理 Deck 一旦确认为空, 就清除已发布的曲目信息和封面, 仍可接收播放和切歌命令.

## Deck 来源与播放命令

固定来源直接使用 Deck 1-4. Left 和 Right 分别通过 `deck left get_deck` 与 `deck right get_deck` 解析实际编号, Master 使用 `get_activedeck`. 所有后续查询和命令都绑定解析后的编号, 避免处理过程中左右映射变化导致命令改用另一 Deck.

Current 是默认来源, 在桥接线程内扫描 Deck 1-4. Deck 可听且有效音量达到阈值时, 以路径和 Deck 编号入队. 阈值为 0 时跳过音量检查. 最近入队者优先, 同轮入队时编号小的优先. 已入队的曲目在换曲或不再可听时离队. 队列为空时保留上一张已发布的卡片. 原 Deck 仍加载同一路径时, 即使音量为零也继续同步实际播放状态和位置. 如果确认原曲已更换或卸载, 且仍有其他曲目已加载, 旧卡片显示暂停并停止接收控制. 同一轮查询中四个 Deck 的 `loaded` 均返回 0 时, Current 立即清除完整 SMTC 卡片, 包括文字, 封面和时间轴, 同时清除控制目标. 如果无法确认加载状态, 则保留上一次的显示. 同路径跨 Deck 时复用曲目信息和封面, 更新进度与控制目标.

所有来源均在读取 Deck 前检查 Sandbox. 预听时保留已发布的卡片, TARGET, 播放状态, 速率和时间轴锚点, 丢弃媒体命令并取消 Publish Together 尚未发布的候选. 关闭共享仍会清除对应字段. 退出 Sandbox 后重新采样所选来源并校准进度.

SMTC 的 `ButtonPressed` 回调只把动作, 已显示曲目的快照和当前 Windows 会话来源放入邮箱. 队列最多容纳 32 条请求. 桥接线程取出请求后重新检查启用状态, 设置修订与曲目身份, 过期请求不执行.

| 媒体动作 | VirtualDJ 命令 |
| --- | --- |
| 播放 | `deck N play` |
| 暂停 | `deck N pause` |
| 下一首 | `deck N load_next keepplay` |
| 上一首 | `deck N load_previous keepplay` |

这里的 N 为实际 Deck 编号. 上一首与下一首按 VirtualDJ 浏览器当前歌曲列表切歌, `keepplay` 用于保留播放状态. 明确空 Deck 使用同一组命令.

切歌和位置跳转请求还会检查 Windows 当前媒体会话: 比较回调时的应用来源与执行时的来源, 并匹配已发布的标题, 艺术家和专辑. 播放与暂停不使用这层会话过滤. 会话管理器不可用时退回插件自身的身份校验; 校验机制不负责改变 Windows 对媒体会话的选择.

## 封面解析与异步发布

封面使用独立工作线程, 不在状态查询线程中读取标签或下载图片. 封面共享开启时, 每次曲目身份变化提交一个任务. Publish Together 默认开启, 保留上一首的显示并等待最多 5 秒, 再一次性发布新曲目信息和封面. 封面不可用或超时后按无封面发布. 关闭 Publish Together 后先清除旧封面并发布曲目信息, 封面就绪后补发. 本地文件通过 TagLib 读取内嵌图片, 优先选择 Front Cover. Use Cover Cache 默认关闭; 开启后, 无可用标签封面时在数据目录的 `Cache/Covers` 中匹配同名 JPG 或带 `BI-`, `IT-`, `DC-`, `URL-` 前缀的 `艺术家 - 标题.jpg`.

路径以 `netsearch://` 开头时, 插件通过 `get_vdj_folder` 找到主数据库 `database.xml`. XML 扫描匹配 Song 的 FilePath, 或 Link 的 NetSearch 属性与去掉前缀后的曲目标识, 从匹配的 Link 读取 Cover 属性. 下载由 WinHTTP 完成, 最多允许 1 次重定向. 名称解析, 连接, 发送与接收阶段的超时均设为 1 秒, 异步等待共用 5 秒期限. 无封面链接或下载失败时保留无封面状态.

XML 使用流式读取并禁止 DTD, 限制文件大小, 嵌套深度和扫描时间. 下载, 缓存或标签中的图片均经过 WIC 校验, 最多接受 20 MB 的输入用于标准化. 已符合 10 MB (10,000,000 字节) 和宽高各不超过 5000 像素限制的封面保留原始编码. 任一发布限制超出时, WIC 会等比例缩放并编码为无损 PNG; 如果结果仍超过 10 MB, 则继续降低尺寸, 直到同时满足两项限制. 无法解码或缩放的图片不会发布.

每个任务持有递增票号. 换歌或停用使旧任务失效, 工作线程检查取消状态, 发布端再次比对票号. 有效图片写入 `InMemoryRandomAccessStream`, 通过 `RandomAccessStreamReference` 设置 SMTC 缩略图. 图片字节仅保留在当前处理与展示所需的对象中, 不建立历史封面或链接缓存.

Publish Together 已经生成封面流后, 如果最终宿主校验暂时失败, 插件会保留该流并在下一次有效查询中继续使用. 此时关闭 Publish Together 也会把同一封面作为独立更新发布; 曲目身份不匹配时才丢弃, 防止把旧封面用于新曲目.

每次曲目访问只尝试一次封面获取. 失败或取消后不自动恢复同一任务, 下一次曲目访问, 重新启用插件或重新启用封面共享时再尝试.

桥接线程中的 WinRT 异步操作使用有界等待, 最长等待 1 秒, 每次等待不超过 25 ms 并监听停止事件. 只有成功完成后才调用 GetResults. 超时或停止时请求取消, 不继续等待操作完成. 封面写入超时放弃本次发布, 切歌会话校验超时丢弃本次请求, 会话管理器初始化超时使用已有回退逻辑. 封面写入的完成回调仅保留内存流和写入器, 不访问插件对象, 避免迟到完成使用已释放资源.

## 播放进度共享

Share Progress 控制是否发布时间轴, Allow Seeking 单独控制接收端能否请求新位置, Timeline Mode 决定向 Windows 暴露哪一种时间基准.

Timeline Mode 为内置两档旋钮, 注册在来源, 轮询间隔和音量阈值之后, 默认 Original + Pitch. 模式设置独立于曲目身份, 切换时不重新查询文字或封面, 但递增位置请求修订号并唤醒桥接线程, 使旧模式的跳转请求失效.

| 模式 | 位置与时长查询 | SMTC PlaybackRate |
| --- | --- | --- |
| Original + Pitch | `deck N get_time 'elapsed' 'absolute'` 与 `deck N get_time 'total' 'absolute'` | `deck N get_pitch_value` 返回的百分数除以 100 |
| Adjusted | `deck N get_time 'elapsed'` 与 `deck N get_time 'total'` | 固定 1 |

get_pitch_value 的数值单位是百分数, 例如 100 转换为 1.0, 106 转换为 1.06; 不能直接用作 Windows 的倍速.

两种模式都查询 reverse, 并将毫秒转换为 Windows TimeSpan 的 100 ns 单位. Original + Pitch 保留歌曲原始时间轴, 总时长不随变速改变, 适合按原始时间标签匹配歌词. 例如原始时长 300 秒, 原始位置 100 秒, 速度 1.25 时, Original + Pitch 发布 100/300 秒及速率 1.25, Adjusted 发布 80/240 秒及速率 1. Original + Pitch 模式遇到无效或非正播放速率时清除时间轴, 不猜测速度.

当前实现基于上次成功发布的位置, 单调时钟和速率预测进度. 同步周期内正常推进及不超过 100 ms 的误差不重新发布; 曲目, 模式, 可跳转范围, 播放状态, 速率或总时长变化及有效跳转时立即更新, 偏差超过 100 ms 时校正. 播放期间还会按 `Timeline Sync` (`1 s`–`5 s`, `1 Beat`, `4 Beats` 或 `8 Beats`, 默认 `4 Beats`) 定期同步一次时间轴. 节拍模式直接读取 `deck N get_beatpos`, 通过 `std::floor(beatpos / beats)` 检测跨过 1 拍, 4 拍或 8 拍的边界 (均匀兼容首拍之前的负拍位), 最小间隔为单拍 200 ms, 其余节拍档位 1 秒 (仅对周期同步生效, 用于高 BPM/高倍速超过 240/480 BPM, 刚发布完紧贴小节线或拖动节拍网格时限频, 不延迟状态, 速率, Seek 或漂移校正的即时更新), 10 秒最大上限以及拍位不可用或停滞时的 5 秒回退; 播放中途从固定秒数切到节拍模式 (或拍位恢复可用) 时会在下一轮轮询补齐拍位锚点, 使下个小节立即恢复节拍同步而无需等待 5 秒回退. 固定秒数模式不查询 `get_beatpos`; 暂停期间不触发定期同步. PlaybackRate 仅在首次发布或速率变化时设置. PlaybackRate 根据所选模式发布, 不对位置和时长进行额外折算. 暂停由 PlaybackStatus 表达, 循环与 Cue 跳转按宿主实际位置更新. Allow Seeking 默认启用并注册在 Share Progress 之后. 关闭时 MinSeekTime 和 MaxSeekTime 均为当前位置; Share Progress 和 Allow Seeking 都开启时, 可跳转范围为 0 到总时长.

PlaybackPositionChangeRequested 回调捕获共享邮箱和 Windows 会话管理器, 不捕获插件对象. 根据发布时的总时长将请求位置转换为比例, 连同歌曲身份和开关修订号入队. 连续拖动仅保留最新请求. 桥接线程执行前重新检查来源, 歌曲, 开关, 有效时长及反向播放状态, 然后发送 `deck N song_pos 百分比%`. 两种模式均使用请求位置除以发布总时长计算比例, 不再次乘除播放速率. 例如原始时长 300 秒, 1.25 倍速时, Original + Pitch 请求 150 秒和 Adjusted 请求 120 秒均发送 `song_pos 50%`. 使用发布时的总时长计算比例, 避免等待期间变速改变拖动目标; 命令不改变播放或暂停状态. 执行后同一轮立即刷新时间轴. 关闭或重新开启开关使旧请求失效, 退出时撤销位置事件订阅.

关闭开关时清除时间轴并停止额外查询. 空 Deck, 查询失败, 无有效时长, 无效时间或反向播放时同样清除进度, 避免保留旧曲目的时间. 发布失败只影响时间轴, 不关闭播放控制. 查询结束后核对曲目路径, 设置修订及位置请求修订, 防止过期查询发布到新的来源.

## 共享曲目历史

插件在 DLL 同目录维护 `SMTC Target History`. 新曲目成功发布到 SMTC 后先进入待写入状态: 开启 Share Text 时优先等待元数据读取完成, 最长等待 2 秒; 关闭 Share Text, 元数据恢复完成, 切到下一首, 清空 Deck 或停止插件时立即写入. 独立的访问身份用于避免恢复重发时重复追加同一次访问, 同时允许之后再次访问同一曲目. 文件写入失败的记录会保持原发布顺序, 每 5 秒重试一次, 队列最多保留 1024 条.

每个 `YYYY-MM-DD.txt` 文件使用首次共享时的本地时间记录 `时:分:秒 艺术家 - 标题`, 下一行记录路径. 启动后的桥接循环每天清理一次 7 天前的文件, 清理失败时每分钟重试.

## 异常处理与日志

一次状态更新失败会记录错误, 清除已发布状态并暂停接受命令, 后续轮询继续尝试更新. 桥接线程整体退出后, 设置界面会提示重新启用; 重新启用会回收已退出线程并创建新的线程, 不进行自动重启循环. 封面线程异常退出后, 下一次封面请求负责重新启动它.

日志由 `Logger.h` 串行写入 DLL 同目录的 `SMTC.log`, 记录 UTC 时间, 类型, 分类, 进程与线程编号及英文内容. 下一条记录使文件超过 10 MiB 时, 清空原文件再写入. 无法打开或写入时停止文件日志, 不改写到其他目录, 日志故障不阻断 SMTC 功能.

启用时 `Lifecycle` 分类会写入会话启动横幅与完整生效配置快照. 每次实际发布时间轴更新时, `Progress` 分类输出一条 DEBUG 日志, 记录 Deck, 播放状态, 本次触发原因 (`identity`, `detached`, `seek`, `state`, `rate`, `duration`, `periodic`, `periodic(beat)`, `periodic(cap)`, `periodic(fallback)`, `drift`), 可读 `MM:SS.cc` 与毫秒位置/时长, 速率, 四舍五入后的有符号偏差 (`drift`, 切歌重置基线为 `+0ms`), 同步档位, `Timeline Mode`, 节拍模式下的 `beat`, 以及距上次发布的有效查询次数与间隔秒数; 清除已发布时间轴时也会记录 `Timeline cleared` 原因并重置统计基准. 暂停或未发生时间轴发布时不额外写入 `Progress` 日志; 写入失败仍遵循统一日志策略.
