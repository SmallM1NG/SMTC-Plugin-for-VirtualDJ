#pragma once

#include <algorithm>
#include <array>
#include <vector>
#include <cmath>
#include <cstdint>
#include <string>
#include <limits>
#include <optional>
#include <charconv>

// 与 VirtualDJ SDK 和 WinRT 无关的核心规则。
// 这里集中保存来源映射、Current 选择、曲目身份、时间轴和命令校验，便于独立验证。
// Core rules independent of the VirtualDJ SDK and WinRT.
// Source mapping, Current selection, track identity, timelines and command validation stay testable here.
namespace smtc {
// 一次宿主采样的统一结果。loaded、empty 和 detached 分别表达可用、确认为空和保留显示但不可控制。
// Unified host snapshot. loaded, empty and detached mean available, confirmed empty, and display-only respectively.
struct Track {
    // 区分已加载、明确空 Deck 和查询失败，防止失败被误当成可控制的空 Deck。
    // Distinguish loaded, confirmed-empty and failed-query decks so failures cannot enable controls.
    int deck = 1;
    bool loaded = false;
    bool empty = false; // 宿主明确确认空 Deck，不是查询失败。 / The host explicitly confirmed an empty deck; this is not a query failure.
    bool playing = false;
    bool metadataRead = false;
    std::string path, title, artist, album;
    unsigned revision = 0;
    bool detached = false; // 无法核实原曲时保留显示并禁止控制。 / Retain the card and block controls if the original track cannot be verified.

    bool SameMedia(const Track& other) const noexcept {
        return loaded && other.loaded && revision == other.revision && path == other.path;
    }

    bool SameIdentity(const Track& other) const noexcept {
        return deck == other.deck && loaded == other.loaded && empty == other.empty && path == other.path && revision == other.revision;
    }
};

inline constexpr int CurrentSource = 7;
inline constexpr float MasterPosition = 6.f / 7.f;
inline int DeckFromSlider(float value) noexcept {
    if (!std::isfinite(value)) return 0;
    const int selection = static_cast<int>(std::lround(std::clamp(value, 0.f, 1.f) * 7.f));
    if (selection == 7) return CurrentSource;
    return selection == 6 ? 0 : selection + 1;
}

struct DeckSample {
    std::string path;
    bool audible = false;
    int volume = 0;
};
// Current 模式的候选队列。新达到准入条件的曲目进入队尾，队尾即当前来源。
// Candidate queue for Current mode. Newly admitted tracks enter at the back, which is the active source.
struct CurrentSelector {
    std::array<DeckSample, 4> samples;
    struct Candidate { int deck; std::string path; };
    std::vector<Candidate> queue;

    bool Contains(int deck, const std::string& path) const {
        return std::any_of(queue.begin(), queue.end(), [&](const Candidate& c) {
            return c.deck == deck && c.path == path;
        });
    }
    int Select(int threshold) {
        std::erase_if(queue, [&](const Candidate& c) {
            const auto& s = samples[c.deck - 1];
            return !s.audible || s.path != c.path;
        });
        // 同轮入队时编号最小者在队尾；已入队者只按可听状态和路径留队。
        // Append lower decks last on a tie; admitted tracks stay until inaudible or replaced.
        for (int deck = 4; deck >= 1; --deck) {
            const auto& s = samples[deck - 1];
            if (s.audible && !s.path.empty() && s.volume >= threshold && !Contains(deck, s.path))
                queue.push_back({deck, s.path});
        }
        return queue.empty() ? 0 : queue.back().deck;
    }
};

inline constexpr float DefaultPollingValue = 0.f;
inline unsigned PollingMilliseconds(float value) noexcept {
    // 十档按间隔递增排列，无效输入回退到默认 100 ms。
    // Ten increasing intervals; invalid input falls back to 100 ms.
    constexpr unsigned intervals[] = {100, 200, 300, 400, 500, 600, 700, 800, 900, 1000};
    if (!std::isfinite(value)) return 100;
    const auto index = static_cast<unsigned>(std::lround(std::clamp(value, 0.f, 1.f) * 9.f));
    return intervals[index];
}

inline bool OriginalTimeFromSlider(float value) noexcept {
    return !std::isfinite(value) || value < 0.5f;
}

struct Timeline {
    std::int64_t position = 0, duration = 0; // Windows TimeSpan 使用 100 ns 单位。 / Windows TimeSpan uses 100 ns units.
    double playbackRate = 1.0;
};
inline std::optional<Timeline> MakeTimeline(double positionMs, double durationMs,
    bool reverse, double playbackRate = 1.0) noexcept {
    if (!std::isfinite(positionMs) || !std::isfinite(durationMs) ||
        durationMs <= 0 || reverse || !std::isfinite(playbackRate) || playbackRate <= 0) return {};
    // 两种模式均由宿主返回所需时间；仅转换单位，不重复折算。
    // The host supplies the time base for each mode; convert units without applying speed again.
    const double duration = durationMs * 10000.0;
    const double position = std::clamp(positionMs, 0.0, durationMs) * 10000.0;
    if (!std::isfinite(duration) || !std::isfinite(position) || duration < 1 ||
        duration >= static_cast<double>((std::numeric_limits<std::int64_t>::max)())) return {};
    return Timeline{static_cast<std::int64_t>(position), static_cast<std::int64_t>(duration), playbackRate};
}
// 按上次成功发布的锚点预测位置，避免小幅查询误差反复覆盖接收端进度。
// Predict from the last published anchor so small query errors do not repeatedly reset receiver progress.
struct TimelineAnchor {
    Timeline value;
    double sampledAt = 0;
    bool playing = false;
    bool NeedsUpdate(const Timeline& next, bool nextPlaying, double now) const noexcept {
        if (next.duration != value.duration || next.playbackRate != value.playbackRate ||
            nextPlaying != playing) return true;
        const double predicted = std::clamp(static_cast<double>(value.position) +
            (playing ? std::max(0.0, now - sampledAt) * 10000000.0 * value.playbackRate : 0.0),
            0.0, static_cast<double>(value.duration));
        return std::abs(static_cast<double>(next.position) - predicted) > 1000000.0;
    }
};

enum class Action { Play, Pause, Next, Previous, Seek };
// Windows 回调创建的不可变请求快照；执行前仍需与最新 Track 再次核对。
// Immutable request snapshot created by a Windows callback; it is revalidated against the latest Track before execution.
struct Request {
    Action action;
    Track target;
    std::string sourceAppId;
    double seekRatio = 0;
    unsigned seekRevision = 0;
};

inline bool MatchesPublishedMetadata(const Track& track, const std::string& title,
    const std::string& artist, const std::string& album) noexcept {
    if (track.empty) return title.empty() && artist.empty() && album.empty();
    return track.loaded && title == track.title && artist == track.artist && album == track.album;
}

inline std::string CommandFor(const Request& request, const Track& current,
    bool enabled, bool controls) {
    // 请求绑定入队时的歌曲和设置修订；过期请求不得控制新歌曲。
    // Bind requests to track identity and settings revision; stale requests must not control a new track.
    if (!enabled || !controls || current.detached || request.target.detached || (!current.loaded && !current.empty) || current.deck < 1 ||
        !request.target.SameIdentity(current)) return {};
    const auto prefix = "deck " + std::to_string(current.deck);
    switch (request.action) {
    case Action::Play: return prefix + " play";
    case Action::Pause: return prefix + " pause";
    case Action::Next: return prefix + " load_next keepplay";
    case Action::Previous: return prefix + " load_previous keepplay";
    case Action::Seek: {
        if (!current.loaded || !std::isfinite(request.seekRatio) ||
            request.seekRatio < 0 || request.seekRatio > 1) return {};
        // 固定小数格式不受系统语言影响；百分比定位不改变播放/暂停状态。
        // Use locale-independent formatting; percentage seeking preserves the playing or paused state.
        char value[48]{};
        const auto result = std::to_chars(value, value + sizeof(value),
            request.seekRatio * 100.0, std::chars_format::fixed, 9);
        if (result.ec != std::errc{}) return {};
        return prefix + " song_pos " + std::string(value, result.ptr) + "%";
    }
    }
    return {};
}
}
