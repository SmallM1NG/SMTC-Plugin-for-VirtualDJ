#include "vdjPlugin8.h"
#include "BridgeCore.h"
#include "Cover.h"
#include "resource.h"

#include "Logger.h"
#include <shellapi.h>

#include <systemmediatransportcontrolsinterop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <climits>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <set>

using namespace winrt;
using namespace Windows::Media;
using namespace Windows::Media::Control;
using namespace Windows::Foundation;

// 主桥接单元。
// VirtualDJ 主线程只处理插件生命周期和参数；bridge worker 独占宿主轮询、SMTC 会话与发布状态。
// Windows 回调通过 Mailbox 入队，封面解码与网络访问则交给 ArtworkWorker。
// Main bridge unit.
// The VirtualDJ thread handles lifecycle and parameters; the bridge worker owns polling, SMTC and publication state.
// Windows callbacks enqueue through Mailbox, while ArtworkWorker owns artwork decoding and network access.
namespace {
HMODULE g_module{};
namespace fs = std::filesystem;

// ---------- 进程级配置与辅助函数 / Process-wide configuration and helpers ----------

const fs::path& HistoryDirectory() {
    static const auto directory = []() -> fs::path {
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(g_module, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return {};
        path.resize(length);
        return fs::path(path).parent_path() / L"SMTC Target History";
    }();
    return directory;
}

void CleanTargetHistory(const fs::path& directory, const SYSTEMTIME& now) {
    using namespace std::chrono;
    if (directory.empty()) return;
    fs::create_directories(directory);
    const auto cutoff = sys_days{year{now.wYear}/now.wMonth/now.wDay} - days{7};
    // 只清理合法日期命名的历史文件。 / Remove only history files named with valid dates.
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!fs::is_regular_file(entry.symlink_status())) continue;
        const auto name = entry.path().filename().wstring();
        if (name.size() != 14 || name[4] != L'-' || name[7] != L'-' || name.substr(10) != L".txt" ||
            name.find_first_not_of(L"0123456789", 0) != 4 ||
            name.find_first_not_of(L"0123456789", 5) != 7 ||
            name.find_first_not_of(L"0123456789", 8) != 10) continue;
        const auto date = year{std::stoi(name.substr(0, 4))}/std::stoi(name.substr(5, 2))/std::stoi(name.substr(8, 2));
        if (date.ok() && sys_days{date} < cutoff) fs::remove(entry.path());
    }
}

std::atomic<bool> g_owned{false};
// 发布时更新此版本；按钮文字和 Release 地址自动跟随。
// Update this version for each release; the button label and release URL follow it.
constexpr char kVersion[] = "0.2.1";
const std::string kVersionTag = std::string("v") + kVersion;
const std::string kVersionLabel = std::string("Version ") + kVersionTag;
const std::string kReleaseUrl =
    std::string("https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ/releases/tag/") + kVersionTag;
constexpr char kSourceLabel[] = "Source";
constexpr char kDeveloperLabel[] = "Developed by 小小小小铭 (aka DJM1NG)";
constexpr char kAuthor[] = "小小小小铭 (aka DJM1NG)";
constexpr char kDescription[] = "Share track information, artwork, playback progress and controls with Windows";
constexpr auto kPublishTogetherTimeout = std::chrono::seconds(5);
constexpr auto kMetadataRetryInterval = std::chrono::seconds(1);
constexpr auto kHistoryMetadataTimeout = std::chrono::seconds(2);
constexpr auto kHistoryWriteRetryInterval = std::chrono::seconds(5);
constexpr std::size_t kMaxHistoryWriteQueue = 1024;
enum ParameterId : int {
    EnableParameter = 1,
    CoverParameter,
    TextParameter,
    ProgressParameter,
    SeekingParameter,
    CoverCacheParameter,
    PublishTogetherParameter,
    SourceParameter,
    PollingParameter,
    VolumeThresholdParameter,
    TimelineParameter,
    TimelineSyncParameter,
    DeveloperParameter,
    VersionParameter
};

std::string FormatClockMs(double ms) {
    if (!std::isfinite(ms) || ms < 0.0) return "--:--.--";
    const auto totalCentis = static_cast<std::int64_t>(std::llround(ms / 10.0));
    const auto centis = totalCentis % 100;
    const auto totalSec = totalCentis / 100;
    const auto sec = totalSec % 60;
    const auto totalMin = totalSec / 60;
    const auto min = totalMin % 60;
    const auto hours = totalMin / 60;
    char buf[32]{};
    if (hours > 0) sprintf_s(buf, "%lld:%02lld:%02lld.%02lld", hours, min, sec, centis);
    else sprintf_s(buf, "%02lld:%02lld.%02lld", min, sec, centis);
    return buf;
}

void Log(const char* message, HRESULT hr = S_OK) noexcept {
    if (hr == S_OK) smtc::LogEvent(smtc::LogLevel::Info, "Bridge", "%s", message);
    else smtc::LogEvent(FAILED(hr) ? smtc::LogLevel::Error : smtc::LogLevel::Warning,
        "Bridge", "%s; Windows error code=0x%08lX", message, static_cast<unsigned long>(hr));
}
// 等待 WinRT 操作时监听停止事件；只有成功完成后才允许调用 GetResults。
// Observe the stop event while waiting for WinRT; read results only after successful completion.
template<class Operation>
bool WaitForAsync(const Operation& operation, HANDLE stop, const char* description,
    std::chrono::milliseconds timeout = std::chrono::seconds(1)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const auto cancel = [&] {
        try { operation.Cancel(); }
        catch (...) { Log("WinRT cancellation request failed", to_hresult()); }
    };
    for (;;) {
        if (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) {
            cancel();
            return false;
        }
        const auto status = operation.Status();
        if (status == AsyncStatus::Completed) return true;
        if (status == AsyncStatus::Error) throw_hresult(operation.ErrorCode());
        if (status == AsyncStatus::Canceled) return false;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            cancel();
            smtc::LogEvent(smtc::LogLevel::Warning, "Async",
                "%s timed out; operation cancelled", description);
            return false;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const DWORD interval = static_cast<DWORD>((std::min)(std::chrono::milliseconds(25),
            (std::max)(std::chrono::milliseconds(1), remaining)).count());
        if (stop) {
            const DWORD result = WaitForSingleObject(stop, interval);
            if (result == WAIT_FAILED) { cancel(); throw_last_error(); }
        } else Sleep(interval);
    }
}
const char* ActionName(smtc::Action action) noexcept {
    switch (action) {
    case smtc::Action::Play: return "Play";
    case smtc::Action::Pause: return "Pause";
    case smtc::Action::Next: return "Next track";
    case smtc::Action::Previous: return "Previous track";
    case smtc::Action::Seek: return "Seek";
    }
    return "Unknown";
}
const char* SourceName(int deck) noexcept {
    switch (deck) {
    case 1: return "Deck 1"; case 2: return "Deck 2";
    case 3: return "Deck 3"; case 4: return "Deck 4";
    case 5: return "Left"; case 6: return "Right";
    case smtc::CurrentSource: return "Current";
    default: return "Master";
    }
}

// ---------- 跨线程命令邮箱 / Cross-thread command mailbox ----------

struct Mailbox {
    // Windows 回调只入队；宿主查询与命令统一由桥接线程执行。
    // Windows callbacks only enqueue requests; the bridge thread performs host queries and commands.
    std::mutex mutex;
    std::deque<smtc::Request> requests;
    smtc::Track displayed;
    // 跳转快照与时间轴一起发布，不能使用尚未更新的 displayed。
    // Publish the seek snapshot with the timeline rather than using the not-yet-updated displayed track.
    smtc::Track seekTrack;
    std::int64_t seekDuration = 0;
    unsigned seekRevision = 0;
    bool accepting = false;
    bool closed = false;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Mailbox() { if (stop) CloseHandle(stop); if (wake) CloseHandle(wake); }

    void Push(smtc::Action action, std::string sourceAppId = {}) {
        std::lock_guard lock(mutex);
        if (!closed && accepting && requests.size() < 32) {
            requests.push_back({action, displayed, std::move(sourceAppId)});
            smtc::LogEvent(smtc::LogLevel::Info, "Control",
                "Windows media button: %s; queued for Deck %d; source_at_callback=%s",
                ActionName(action), displayed.deck,
                requests.back().sourceAppId.empty() ? "Unavailable" : requests.back().sourceAppId.c_str());
            SetEvent(wake);
        } else smtc::LogEvent(smtc::LogLevel::Warning, "Control", "Windows media button ignored: %s", closed ? "SMTC is stopping" : !accepting ? "no controllable track is available" : "command queue is full");
    }
    void PushSeek(std::int64_t position, std::string source = {}) {
        std::lock_guard lock(mutex);
        if (closed || !seekTrack.loaded || seekDuration <= 0 || position < 0 ||
            position > seekDuration) return;
        // 连续拖动合并到最新请求，并保留播放、切歌命令的顺序。
        // Coalesce dragging to the latest request while preserving playback and track-command ordering.
        std::erase_if(requests, [](const auto& request) { return request.action == smtc::Action::Seek; });
        if (requests.size() >= 32) return;
        requests.push_back({smtc::Action::Seek, seekTrack, std::move(source),
            static_cast<double>(position) / seekDuration, seekRevision});
        smtc::LogEvent(smtc::LogLevel::Info, "Control",
            "Windows seek requested; deck=%d; position_ticks=%lld; duration_ticks=%lld",
            seekTrack.deck, static_cast<long long>(position), static_cast<long long>(seekDuration));
        SetEvent(wake);
    }
    void Close() {
        std::lock_guard lock(mutex);
        closed = true;
        accepting = false;
        seekDuration = 0;
        requests.clear();
        SetEvent(stop);
    }
};

// ---------- VirtualDJ 插件实例 / VirtualDJ plugin instance ----------

class Plugin final : public IVdjPlugin8 {
#ifdef SMTC_TESTING
    friend void RecoveryTests();
    std::function<void()> workerFault_;
    fs::path historyDirectoryOverride_;
#endif
public:
    Plugin() { cb = nullptr; hInstance = nullptr; }
    ~Plugin() override { Shutdown(); }

    HRESULT VDJ_API OnGetPluginInfo(TVdjPluginInfo8* info) override {
        if (!info) return E_POINTER;
        info->PluginName = "SMTC";
        info->Author = kAuthor;
        info->Description = kDescription;
        info->Version = kVersion;
        info->Bitmap = nullptr;
        // 允许 VirtualDJ 像官方自定义界面示例一样停靠设置面板。
        // Allow VirtualDJ to dock the settings panel like the official custom-interface example.
        info->Flags = 0;
        return S_OK;
    }

    HRESULT VDJ_API OnLoad() override {
        if (!cb) { Log("Load rejected: host callback is missing", E_POINTER); return E_POINTER; }
        if (owns_) return S_FALSE;
        bool expected = false;
        if (!g_owned.compare_exchange_strong(expected, true)) {
            smtc::LogEvent(smtc::LogLevel::Warning, "Lifecycle", "Duplicate plugin instance rejected");
            return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        }
        owns_ = true;
        try {
            check_hresult(DeclareParameterSwitch(&enabled_, EnableParameter, "Enable SMTC", "Enable SMTC", true));
            check_hresult(DeclareParameterSwitch(&shareCover_, CoverParameter, "Share Cover", "Share Cover", true));
            check_hresult(DeclareParameterSwitch(&shareInfo_, TextParameter, "Share Text", "Share Text", true));
            check_hresult(DeclareParameterSwitch(&shareProgress_, ProgressParameter, "Share Progress", "Share Progress", true));
            check_hresult(DeclareParameterSwitch(&allowSeeking_, SeekingParameter, "Allow Seeking", "Allow Seeking", true));
            check_hresult(DeclareParameterSwitch(&coverCache_, CoverCacheParameter, "Use Cover Cache", "Use Cover Cache", false));
            check_hresult(DeclareParameterSwitch(&publishTogether_, PublishTogetherParameter, "Publish Together", "Publish Together", true));
            check_hresult(DeclareParameterSlider(&deck_, SourceParameter, kSourceLabel, kSourceLabel, 1.f));
            check_hresult(DeclareParameterSlider(&polling_, PollingParameter, "Polling Interval", "Polling Interval", smtc::DefaultPollingValue));
            check_hresult(DeclareParameterSlider(&volumeThreshold_, VolumeThresholdParameter, "Volume Threshold", "Volume Threshold", .8f));
            check_hresult(DeclareParameterSlider(&timeMode_, TimelineParameter, "Timeline Mode", "Timeline Mode", 0.f));
            check_hresult(DeclareParameterSlider(&timelineSync_, TimelineSyncParameter, "Timeline Sync", "Timeline Sync", smtc::DefaultTimelineSyncValue));
            check_hresult(DeclareParameterButton(&developerButton_, DeveloperParameter, kDeveloperLabel, kDeveloperLabel));
            check_hresult(DeclareParameterButton(&versionButton_, VersionParameter, kVersionLabel.c_str(), kVersionTag.c_str()));
            PublishSettings();
            UpdateDeckIndicator(0);
            smtc::LogEvent(smtc::LogLevel::Info, "Bridge", "Plugin loaded v%s; controlled by Enable SMTC", kVersion);
            if (enabled_) check_hresult(StartRuntime());
            return S_OK;
        } catch (...) {
            const HRESULT error = to_hresult();
            Log("OnLoad failed", error);
            Shutdown();
            return error;
        }
    }

    HRESULT StartRuntime() {
        std::lock_guard lock(runtimeMutex_);
        if (!owns_ || !cb) return E_UNEXPECTED;
        if (worker_.joinable()) {
            if (workerRunning_.load()) return S_FALSE;
            Log("Re-enabling SMTC after worker exit; reclaiming stopped worker");
            StopRuntime();
        }
        try {
            failedQueries_.clear();
            current_ = {};
            currentRevision_.reset();
            metadataRetryPath_.clear();
            metadataRetryRevision_ = 0;
            metadataRetryAt_ = {};
            historyPending_.reset();
            historyRecorded_.reset();
            historyDeadline_ = {};
            historySharedAt_ = {};
            historyWriteQueue_.clear();
            historyWriteRetryAt_ = {};
            sandboxActive_ = false;
            mediaButtons_.reset();
            publishedInfo_ = true;
            timelinePublished_ = false;
            progressLogAt_ = 0;
            progressPolls_ = progressPublications_ = progressStateChanges_ = progressRateChanges_ = 0;
            progressDurationChanges_ = progressDriftCorrections_ = progressPeriodicSyncs_ = 0;
            progressIdentityChanges_ = progressForcedSeeks_ = 0;
            progressFailed_ = false;
            PublishSettings();
            mailbox_ = std::make_shared<Mailbox>();
            if (!mailbox_->stop || !mailbox_->wake) throw_last_error();

            // 撤销订阅后仍可能有迟到回调；固定 DLL，回调仅持有共享邮箱和会话管理器，不持有插件对象。
            // Pin the DLL for late callbacks; callbacks retain only the shared mailbox and session manager, not the plugin.
            HMODULE pinned{};
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&g_module), &pinned)) throw_last_error();
            // 创建前置为运行中，避免新线程尚未开始时被误判为已退出。
            // Mark the worker running before creation so a not-yet-started thread is not mistaken for an exited worker.
            workerRunning_.store(true);
            worker_ = std::thread([this] { Run(); });
            Log("Enable SMTC: worker started");
            smtc::LogEvent(smtc::LogLevel::Info, "Lifecycle",
                "=== Session started: SMTC v%s (x64, UTC) ===", kVersion);
            smtc::LogEvent(smtc::LogLevel::Info, "Lifecycle",
                "Config: source=%s polling=%ums volume_threshold=%d%% timeline_mode=%s timeline_sync=%s features=[cover=%s text=%s progress=%s seek=%s cache=%s together=%s]",
                SourceName(smtc::DeckFromSlider(deck_)), pollingMs_.load(), thresholdPercent_.load(),
                originalTime_.load() ? "Original + Pitch" : "Adjusted",
                smtc::TimelineSyncName(timelineSyncMode_.load()),
                shareCover_ ? "on" : "off", shareInfo_ ? "on" : "off",
                shareProgress_ ? "on" : "off", allowSeeking_ ? "on" : "off",
                coverCache_ ? "on" : "off", publishTogether_ ? "on" : "off");
            return S_OK;
        } catch (...) {
            const HRESULT error = to_hresult();
            Log("SMTC startup failed", error);
            StopRuntime();
            return error;
        }
    }

    ULONG VDJ_API Release() override { delete this; return 0; }

    HRESULT VDJ_API OnGetUserInterface(TVdjPluginInterface8* pluginInterface) override {
        if (!pluginInterface) return E_POINTER;
        *pluginInterface = {};

        const HRSRC xmlResource = FindResourceW(g_module, MAKEINTRESOURCEW(IDR_SMTC_UI_XML), L"XML");
        // 底图为停靠动画期间尚未绘制的区域提供底色。
        // The PNG fills areas that have not rendered yet during the docking animation.
        const HRSRC imageResource = FindResourceW(g_module, MAKEINTRESOURCEW(IDR_SMTC_UI_PNG), L"PNG");
        if (!xmlResource || !imageResource) return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);

        const HGLOBAL xmlHandle = LoadResource(g_module, xmlResource);
        const HGLOBAL imageHandle = LoadResource(g_module, imageResource);
        if (!xmlHandle || !imageHandle) return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
        const DWORD imageSize = SizeofResource(g_module, imageResource);
        const auto* xml = static_cast<const char*>(LockResource(xmlHandle));
        void* image = LockResource(imageHandle);
        if (!xml || !image || imageSize == 0 || imageSize > INT_MAX)
            return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);

        // 资源内存由 Windows 模块加载器持有，生命周期覆盖整个插件实例。
        // The Windows module loader owns resource memory for the plugin instance lifetime.
        pluginInterface->Type = VDJINTERFACE_SKIN;
        pluginInterface->Xml = xml;
        pluginInterface->ImageBuffer = image;
        pluginInterface->ImageSize = static_cast<int>(imageSize);
        return S_OK;
    }

    HRESULT VDJ_API OnParameter(int id) override {
        if (id == EnableParameter) {
            enabled_ = enabled_ != 0;
            PublishSettings();
            if (enabled_) return StartRuntime();
            std::lock_guard lock(runtimeMutex_);
            StopRuntime();
            UpdateDeckIndicator(0);
            Log("SMTC disabled; polling stopped, artwork tasks cancelled, Windows media session closed");
            return S_OK;
        }
        if (id == TimelineParameter) timeMode_ = std::isfinite(timeMode_) ? std::clamp(timeMode_, 0.f, 1.f) : 0.f;
        if (id == TimelineSyncParameter) timelineSync_ = std::isfinite(timelineSync_) ? std::clamp(timelineSync_, 0.f, 1.f) : smtc::DefaultTimelineSyncValue;
        if (id == VolumeThresholdParameter) volumeThreshold_ = std::isfinite(volumeThreshold_) ? std::clamp(volumeThreshold_, 0.f, 1.f) : .8f;
        if (id == CoverParameter) shareCover_ = shareCover_ != 0;
        if (id == TextParameter) shareInfo_ = shareInfo_ != 0;
        if (id == SeekingParameter) allowSeeking_ = allowSeeking_ != 0;
        if (id == ProgressParameter) shareProgress_ = shareProgress_ != 0;
        if (id == CoverCacheParameter) coverCache_ = coverCache_ != 0;
        if (id == PublishTogetherParameter) publishTogether_ = publishTogether_ != 0;
        if (id == DeveloperParameter) {
            if (developerButton_ && !developerHeld_)
                OpenProjectPage("https://github.com/SmallM1NG/SMTC-Plugin-for-VirtualDJ", "Project repository");
            developerHeld_ = developerButton_ != 0;
        }
        if (id == VersionParameter) {
            // 按钮在按下和松开时都通知宿主，仅在首次按下时打开页面。
            // The host reports both press and release; open the page only on the first press.
            if (versionButton_ && !versionHeld_)
                OpenProjectPage(kReleaseUrl.c_str(), "Version release");
            versionHeld_ = versionButton_ != 0;
        }
        if (id == SourceParameter) {
            // 保留滚轮的微小增量，只对实际来源进行分档。
            // Preserve small wheel increments and quantize only the selected source.
            deck_ = std::isfinite(deck_) ? std::clamp(deck_, 0.f, 1.f) : smtc::MasterPosition;
        }
        if (id == PollingParameter) {
            polling_ = std::isfinite(polling_) ? std::clamp(polling_, 0.f, 1.f) : smtc::DefaultPollingValue;
            smtc::LogEvent(smtc::LogLevel::Info, "Settings", "Polling Interval changed; milliseconds=%u", smtc::PollingMilliseconds(polling_));
        }
        if (PublishSettings()) Wake();
        return S_OK;
    }

    HRESULT VDJ_API OnGetParameterString(int id, char* text, int size) override {
        if (!text || size <= 0) return E_INVALIDARG;
        if (id == EnableParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", !enabled_ ? "Disabled" :
                workerRunning_.load() ? "Enabled" : "Worker stopped; re-enable SMTC");
            return S_OK;
        }
        if (id == DeveloperParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", kDeveloperLabel);
            return S_OK;
        }
        if (id == PollingParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%u ms", smtc::PollingMilliseconds(polling_));
            return S_OK;
        }
        if (id == TimelineParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", smtc::OriginalTimeFromSlider(timeMode_) ? "Original + Pitch" : "Adjusted");
            return S_OK;
        }
        if (id == TimelineSyncParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", smtc::TimelineSyncName(smtc::TimelineSyncFromSlider(timelineSync_)));
            return S_OK;
        }
        if (id == CoverCacheParameter || id == PublishTogetherParameter) {
            const bool enabled = id == CoverCacheParameter ? coverCache_ != 0 : publishTogether_ != 0;
            _snprintf_s(text, size, _TRUNCATE, "%s", enabled ? "Enabled" : "Disabled");
            return S_OK;
        }
        if (id == VolumeThresholdParameter) {
            const int percent = thresholdPercent_.load();
            if (percent) _snprintf_s(text, size, _TRUNCATE, "%d%%", percent);
            else _snprintf_s(text, size, _TRUNCATE, "Off (0%%)");
            return S_OK;
        }
        if (id == CoverParameter || id == TextParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", (id == CoverParameter ? shareCover_ : shareInfo_) ? "Enabled" : "Disabled");
            return S_OK;
        }
        if (id == SeekingParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", allowSeeking_ ? "Enabled" : "Disabled");
            return S_OK;
        }
        if (id == ProgressParameter) {
            _snprintf_s(text, size, _TRUNCATE, "%s", shareProgress_ ? "Enabled" : "Disabled");
            return S_OK;
        }
        if (id == VersionParameter) { _snprintf_s(text, size, _TRUNCATE, "%s", kVersionLabel.c_str()); return S_OK; }
        if (id != SourceParameter) return E_NOTIMPL;
        const int deck = smtc::DeckFromSlider(deck_);
        _snprintf_s(text, size, _TRUNCATE, "%s", SourceName(deck));
        return S_OK;
    }

private:
    // 参数镜像由 VirtualDJ 线程修改；PublishSettings 将工作线程需要的值发布到原子状态。
    // Parameter mirrors are changed by the VirtualDJ thread; PublishSettings exposes worker-facing atomic state.
    int enabled_ = 1;
    int shareProgress_ = 1, allowSeeking_ = 1;
    int shareCover_ = 1, shareInfo_ = 1;
    std::atomic<unsigned> sharingFlags_{3}; // 位 0 为封面，位 1 为文字信息。 / Bit 0 controls cover sharing; bit 1 controls text information.
    std::atomic<unsigned> coverRevision_{0};
    int coverCache_ = 0;
    std::atomic<bool> coverCacheEnabled_{false};
    int publishTogether_ = 1;
    std::atomic<bool> publishTogetherEnabled_{true};
    bool publishedInfo_ = true; // 仅由桥接线程访问。 / Accessed only by the bridge thread.
    std::atomic<bool> seekingEnabled_{true};
    std::atomic<unsigned> seekRevision_{0};
    std::atomic<bool> progressEnabled_{true};
    bool timelinePublished_ = false; // 仅由桥接线程访问。 / Accessed only by the bridge thread.
    smtc::TimelineAnchor timelineAnchor_;
    smtc::Track timelineTrack_;
    unsigned timelineRevision_ = 0;
    bool forceTimeline_ = false;
    // 进度日志跟随时间轴发布输出，并记录距上次发布的轮询次数和间隔。
    // Emit progress logs on timeline publication, recording polls and elapsed time since the previous publication.
    double progressLogAt_ = 0;
    unsigned progressPolls_ = 0, progressPublications_ = 0;
    unsigned progressStateChanges_ = 0, progressRateChanges_ = 0;
    unsigned progressDurationChanges_ = 0, progressDriftCorrections_ = 0, progressPeriodicSyncs_ = 0;
    unsigned progressIdentityChanges_ = 0, progressForcedSeeks_ = 0;

    bool progressFailed_ = false;
    int indicatedDeck_ = -1; // 桥接线程运行期间由它访问。 / Owned by the bridge thread while running.
    int developerButton_ = 0, versionButton_ = 0;
    bool developerHeld_ = false, versionHeld_ = false;

    // 来源、轮询和 Current 选择状态。
    // Source, polling and Current-selection state.
    float timeMode_ = 0.f;
    std::atomic<bool> originalTime_{true};
    float timelineSync_ = smtc::DefaultTimelineSyncValue;
    std::atomic<smtc::TimelineSyncMode> timelineSyncMode_{smtc::TimelineSyncMode::Beats4};
    float deck_ = 1.f, polling_ = smtc::DefaultPollingValue;
    float volumeThreshold_ = .8f;
    std::atomic<int> thresholdPercent_{80};
    smtc::CurrentSelector current_;
    std::optional<unsigned> currentRevision_;
    std::optional<unsigned> mediaButtons_;
    bool sandboxActive_ = false;
    std::atomic<unsigned> pollingMs_{100};
    // 原子设置字包含启用位、来源和修订号，避免工作线程读取混合配置。
    // Pack enable, source and revision into one atomic word to prevent mixed settings.
    std::atomic<unsigned> settings_{1};
    // bridge worker 生命周期及其唯一通信通道。
    // Bridge-worker lifecycle and its sole communication channel.
    bool owns_ = false;
    std::mutex runtimeMutex_;
    std::thread worker_;
    std::atomic<bool> workerRunning_{false};
    std::shared_ptr<Mailbox> mailbox_;
    // 元数据失败退避与 Target History 状态只属于 bridge worker。
    // Metadata retry and Target History state are bridge-worker-owned.
    std::set<std::string> failedQueries_; // 仅由桥接线程访问。 / Accessed only by the bridge thread.
    std::string metadataRetryPath_; // 仅由桥接线程访问。 / Accessed only by the bridge thread.
    unsigned metadataRetryRevision_ = 0;
    std::chrono::steady_clock::time_point metadataRetryAt_{};
    std::optional<smtc::Track> historyPending_; // 等待完整元数据后写入历史。 / Waits for complete metadata before writing history.
    std::optional<smtc::Track> historyRecorded_; // 独立于发布恢复状态，防止同一次访问重复写入。 / Independent of publication recovery so one visit is recorded once.
    std::chrono::steady_clock::time_point historyDeadline_{};
    SYSTEMTIME historySharedAt_{};

    struct TargetHistoryRecord {
        smtc::Track track;
        SYSTEMTIME sharedAt{};
    };
    std::deque<TargetHistoryRecord> historyWriteQueue_; // 写入失败后保留并限速重试。 / Retained for rate-limited retries after write failures.
    std::chrono::steady_clock::time_point historyWriteRetryAt_{};

    // ---------- 设置发布与生命周期 / Settings publication and lifecycle ----------

    void RecordQuery(const std::string& query, HRESULT result) {
        if (result != S_OK) {
            if (result == S_FALSE) {
                if (failedQueries_.insert(query).second)
                    smtc::LogEvent(smtc::LogLevel::Debug, "Host", "VirtualDJ returned no value for %s; repeated messages omitted", query.c_str());
                return;
            }
            if (failedQueries_.insert(query).second)
                smtc::LogEvent(smtc::LogLevel::Warning, "Host", "Could not read VirtualDJ value: %s; error code=0x%08lX; repeated messages omitted until recovery", query.c_str(), static_cast<unsigned long>(result));
        } else if (failedQueries_.erase(query))
            smtc::LogEvent(smtc::LogLevel::Info, "Host", "VirtualDJ value is available again: %s", query.c_str());
    }

    bool PublishSettings() noexcept {
        const int threshold = std::isfinite(volumeThreshold_) ?
            static_cast<int>(std::lround(std::clamp(volumeThreshold_, 0.f, 1.f) * 100.f)) : 80;
        const bool thresholdChanged = thresholdPercent_.exchange(threshold) != threshold;
        if (thresholdChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Volume Threshold changed; percent=%d; zero_disables=true", threshold);
        const unsigned selection = (enabled_ ? 1u : 0u) | (smtc::DeckFromSlider(deck_) << 8);
        const unsigned previous = settings_.load();
        if ((previous & 0xffffu) != selection) {
            settings_.store(((previous + 0x10000u) & 0xffff0000u) | selection);
            smtc::LogEvent(smtc::LogLevel::Info, "Settings", "Enable SMTC or Source changed; Enable SMTC=%s; Source=%s", enabled_ ? "Enabled" : "Disabled", SourceName(smtc::DeckFromSlider(deck_)));
        }
        const unsigned flags = (shareCover_ ? 1u : 0u) | (shareInfo_ ? 2u : 0u);
        const unsigned oldFlags = sharingFlags_.exchange(flags);
        const bool useCoverCache = coverCache_ != 0;
        const bool coverCacheChanged = coverCacheEnabled_.exchange(useCoverCache) != useCoverCache;
        if (coverCacheChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Use Cover Cache changed; state=%s", useCoverCache ? "Enabled" : "Disabled");
        if (((oldFlags ^ flags) & 1u) || coverCacheChanged) coverRevision_.fetch_add(1);
        const bool publishTogether = publishTogether_ != 0;
        const bool publishTogetherChanged = publishTogetherEnabled_.exchange(publishTogether) != publishTogether;
        if (publishTogetherChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Publish Together changed; state=%s", publishTogether ? "Enabled" : "Disabled");
        if (oldFlags != flags) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Features changed; Share Cover=%s; Share Text=%s",
            shareCover_ ? "Enabled" : "Disabled", shareInfo_ ? "Enabled" : "Disabled");
        const unsigned interval = smtc::PollingMilliseconds(polling_);
        const bool intervalChanged = pollingMs_.exchange(interval) != interval;
        const bool progressChanged = progressEnabled_.exchange(shareProgress_ != 0) != (shareProgress_ != 0);
        if (progressChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Share Progress changed; state=%s", shareProgress_ ? "Enabled" : "Disabled");
        const bool seekingChanged = seekingEnabled_.exchange(allowSeeking_ != 0) != (allowSeeking_ != 0);
        const bool original = smtc::OriginalTimeFromSlider(timeMode_);
        const bool modeChanged = originalTime_.exchange(original) != original;
        // 模式切换会改变时间单位语义，丢弃旧模式下尚未执行的位置请求。
        // Mode changes alter time semantics; discard pending seeks from the previous mode.
        if (progressChanged || seekingChanged || modeChanged) seekRevision_.fetch_add(1);
        if (modeChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Timeline Mode changed; mode=%s", original ? "Original + Pitch" : "Adjusted");
        const auto syncMode = smtc::TimelineSyncFromSlider(timelineSync_);
        const bool syncChanged = timelineSyncMode_.exchange(syncMode) != syncMode;
        if (syncChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Timeline Sync changed; mode=%s", smtc::TimelineSyncName(syncMode));
        if (seekingChanged) smtc::LogEvent(smtc::LogLevel::Info, "Settings",
            "Allow Seeking changed; state=%s", allowSeeking_ ? "Enabled" : "Disabled");
        return (previous & 0xffffu) != selection || intervalChanged || progressChanged ||
            seekingChanged || oldFlags != flags || modeChanged || syncChanged || publishTogetherChanged || coverCacheChanged || thresholdChanged;
    }

    void Wake() noexcept { std::lock_guard lock(runtimeMutex_); if (mailbox_) SetEvent(mailbox_->wake); }

    void UpdateDeckIndicator(int deck) noexcept {
        if (indicatedDeck_ == deck || !cb ||
            (mailbox_ && WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0)) return;
        char command[64]{};
        _snprintf_s(command, sizeof(command), _TRUNCATE, "set '$SMTC_PublishedDeck' %d", deck);
        try {
            if (SendCommand(command) == S_OK) indicatedDeck_ = deck;
        } catch (...) {}
    }

    void OpenProjectPage(const char* url, const char* pageName) {
        const auto wideUrl = to_hstring(url);
        SHELLEXECUTEINFOW open{sizeof(open)};
        open.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
        open.lpVerb = L"open";
        open.lpFile = wideUrl.c_str();
        open.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&open))
            smtc::LogEvent(smtc::LogLevel::Warning, "UI", "%s page launch failed; Windows error code=0x%08lX", pageName, GetLastError());
        else smtc::LogEvent(smtc::LogLevel::Info, "UI", "%s page launch requested", pageName);
    }

    void StopRuntime() noexcept {
        // 先拒绝回调并唤醒线程，再等待退出，最后释放邮箱和宿主引用。
        // Reject callbacks and wake the worker before joining; release mailbox and host references last.
        if (mailbox_) mailbox_->Close();
        if (worker_.joinable()) worker_.join();
        workerRunning_.store(false);
        mailbox_.reset();
    }

    void Shutdown() noexcept {
        std::lock_guard lock(runtimeMutex_);
        if (owns_) Log("Plugin shutdown requested");
        StopRuntime();
        if (owns_) {
            owns_ = false;
            g_owned.store(false);
            Log("Plugin released; worker stopped");
            smtc::CloseLog();
        }
    }

    // ---------- VirtualDJ 查询与来源解析 / VirtualDJ queries and source resolution ----------

    bool Number(const std::string& query, double& value) {
        value = 0;
        const HRESULT result = GetInfo(query.c_str(), &value);
        RecordQuery(query, result == S_OK && !std::isfinite(value) ? E_INVALIDARG : result);
        if (result == S_OK && std::isfinite(value)) return true;
        value = 0;
        return false;
    }

    HRESULT ReadText(const std::string& query, std::string& output) {
        char value[8192]{};
        const HRESULT result = GetStringInfo(query.c_str(), value, sizeof(value));
        RecordQuery(query, result);
        if (result != S_OK) { output.clear(); return result; }
        value[sizeof(value) - 1] = 0;
        output = value;
        return S_OK;
    }

    bool TryText(const std::string& query, std::string& output) {
        return ReadText(query, output) == S_OK;
    }

    std::string Text(const std::string& query) {
        std::string result;
        TryText(query, result);
        return result;
    }

    int SelectCurrent(unsigned revision) {
        if (currentRevision_ != revision) {
            current_ = {};
            currentRevision_ = revision;
        }
        double value{};
        const int threshold = thresholdPercent_.load();
        for (int deck = 1; deck <= 4; ++deck) {
            auto& sample = current_.samples[deck - 1];
            const auto prefix = "deck " + std::to_string(deck) + " ";
            if (Number(prefix + "is_audible", value)) sample.audible = value != 0;
            if (!sample.audible) continue;
            std::string path;
            if (TryText(prefix + "get_filepath", path)) {
                if (path.starts_with("error:")) path.clear();
                if (path != sample.path) {
                    sample.path = std::move(path);
                    sample.volume = 0;
                }
            }
            if (threshold && !sample.path.empty() && !current_.Contains(deck, sample.path) &&
                Number(prefix + "get_volume", value))
                sample.volume = static_cast<int>(std::lround(std::clamp(value, 0., 1.) * 100.));
        }
        return current_.Select(threshold);
    }

    smtc::Track CheckCurrentSlots(int knownEmpty, unsigned revision, const smtc::Track* displayed) {
        smtc::Track result;
        result.deck = 0;
        result.revision = revision;
        // 只有四个 Deck 的 loaded 都成功返回零才能发布空闲状态。
        // Publish idle only after all four loaded queries have confirmed empty decks.
        bool allEmpty = true;
        for (int deck = 1; deck <= 4; ++deck) {
            if (deck == knownEmpty) continue;
            double loaded{};
            if (!Number("deck " + std::to_string(deck) + " loaded", loaded)) return result;
            if (loaded != 0) allEmpty = false;
        }
        if (allEmpty) {
            result.empty = true;
            current_ = {};
        } else if (knownEmpty && displayed && knownEmpty == displayed->deck) {
            result = *displayed;
            result.detached = true;
            result.playing = false;
        }
        return result;
    }

    smtc::Track ReadTrack(unsigned settings, const smtc::Track& previous, const smtc::Track* displayed = nullptr) {
        // 同曲复用文字；切歌或设置修订后刷新，不重复查询标签。
        // Reuse same-track text; refresh after track or settings revisions rather than polling tags repeatedly.
        smtc::Track track;
        track.deck = static_cast<int>((settings >> 8) & 0xff);
        track.revision = settings >> 16;
        const bool automatic = track.deck == smtc::CurrentSource;
        std::string expectedPath;
        if (automatic) {
            track.deck = SelectCurrent(track.revision);
            if (track.deck) expectedPath = current_.samples[track.deck - 1].path;
            else {
                if (!displayed || !displayed->loaded || displayed->revision != track.revision)
                    return CheckCurrentSlots(0, track.revision, displayed);
                // 队列为空时继续读取上次发布的 Deck，路径校验防止跟随未经选中的新曲。
                // Keep reading the published deck; verify its path so an unselected replacement cannot take over.
                track.deck = displayed->deck;
                expectedPath = displayed->path;
            }
        } else if (track.deck == 0 || track.deck == 5 || track.deck == 6) {
            double master{};
            const char* query = track.deck == 5 ? "deck left get_deck" :
                track.deck == 6 ? "deck right get_deck" : "get_activedeck";
            // 将逻辑来源解析成真实 Deck，后续命令绑定此快照，避免左右映射变化时误控。
            // Resolve logical sources to a concrete deck and bind commands to that snapshot.
            if (!Number(query, master) || master < 1 || master > 99 || std::floor(master) != master) {
                track.deck = 0;
                return track;
            }
            track.deck = static_cast<int>(master);
        }
        const auto prefix = "deck " + std::to_string(track.deck) + " ";
        double loaded{}, playing{};
        if (!Number(prefix + "loaded", loaded)) return track;
        if (loaded == 0) {
            if (automatic) return CheckCurrentSlots(track.deck, track.revision, displayed);
            track.empty = true;
            return track;
        }
        if (!Number(prefix + "play", playing)) return track;
        track.loaded = true;
        track.playing = playing != 0;
        track.path = Text(prefix + "get_filepath");
        if (track.path.empty() || track.path.starts_with("error:")) { track.loaded = false; return track; }
        if (automatic && track.path != expectedPath) {
            if (current_.queue.empty() && displayed) {
                track = *displayed;
                track.detached = true;
                track.playing = false;
            } else track.loaded = false;
            return track;
        }
        if (!(sharingFlags_.load() & 2u)) {
            // 关闭信息共享时仍保留曲目路径供播放控制、封面与时间轴使用。
            // Keep the track path for playback controls, cover and timeline even when text sharing is disabled.
        } else if ((track.SameIdentity(previous) || (automatic && track.SameMedia(previous))) && previous.metadataRead) {
            track.metadataRead = true;
            track.title = previous.title; track.artist = previous.artist; track.album = previous.album;
        } else if (publishedInfo_ && (track.SameIdentity(previous) || (automatic && track.SameMedia(previous))) &&
            metadataRetryPath_ == track.path && metadataRetryRevision_ == track.revision &&
            std::chrono::steady_clock::now() < metadataRetryAt_) {
            // 宿主持续失败时按秒退避，保留已取得的字段，不按轮询间隔重复查询。
            // Back off persistent host failures while retaining any fields already obtained.
            track.title = previous.title; track.artist = previous.artist; track.album = previous.album;
        } else {
            const bool sameMetadataTrack = track.SameIdentity(previous) || (automatic && track.SameMedia(previous));
            if (sameMetadataTrack) {
                track.title = previous.title;
                track.artist = previous.artist;
                track.album = previous.album;
            }
            const auto stableTextResult = [](HRESULT result) {
                return SUCCEEDED(result) || result == E_NOTIMPL;
            };
            std::string title;
            HRESULT titleResult = ReadText(prefix + "get_title_remix", title);
            bool metadataReady = stableTextResult(titleResult);
            if (titleResult == S_OK) track.title = title;
            if (titleResult != S_OK || title.empty()) {
                std::string baseTitle;
                const HRESULT baseTitleResult = ReadText(prefix + "get_title", baseTitle);
                metadataReady = stableTextResult(baseTitleResult) && metadataReady;
                if (baseTitleResult == S_OK) track.title = std::move(baseTitle);
            }
            std::string artist;
            const HRESULT artistResult = ReadText(prefix + "get_artist", artist);
            metadataReady = stableTextResult(artistResult) && metadataReady;
            if (artistResult == S_OK) track.artist = std::move(artist);
            std::string album;
            const HRESULT albumResult = ReadText(prefix + "get_album", album);
            metadataReady = stableTextResult(albumResult) && metadataReady;
            if (albumResult == S_OK) track.album = std::move(album);
            if (track.title.empty()) {
                std::string filename;
                const HRESULT filenameResult = ReadText(prefix + "get_filename", filename);
                metadataReady = stableTextResult(filenameResult) && metadataReady;
                if (filenameResult == S_OK) track.title = std::move(filename);
            }
            if (track.title.empty()) track.title = "VirtualDJ - Deck " + std::to_string(track.deck);
            track.metadataRead = metadataReady;
            if (metadataReady) {
                metadataRetryPath_.clear();
                metadataRetryRevision_ = 0;
                metadataRetryAt_ = {};
            } else {
                metadataRetryPath_ = track.path;
                metadataRetryRevision_ = track.revision;
                metadataRetryAt_ = std::chrono::steady_clock::now() + kMetadataRetryInterval;
            }
        }

        // 宿主查询不是事务；再次检查路径，丢弃查询期间发生切歌的快照。
        // Host queries are not transactional; recheck the path and discard snapshots spanning a track change.
        double stillLoaded{};
        if (!Number(prefix + "loaded", stillLoaded) || !stillLoaded ||
            Text(prefix + "get_filepath") != track.path) track.loaded = false;
        return track;
    }

    // ---------- 封面与 Sandbox 协调 / Artwork and Sandbox coordination ----------

    struct ArtworkState {
        explicit ArtworkState(std::function<void()> ready) : worker(std::move(ready)) {}
        using Clock = std::chrono::steady_clock;
        smtc::ArtworkWorker worker;
        std::uint64_t ticket = 0;
        bool pending = false;
        bool active = true;
        unsigned revision = 0;
        Clock::time_point deadline{};
        std::optional<smtc::Track> waitingTrack;
        Windows::Storage::Streams::RandomAccessStreamReference preparedThumbnail{nullptr};
        std::optional<smtc::Track> preparedTrack;

        void CancelRequest() {
            if (ticket) worker.Cancel();
            ticket = 0;
            pending = false;
        }
        void DiscardPrepared() {
            preparedThumbnail = nullptr;
            preparedTrack.reset();
        }
        void Cancel() {
            CancelRequest();
            DiscardPrepared();
        }
    };

    bool SandboxReported() {
        double value{};
        return Number("sandbox", value) ? value != 0 : sandboxActive_;
    }

    bool InSandbox(ArtworkState& artwork) {
        const bool active = SandboxReported();
        if (active == sandboxActive_) return active;
        sandboxActive_ = active;
        if (sandboxActive_) {
            // 保留已发布的卡片和时间锚点；预听期间只关闭插件内部的命令入口。
            // Preserve the published card and timeline anchor; gate commands inside the plugin.
            {
                std::lock_guard lock(mailbox_->mutex);
                mailbox_->accepting = false;
                mailbox_->seekDuration = 0;
                mailbox_->requests.clear();
            }
            if (artwork.waitingTrack) {
                artwork.Cancel();
                artwork.waitingTrack.reset();
            }
            Log("Sandbox entered; keeping the published media session and ignoring preview controls");
        } else {
            seekRevision_.fetch_add(1);
            Log("Sandbox exited; refreshing the selected source and timeline");
        }
        return sandboxActive_;
    }

    void ClearArtwork(const SystemMediaTransportControls& controls, ArtworkState& artwork) {
        if (!artwork.active) return;
        artwork.Cancel();
        auto updater = controls.DisplayUpdater();
        updater.Thumbnail(nullptr);
        updater.Update();
        artwork.active = false;
    }

    Windows::Storage::Streams::RandomAccessStreamReference PrepareArtwork(
        const smtc::Track& track, bool changed, ArtworkState& artwork, unsigned settings, bool limitWait) {
        if (!(sharingFlags_.load() & 1u)) return nullptr;
        const unsigned revision = coverRevision_.load();
        // 每次换歌或重新启用封面只发起一次任务；修订号拦截关闭后的旧结果。
        // Start one task per track visit or cover re-enable; revisions reject results from before disabling.
        if (changed || !artwork.active || artwork.revision != revision) {
            artwork.active = true;
            artwork.revision = revision;
            if (changed || !artwork.waitingTrack)
                artwork.deadline = ArtworkState::Clock::now() + kPublishTogetherTimeout;
            const bool online = smtc::IsNetSearchPath(track.path);
            const bool searchCache = !online && coverCacheEnabled_.load();
            const auto home = online || searchCache ? Text("get_vdj_folder") : std::string{};
            if (searchCache && home.empty())
                Log("VirtualDJ cover cache lookup skipped: VirtualDJ data folder is unavailable");
            std::string cacheKey;
            if (searchCache && !home.empty()) {
                const auto prefix = "deck " + std::to_string(track.deck) + " ";
                const auto artist = Text(prefix + "get_artist");
                const auto title = Text(prefix + "get_title");
                if (!title.empty() && Text(prefix + "get_filepath") == track.path)
                    cacheKey = artist + " - " + title;
            }
            artwork.ticket = artwork.worker.Request(track.path, home, std::move(cacheKey));
            artwork.pending = true;
        }
        if (!artwork.pending) return nullptr;
        if (limitWait && ArtworkState::Clock::now() >= artwork.deadline) {
            artwork.Cancel();
            Log("Publish Together timed out after five seconds; publishing the track without artwork");
            return nullptr;
        }
        auto result = artwork.worker.Take();
        if (!result || result->ticket != artwork.ticket) {
            if (!artwork.worker.Running()) {
                artwork.pending = false;
                Log("Artwork worker exited; no retry for this track; next track or re-enable will restart artwork");
            }
            return nullptr;
        }
        artwork.pending = false;
        if (result->image.empty()) {
            Log("No artwork available; no automatic retry for this track");
            return nullptr;
        }
        using namespace Windows::Storage::Streams;
        InMemoryRandomAccessStream stream;
        DataWriter writer(stream);
        writer.WriteBytes(result->image);
        auto store = writer.StoreAsync();
        // 完成回调仅保留流与写入器，不访问插件；取消后的迟到完成仍有有效资源。
        // Completion retains only the stream and writer so late completion after cancellation keeps resources alive.
        store.Completed([writer, stream](const auto&, AsyncStatus) noexcept {});
        auto writeTimeout = std::chrono::milliseconds(1000);
        if (limitWait) writeTimeout = (std::min)(writeTimeout,
            std::chrono::duration_cast<std::chrono::milliseconds>(artwork.deadline - ArtworkState::Clock::now()));
        if (!WaitForAsync(store, mailbox_ ? mailbox_->stop : nullptr, "Artwork stream write", writeTimeout)) {
            if (mailbox_ && WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return nullptr;
            Log("Artwork stream write did not complete; no automatic retry for this track");
            return nullptr;
        }
        store.GetResults();
        if (mailbox_ && WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return nullptr;
        if (settings_.load() != settings || !(sharingFlags_.load() & 1u) ||
            coverRevision_.load() != revision || (limitWait && ArtworkState::Clock::now() >= artwork.deadline)) return nullptr;
        writer.DetachStream();
        stream.Seek(0);
        return RandomAccessStreamReference::CreateFromStream(stream);
    }

    bool IsCurrentWindowsSession(const GlobalSystemMediaTransportControlsSessionManager& manager,
        const smtc::Request& request) noexcept {
        // 播放/暂停不按当前会话过滤；Windows 当前会话可能晚于指定卡片命令更新。
        // Do not filter play/pause by the current session, which can lag a command targeting a specific card.
        if (request.action == smtc::Action::Play || request.action == smtc::Action::Pause) return true;
        if (!manager) return true;
        try {
            const auto current = manager.GetCurrentSession();
            if (!current) {
                Log("Windows media command ignored: no current media session");
                return false;
            }
            const auto read = current.TryGetMediaPropertiesAsync();
            if (!WaitForAsync(read, mailbox_->stop, "Current media properties read")) return false;
            const auto properties = read.GetResults();
            const auto currentSource = to_string(current.SourceAppUserModelId());
            if (!request.sourceAppId.empty() && request.sourceAppId != currentSource) {
                smtc::LogEvent(smtc::LogLevel::Warning, "Control",
                    "Windows media command ignored: session changed after callback; source_at_callback=%s current_source=%s",
                    request.sourceAppId.c_str(), currentSource.c_str());
                return false;
            }
            const bool matches = smtc::MatchesPublishedMetadata(request.target,
                to_string(properties.Title()), to_string(properties.Artist()), to_string(properties.AlbumTitle()));
            if (!matches) {
                smtc::LogEvent(smtc::LogLevel::Warning, "Control",
                    "Windows media command ignored: current session belongs to another source; source_app_id=%s",
                    currentSource.c_str());
            }
            return matches;
        } catch (...) {
            Log("Current Windows media session could not be verified; command ignored", to_hresult());
            return false;
        }
    }

    // ---------- 时间轴与播放位置 / Timeline and seeking ----------

    void ClearTimeline(const SystemMediaTransportControls& controls, const char* reason = "cleared") {
        if (mailbox_) { std::lock_guard lock(mailbox_->mutex); mailbox_->seekDuration = 0; }
        if (!timelinePublished_) return;
        SystemMediaTransportControlsTimelineProperties timeline;
        timeline.StartTime(TimeSpan{0});
        timeline.EndTime(TimeSpan{0});
        timeline.Position(TimeSpan{0});
        timeline.MinSeekTime(TimeSpan{0});
        timeline.MaxSeekTime(TimeSpan{0});
        controls.UpdateTimelineProperties(timeline);
        controls.PlaybackRate(1.0);
        timelinePublished_ = false;
        progressLogAt_ = 0;
        progressPolls_ = 0;
        smtc::LogEvent(smtc::LogLevel::Debug, "Progress", "Timeline cleared; reason=%s", reason);
    }

    void UpdateProgress(const SystemMediaTransportControls& controls, const smtc::Track& track) {
        if (!progressEnabled_.load() || !track.loaded) {
            ClearTimeline(controls, !progressEnabled_.load() ? "disabled" : "unloaded");
            return;
        }
        const unsigned settings = settings_.load();
        const unsigned seekRevision = seekRevision_.load();
        const bool seekable = seekingEnabled_.load() && !track.detached;
        const bool original = originalTime_.load();
        const auto prefix = "deck " + std::to_string(track.deck) + " ";
        if (track.revision != (settings >> 16)) { ClearTimeline(controls, "revision_mismatch"); return; }
        const double sampledAt = std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        double position{}, duration{}, reverse{}, rate = 1.0;
        std::optional<smtc::Timeline> values;
        // 原始模式保持歌词时间轴并单独发布速度；折算模式沿用宿主折算时间。
        // Original mode preserves lyric timestamps and publishes rate separately; adjusted mode uses host-adjusted time.
        const std::string timeSuffix = original ? " 'absolute'" : "";
        if (track.detached && !forceTimeline_ && timelinePublished_ && timelineTrack_.SameIdentity(track) &&
            timelineRevision_ == seekRevision) {
            // 仅在无法核实原曲时冻结卡片；静音的同一曲目仍按实际位置更新。
            // Freeze only when the original track cannot be verified; a muted track still reports its position.
            values = timelineAnchor_.value;
            if (timelineAnchor_.playing) {
                const double elapsed = std::max(0., sampledAt - timelineAnchor_.sampledAt);
                values->position = static_cast<std::int64_t>(std::min(static_cast<double>(values->duration),
                    values->position + elapsed * values->playbackRate * 10000000.));
            }
        } else if (!track.detached && Number(prefix + "get_time 'elapsed'" + timeSuffix, position) &&
            Number(prefix + "get_time 'total'" + timeSuffix, duration) &&
            Number(prefix + "reverse", reverse) &&
            (!original || Number(prefix + "get_pitch_value", rate)))
            // get_pitch_value 返回百分数，Windows PlaybackRate 使用倍数。
            // get_pitch_value returns a percentage; Windows PlaybackRate expects a multiplier.
            values = smtc::MakeTimeline(position, duration, reverse != 0, original ? rate / 100.0 : rate);
        double loaded{};
        if (!values || (!track.detached && (!Number(prefix + "loaded", loaded) || !loaded ||
            Text(prefix + "get_filepath") != track.path)) || settings_.load() != settings ||
            !progressEnabled_.load() || seekRevision_.load() != seekRevision) {
            ClearTimeline(controls, !values ? "invalid_or_reverse" : "validation_changed");
            return;
        }
        if (mailbox_ && WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return;
        const auto syncMode = timelineSyncMode_.load();
        std::optional<double> currentBeatPos;
        if (!track.detached && smtc::TimelineSyncUsesBeats(syncMode)) {
            double beatPosValue{};
            if (Number(prefix + "get_beatpos", beatPosValue)) currentBeatPos = beatPosValue;
        }
        if (timelinePublished_ && !timelineAnchor_.beatPos && currentBeatPos &&
            timelineTrack_.SameIdentity(track) && timelineRevision_ == seekRevision) {
            // 从固定秒数切到节拍同步或拍位恢复时补齐初始拍位锚点，避免首轮退回 5 秒兜底。
            // Seed the beat anchor when switching from fixed-second sync or when beatpos becomes available.
            timelineAnchor_.beatPos = currentBeatPos;
        }
        const bool publish = !timelinePublished_ || forceTimeline_ ||
            !timelineTrack_.SameIdentity(track) || timelineTrack_.detached != track.detached || timelineRevision_ != seekRevision ||
            timelineAnchor_.NeedsUpdate(*values, track.playing, sampledAt, syncMode, currentBeatPos);
        ++progressPolls_;
        if (!progressLogAt_) progressLogAt_ = sampledAt;
        if (publish && SandboxReported()) return;
        if (publish) {
            const bool wasPublished = timelinePublished_;
            const bool identityChanged = !wasPublished || !timelineTrack_.SameIdentity(track) || timelineRevision_ != seekRevision;
            const bool sameTimeline = wasPublished && !identityChanged;
            const bool detachedChanged = sameTimeline && timelineTrack_.detached != track.detached;
            const bool forcedSeek = forceTimeline_;
            const bool stateChanged = sameTimeline && timelineAnchor_.playing != track.playing;
            const bool rateChanged = sameTimeline && timelineAnchor_.value.playbackRate != values->playbackRate;
            const bool durationChanged = sameTimeline && timelineAnchor_.value.duration != values->duration;
            const auto periodicTrigger = sameTimeline
                ? timelineAnchor_.PeriodicSyncReason(track.playing, sampledAt, syncMode, currentBeatPos)
                : smtc::PeriodicSyncTrigger::None;
            const bool periodicDue = periodicTrigger != smtc::PeriodicSyncTrigger::None;
            const double driftMs = sameTimeline ? timelineAnchor_.DriftMs(*values, sampledAt) : 0.0;
            const bool driftCorrected = sameTimeline && !stateChanged && !rateChanged && !durationChanged &&
                std::abs(driftMs) > 100.0;

            ++progressPublications_;
            if (identityChanged) ++progressIdentityChanges_;
            if (forcedSeek) ++progressForcedSeeks_;
            if (stateChanged) ++progressStateChanges_;
            if (rateChanged) ++progressRateChanges_;
            if (durationChanged) ++progressDurationChanges_;
            if (periodicDue) ++progressPeriodicSyncs_;
            if (driftCorrected) ++progressDriftCorrections_;

            const auto status = track.playing ? MediaPlaybackStatus::Playing : MediaPlaybackStatus::Paused;
            if (controls.PlaybackStatus() != status) controls.PlaybackStatus(status);
            SystemMediaTransportControlsTimelineProperties timeline;
            timeline.StartTime(TimeSpan{0});
            timeline.EndTime(TimeSpan{values->duration});
            timeline.Position(TimeSpan{values->position});
            // 只读时收窄范围；两个开关同时开启才开放整首歌曲。
            // Use a zero-width range in read-only mode; both switches must be enabled to expose the full track.
            timeline.MinSeekTime(TimeSpan{seekable ? 0 : values->position});
            timeline.MaxSeekTime(TimeSpan{seekable ? values->duration : values->position});
            if (!wasPublished || timelineAnchor_.value.playbackRate != values->playbackRate)
                controls.PlaybackRate(values->playbackRate);
            controls.UpdateTimelineProperties(timeline);
            timelinePublished_ = true;
            timelineAnchor_ = {*values, sampledAt, track.playing, currentBeatPos};
            timelineTrack_ = track;
            timelineRevision_ = seekRevision;
            forceTimeline_ = false;

            std::string reasons;
            const auto addReason = [&](const char* name) {
                if (!reasons.empty()) reasons.push_back('|');
                reasons.append(name);
            };
            if (identityChanged) addReason("identity");
            if (detachedChanged) addReason("detached");
            if (forcedSeek) addReason("seek");
            if (stateChanged) addReason("state");
            if (rateChanged) addReason("rate");
            if (durationChanged) addReason("duration");
            if (periodicDue) addReason(smtc::PeriodicSyncTriggerName(periodicTrigger));
            if (driftCorrected) addReason("drift");
            if (reasons.empty()) addReason("update");

            const double posMs = values->position / 10000.0;
            const double durMs = values->duration / 10000.0;
            const long long roundedDriftMs = std::llround(driftMs);
            const auto posText = FormatClockMs(posMs);
            const auto durText = FormatClockMs(durMs);
            const double elapsedSinceLog = std::max(0.0, sampledAt - progressLogAt_);
            if (currentBeatPos) {
                smtc::LogEvent(smtc::LogLevel::Debug, "Progress",
                    "Timeline published; deck=%d state=%s reason=%s pos=%s/%s (%.0f/%.0fms) rate=%.2fx drift=%+lldms sync=%s mode=%s beat=%.3f queries=%u dt=%.2fs",
                    track.deck, track.playing ? "Playing" : "Paused", reasons.c_str(),
                    posText.c_str(), durText.c_str(), posMs, durMs, values->playbackRate,
                    roundedDriftMs, smtc::TimelineSyncName(syncMode), original ? "Original+Pitch" : "Adjusted",
                    *currentBeatPos, progressPolls_, elapsedSinceLog);
            } else {
                smtc::LogEvent(smtc::LogLevel::Debug, "Progress",
                    "Timeline published; deck=%d state=%s reason=%s pos=%s/%s (%.0f/%.0fms) rate=%.2fx drift=%+lldms sync=%s mode=%s queries=%u dt=%.2fs",
                    track.deck, track.playing ? "Playing" : "Paused", reasons.c_str(),
                    posText.c_str(), durText.c_str(), posMs, durMs, values->playbackRate,
                    roundedDriftMs, smtc::TimelineSyncName(syncMode), original ? "Original+Pitch" : "Adjusted",
                    progressPolls_, elapsedSinceLog);
            }
            progressLogAt_ = sampledAt;
            progressPolls_ = 0;
        }
        if (mailbox_) {
            std::lock_guard lock(mailbox_->mutex);
            mailbox_->seekTrack = track;
            if (!(sharingFlags_.load() & 2u)) {
                mailbox_->seekTrack.title.clear(); mailbox_->seekTrack.artist.clear(); mailbox_->seekTrack.album.clear();
            }
            mailbox_->seekRevision = seekRevision;
            mailbox_->seekDuration = !mailbox_->closed && seekable && progressEnabled_.load() &&
                seekingEnabled_.load() && seekRevision_.load() == seekRevision && settings_.load() == settings
                ? values->duration : 0;
        }
    }

    void UpdateProgressSafely(const SystemMediaTransportControls& controls, const smtc::Track& track) noexcept {
        // 进度查询和发布失败只清理时间轴，不能关闭已有媒体控制。
        // Progress failure clears only the timeline and must not disable existing media controls.
        try {
            UpdateProgress(controls, track);
            if (progressFailed_) { Log("Playback progress sharing recovered"); progressFailed_ = false; }
        } catch (...) {
            if (!progressFailed_) Log("Playback progress update failed", to_hresult());
            progressFailed_ = true;
            try { ClearTimeline(controls, "update_error"); } catch (...) {}
        }
    }

    // ---------- 共享曲目历史 / Shared-target history ----------

    bool RecordTarget(const TargetHistoryRecord& record) noexcept {
#ifdef SMTC_TESTING
        if (!g_module && historyDirectoryOverride_.empty()) return false;
#else
        if (!g_module) return false;
#endif
        try {
            fs::path directory = HistoryDirectory();
#ifdef SMTC_TESTING
            if (!historyDirectoryOverride_.empty()) directory = historyDirectoryOverride_;
#endif
            if (directory.empty()) return false;
            fs::create_directories(directory);
            const auto& now = record.sharedAt;
            wchar_t filename[16]{};
            swprintf_s(filename, L"%04u-%02u-%02u.txt", now.wYear, now.wMonth, now.wDay);
            char time[12]{};
            sprintf_s(time, "%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
            auto artist = record.track.artist;
            auto title = record.track.title;
            if (title.empty()) title = to_string(fs::path(std::wstring(to_hstring(record.track.path))).stem().wstring());
            for (auto* value : {&artist, &title})
                for (auto& ch : *value) if (ch == '\r' || ch == '\n') ch = ' ';
            std::ofstream file(directory / filename, std::ios::app | std::ios::binary);
            file << time << ' ' << artist << " - " << title << "\r\n" << record.track.path << "\r\n";
            file.close();
            if (!file) {
                Log("Could not append SMTC target history", E_FAIL);
                return false;
            }
            return true;
        } catch (...) {
            Log("Could not record SMTC target history", to_hresult());
            return false;
        }
    }

    static bool SameHistoryTarget(const smtc::Track& a, const smtc::Track& b) noexcept {
        return a.loaded && b.loaded && a.path == b.path && a.revision == b.revision;
    }

    void RetryTargetHistory() noexcept {
        if (historyWriteQueue_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now < historyWriteRetryAt_) return;
        while (!historyWriteQueue_.empty()) {
            if (!RecordTarget(historyWriteQueue_.front())) {
                historyWriteRetryAt_ = now + kHistoryWriteRetryInterval;
                return;
            }
            historyWriteQueue_.pop_front();
        }
        historyWriteRetryAt_ = {};
    }

    void FlushTargetHistory() noexcept {
        if (historyPending_) {
            if (historyWriteQueue_.size() >= kMaxHistoryWriteQueue) {
                historyWriteQueue_.pop_front();
                Log("SMTC target history retry queue was full; oldest pending record discarded", E_OUTOFMEMORY);
            }
            TargetHistoryRecord record{*historyPending_, historySharedAt_};
            if (!record.sharedAt.wYear) GetLocalTime(&record.sharedAt);
            historyWriteQueue_.push_back(std::move(record));
            historyRecorded_ = *historyPending_;
            historyPending_.reset();
            historyDeadline_ = {};
            historySharedAt_ = {};
        }
        RetryTargetHistory();
    }

    void BeginTargetHistory(const smtc::Track& track) noexcept {
        if (historyPending_ && SameHistoryTarget(*historyPending_, track)) return;
        if (historyPending_ && !SameHistoryTarget(*historyPending_, track)) FlushTargetHistory();
        if (historyRecorded_ && SameHistoryTarget(*historyRecorded_, track)) return;
        historyPending_ = track;
        GetLocalTime(&historySharedAt_);
        historyDeadline_ = std::chrono::steady_clock::now() + kHistoryMetadataTimeout;
    }

    void UpdateTargetHistory(const smtc::Track& track, bool shareInfo) noexcept {
        RetryTargetHistory();
        if (!historyPending_) return;
        if (!SameHistoryTarget(*historyPending_, track)) {
            FlushTargetHistory();
            return;
        }
        historyPending_ = track;
        if (!shareInfo || track.metadataRead || std::chrono::steady_clock::now() >= historyDeadline_)
            FlushTargetHistory();
    }

    // ---------- 单次桥接迭代 / One bridge iteration ----------

    // 顺序固定为：应用开关 -> 读取并验证曲目 -> 执行已验证命令 -> 协调封面 -> 发布信息/状态/时间轴。
    // Keep this order: apply switches -> read and validate track -> execute validated commands -> coordinate artwork -> publish metadata/status/timeline.
    void Poll(const SystemMediaTransportControls& controls,
        const GlobalSystemMediaTransportControlsSessionManager& sessionManager,
        smtc::Track& previous, bool& published, ArtworkState& artwork) {
        RetryTargetHistory();
        const unsigned settings = settings_.load();
        const bool enabled = (settings & 1) != 0;
        // 即使查询失败也要先应用共享开关。
        // Apply sharing switches even when the following track read fails.
        if (published && !(sharingFlags_.load() & 2u) && publishedInfo_) {
            auto updater = controls.DisplayUpdater();
            auto music = updater.MusicProperties();
            music.Title(L""); music.Artist(L""); music.AlbumTitle(L""); updater.Update();
            publishedInfo_ = false;
        }
        if (!(sharingFlags_.load() & 1u) || artwork.revision != coverRevision_.load()) {
            try { ClearArtwork(controls, artwork); }
            catch (...) { Log("Artwork clearing failed", to_hresult()); }
        }
        if (enabled && InSandbox(artwork)) {
            if (!progressEnabled_.load()) UpdateProgressSafely(controls, {});
            return;
        }
        const bool automatic = ((settings >> 8) & 0xff) == smtc::CurrentSource;
        const auto sameCard = [automatic](const smtc::Track& a, const smtc::Track& b) {
            return automatic ? a.SameMedia(b) : a.SameIdentity(b);
        };
        const auto& lastRead = artwork.waitingTrack ? *artwork.waitingTrack : previous;
        const auto read = [&](const smtc::Track& cached) {
            return ReadTrack(settings, cached, published ? &previous : nullptr);
        };
        auto track = enabled ? read(lastRead) : smtc::Track{};
        std::deque<smtc::Request> requests;
        {
            std::lock_guard lock(mailbox_->mutex);
            requests.swap(mailbox_->requests);
        }
        for (const auto& request : requests) {
            if (WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return;
            if (settings_.load() != settings) break;
            if (!IsCurrentWindowsSession(sessionManager, request)) continue;
            // 会话验证可能等待异步操作，返回后必须重新检查关闭和配置变化。
            // Session validation can await asynchronous work; recheck stop and settings afterward.
            if (WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return;
            if (settings_.load() != settings) break;
            if (automatic || request.action == smtc::Action::Seek) track = read(lastRead);
            if (track.detached || track.deck < 1 || (!track.loaded && !track.empty)) continue;
            if (request.action == smtc::Action::Seek) {
                if (!progressEnabled_.load() || !seekingEnabled_.load() ||
                    request.seekRevision != seekRevision_.load()) continue;
                // 查询实际 Deck，防止会话验证等待期间歌曲或左右映射已改变。
                // Read the concrete deck again in case the track or left/right mapping changed during validation.
                double reverse{}, duration{};
                const auto prefix = "deck " + std::to_string(track.deck) + " ";
                if (!Number(prefix + "reverse", reverse) || reverse != 0 ||
                    !Number(prefix + "get_time 'total'" + (originalTime_.load() ? " 'absolute'" : ""), duration) || !std::isfinite(duration) || duration <= 0 ||
                    settings_.load() != settings || !progressEnabled_.load() || !seekingEnabled_.load() ||
                    request.seekRevision != seekRevision_.load() ||
                    WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) continue;
            }
            const auto command = smtc::CommandFor(request, track, enabled, true);
            if (!command.empty()) {
                if (InSandbox(artwork)) return;
                const HRESULT result = SendCommand(command.c_str());
                if (result == S_OK && request.action == smtc::Action::Seek) forceTimeline_ = true;
                if (result == S_OK)
                    smtc::LogEvent(smtc::LogLevel::Info, "Control", "VirtualDJ accepted %s for Deck %d", ActionName(request.action), track.deck);
                else smtc::LogEvent(smtc::LogLevel::Warning, "Control", "VirtualDJ did not confirm %s for Deck %d; command=%s; result=0x%08lX", ActionName(request.action), track.deck, command.c_str(), static_cast<unsigned long>(result));
                track = read(lastRead);
            } else smtc::LogEvent(smtc::LogLevel::Warning, "Control", "Request discarded: unavailable deck, disabled session, or changed track");
        }

        const bool available = enabled && track.loaded;
        if (!available && published && enabled && InSandbox(artwork)) return;
        if (enabled && !available && !track.empty) {
            // 查询不完整时保留 Windows 已发布的状态和时间轴, 暂停无法确认目标的命令。
            // Preserve the published card and timeline on an inconclusive read; reject unverified commands.
            if (artwork.preparedThumbnail) artwork.CancelRequest();
            else {
                artwork.Cancel();
                artwork.waitingTrack.reset();
            }
            if (!progressEnabled_.load()) UpdateProgressSafely(controls, {});
            std::lock_guard lock(mailbox_->mutex);
            mailbox_->accepting = false;
            mailbox_->seekDuration = 0;
            mailbox_->requests.clear();
            return;
        }
        if (!available) UpdateProgressSafely(controls, track);
        const bool changed = available && (!published || !sameCard(track, previous));
        if (artwork.waitingTrack && !changed && !sameCard(track, *artwork.waitingTrack)) {
            artwork.Cancel();
            artwork.waitingTrack.reset();
        }
        const bool newVisit = artwork.waitingTrack ? !sameCard(track, *artwork.waitingTrack) : changed;
        const bool together = changed && publishTogetherEnabled_.load() && (sharingFlags_.load() & 1u);
        const auto prepare = [&](bool limitWait) -> Windows::Storage::Streams::RandomAccessStreamReference {
            try { return PrepareArtwork(track, newVisit, artwork, settings, limitWait); }
            catch (...) {
                Log("Artwork preparation failed; publishing the track without artwork", to_hresult());
                artwork.Cancel();
                return nullptr;
            }
        };
        Windows::Storage::Streams::RandomAccessStreamReference thumbnail{nullptr};
        if (artwork.preparedThumbnail) {
            if (artwork.preparedTrack && sameCard(track, *artwork.preparedTrack))
                thumbnail = artwork.preparedThumbnail;
            else artwork.DiscardPrepared();
        }
        if (together) {
            if (!thumbnail) {
                thumbnail = prepare(true);
                if (thumbnail) {
                    artwork.preparedThumbnail = thumbnail;
                    artwork.preparedTrack = track;
                }
            }
            if (thumbnail) {
                // 封面流生成后再核对曲目，避免刚切走的封面被提交。
                // Recheck the track after preparing the stream so a just-replaced track cannot publish.
                auto latest = read(track);
                if (!sameCard(latest, track)) {
                    if (latest.loaded || latest.empty) artwork.DiscardPrepared();
                    artwork.waitingTrack = std::move(track);
                    return;
                }
                track = std::move(latest);
            }
            if (settings_.load() != settings || WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) return;
            if (artwork.pending && publishTogetherEnabled_.load() && (sharingFlags_.load() & 1u)) {
                // 保留上一首的 SMTC 显示与 TARGET，继续轮询实际曲目。
                // Keep the last SMTC item and TARGET visible while still polling the actual track.
                artwork.waitingTrack = std::move(track);
                if (!progressEnabled_.load()) UpdateProgressSafely(controls, {});
                std::lock_guard lock(mailbox_->mutex);
                mailbox_->accepting = false;
                mailbox_->seekDuration = 0;
                mailbox_->requests.clear();
                return;
            }
            if (!(sharingFlags_.load() & 1u) || coverRevision_.load() != artwork.revision) {
                thumbnail = nullptr;
                artwork.Cancel();
            }
        }
        // 异步封面准备或宿主查询期间可能进入预听，发布新曲前再次确认。
        // Recheck before replacing the card after artwork preparation or host queries.
        if ((changed || track.playing != previous.playing || available != published) && InSandbox(artwork)) {
            if (together) artwork.Cancel();
            return;
        }
        const bool canControl = track.deck > 0 && (available || track.empty) && !track.detached;
        const unsigned buttons = 1u | (canControl ? 2u : 0u);
        if (mediaButtons_ != buttons) {
            // 空 Deck 保留播放能力；所有能力关闭可能让 Windows 隐藏会话。
            // Keep play available on an empty deck; disabling every capability can hide the session in Windows.
            controls.IsPlayEnabled(true);
            controls.IsPauseEnabled(canControl);
            controls.IsNextEnabled(canControl);
            controls.IsPreviousEnabled(canControl);
            mediaButtons_ = buttons;
        }
        if (!enabled || !track.loaded) {
            FlushTargetHistory();
            historyRecorded_.reset();
            if (published) smtc::LogEvent(smtc::LogLevel::Info, "Session",
                "Deck empty; source=%s; cleared SMTC card", SourceName(static_cast<int>((settings >> 8) & 0xff)));
            if (published) controls.PlaybackStatus(MediaPlaybackStatus::Paused);
            if (published) {
                auto updater = controls.DisplayUpdater();
                updater.ClearAll();
                updater.Type(MediaPlaybackType::Music);
                updater.Update();
            }
            published = false;
            artwork.Cancel();
        } else {
            const bool shareInfo = (sharingFlags_.load() & 2u) != 0;
            if (published && !previous.detached && track.detached) {
                smtc::LogEvent(smtc::LogLevel::Info, "Session",
                    "Track detached from deck=%d; source=%s; retaining card as paused",
                    track.deck, SourceName(static_cast<int>((settings >> 8) & 0xff)));
            }
            if (changed || shareInfo != publishedInfo_ || track.metadataRead != previous.metadataRead) {
                smtc::LogEvent(smtc::LogLevel::Info, "Session",
                    "Publishing track; deck=%d source=%s state=%s text=%s metadata=%s artwork=%s",
                    track.deck, SourceName(static_cast<int>((settings >> 8) & 0xff)),
                    track.playing ? "Playing" : "Paused", shareInfo ? "on" : "off",
                    shareInfo ? (track.metadataRead ? "complete" : "partial") : "skipped",
                    thumbnail ? "included" : "none");
                auto updater = controls.DisplayUpdater();
                if (changed) updater.ClearAll();
                updater.Type(MediaPlaybackType::Music);
                auto music = updater.MusicProperties();
                music.Title(shareInfo ? to_hstring(track.title) : hstring{});
                music.Artist(shareInfo ? to_hstring(track.artist) : hstring{});
                music.AlbumTitle(shareInfo ? to_hstring(track.album) : hstring{});
                if (together && thumbnail) {
                    try { updater.Thumbnail(thumbnail); }
                    catch (...) { Log("Artwork assignment failed; publishing the track without artwork", to_hresult()); }
                }
                updater.Update();
                if (changed) BeginTargetHistory(track);
                if (together && thumbnail) artwork.DiscardPrepared();
                publishedInfo_ = shareInfo;
            }
            UpdateTargetHistory(track, shareInfo);
            if (!published || track.playing != previous.playing) {
                const auto status = track.playing ? MediaPlaybackStatus::Playing : MediaPlaybackStatus::Paused;
                if (controls.PlaybackStatus() != status) controls.PlaybackStatus(status);
                smtc::LogEvent(smtc::LogLevel::Info, "Session", "Playback state changed; deck=%d state=%s", track.deck, track.playing ? "Playing" : "Paused");
            }
            // 曲目信息和播放状态必须先于时间轴发布，接收方才能把进度绑定到新曲目。
            // Publish metadata and playback state before the timeline so receivers bind progress to the new track.
            UpdateProgressSafely(controls, track);
            if (!together) {
                // 分开发布时，曲目信息与进度先到达，封面就绪后再补上。
                // 关闭 Publish Together 后先发布元数据与进度，封面就绪后再单独补发。
                // With Publish Together disabled, publish metadata and progress first, then add ready artwork.
                try {
                    auto separateThumbnail = thumbnail ? thumbnail : prepare(false);
                    if (separateThumbnail) {
                        auto updater = controls.DisplayUpdater();
                        updater.Thumbnail(separateThumbnail);
                        updater.Update();
                        Log("Artwork published");
                    }
                } catch (...) { Log("Artwork publication failed", to_hresult()); }
                if (thumbnail) artwork.DiscardPrepared();
            }
            published = true;
        }
        artwork.waitingTrack.reset();
        previous = track;
        {
            std::lock_guard lock(mailbox_->mutex);
            mailbox_->displayed = track;
            if (!(sharingFlags_.load() & 2u) && track.loaded) {
                mailbox_->displayed.title.clear(); mailbox_->displayed.artist.clear(); mailbox_->displayed.album.clear();
            }
            mailbox_->accepting = !mailbox_->closed && enabled && canControl;
        }
        UpdateDeckIndicator(available && !track.detached ? track.deck : 0);
    }

    // ---------- bridge worker 入口 / Bridge-worker entry point ----------

    // 本线程同时拥有隐藏窗口、WinRT apartment、SMTC 事件订阅和消息泵；退出时按相反顺序释放。
    // This thread owns the hidden window, WinRT apartment, SMTC subscriptions and message pump; shutdown releases them in reverse order.
    void Run() noexcept {
        bool apartment = false;
        HWND window{};
        ATOM windowClass{};
        SystemMediaTransportControls controls{nullptr};
        GlobalSystemMediaTransportControlsSessionManager sessionManager{nullptr};
        event_token buttonToken{}, positionToken{};
        bool subscribed = false, positionSubscribed = false;
        try {
#ifdef SMTC_TESTING
            if (workerFault_) workerFault_();
#endif
            init_apartment(apartment_type::multi_threaded);
            apartment = true;
            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = g_module;
            wc.lpszClassName = L"VirtualDJ.SMTC.Plugin";
            windowClass = RegisterClassW(&wc);
            if (!windowClass) throw_last_error();
            // SMTC 需要隐藏的顶层窗口；窗口及消息泵全由桥接线程管理。
            // SMTC requires a hidden top-level window; the bridge thread owns its window and message pump.
            window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                L"VirtualDJ SMTC", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, g_module, nullptr);
            if (!window) throw_last_error();
            auto interop = get_activation_factory<SystemMediaTransportControls, ISystemMediaTransportControlsInterop>();
            check_hresult(interop->GetForWindow(window, guid_of<SystemMediaTransportControls>(), put_abi(controls)));
            controls.IsEnabled(true);
            controls.PlaybackStatus(MediaPlaybackStatus::Paused);
            controls.DisplayUpdater().Type(MediaPlaybackType::Music);
            controls.DisplayUpdater().Update();
            controls.IsPlayEnabled(true);
            controls.IsPauseEnabled(false);
            controls.IsNextEnabled(false);
            controls.IsPreviousEnabled(false);
            controls.IsStopEnabled(false);
            controls.IsFastForwardEnabled(false);
            controls.IsRewindEnabled(false);
            try {
                const auto request = GlobalSystemMediaTransportControlsSessionManager::RequestAsync();
                if (!WaitForAsync(request, mailbox_->stop, "Media session manager initialization")) {
                    if (WaitForSingleObject(mailbox_->stop, 0) == WAIT_OBJECT_0) throw_hresult(E_ABORT);
                    throw_hresult(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
                }
                sessionManager = request.GetResults();
                Log("Windows current-session validation enabled");
            } catch (...) {
                Log("Windows current-session validation is unavailable; media commands will use the legacy behavior", to_hresult());
            }
            buttonToken = controls.ButtonPressed([mailbox = mailbox_, sessionManager](auto const&, auto const& args) noexcept {
                try {
                    std::string source;
                    if (sessionManager) {
                        const auto current = sessionManager.GetCurrentSession();
                        if (current) source = to_string(current.SourceAppUserModelId());
                    }
                    if (args.Button() == SystemMediaTransportControlsButton::Play) mailbox->Push(smtc::Action::Play, source);
                    if (args.Button() == SystemMediaTransportControlsButton::Pause) mailbox->Push(smtc::Action::Pause, source);
                    if (args.Button() == SystemMediaTransportControlsButton::Next) mailbox->Push(smtc::Action::Next, source);
                    if (args.Button() == SystemMediaTransportControlsButton::Previous) mailbox->Push(smtc::Action::Previous, source);
                } catch (...) { Log("Media button handler failed", to_hresult()); }
            });
            subscribed = true;
            positionToken = controls.PlaybackPositionChangeRequested(
                [mailbox = mailbox_, sessionManager](auto const&, auto const& args) noexcept {
                    try {
                        std::string source;
                        if (sessionManager) {
                            const auto current = sessionManager.GetCurrentSession();
                            if (current) source = to_string(current.SourceAppUserModelId());
                        }
                        mailbox->PushSeek(args.RequestedPlaybackPosition().count(), std::move(source));
                    } catch (...) { Log("Playback position handler failed", to_hresult()); }
                });
            positionSubscribed = true;
            Log("SMTC initialized");
            smtc::Track previous;
            bool published = false;
            ArtworkState artwork([mailbox = mailbox_] { SetEvent(mailbox->wake); });
            HRESULT lastError = S_OK;
            const HANDLE events[] = {mailbox_->stop, mailbox_->wake};
            unsigned historyDay = 0;
            auto historyRetryAt = std::chrono::steady_clock::time_point{};
            while (WaitForSingleObject(mailbox_->stop, 0) != WAIT_OBJECT_0) {
                SYSTEMTIME now{}; GetLocalTime(&now);
                const unsigned day = now.wYear * 10000u + now.wMonth * 100u + now.wDay;
                if (day != historyDay && std::chrono::steady_clock::now() >= historyRetryAt) {
                    try {
                        CleanTargetHistory(HistoryDirectory(), now);
                        historyDay = day;
                    } catch (...) {
                        Log("Could not maintain SMTC target history; retrying in one minute", to_hresult());
                        historyRetryAt = std::chrono::steady_clock::now() + std::chrono::minutes(1);
                    }
                }
                try {
                    Poll(controls, sessionManager, previous, published, artwork);
                    if (FAILED(lastError)) Log("SMTC recovered");
                    lastError = S_OK;
                } catch (...) {
                    const auto error = to_hresult();
                    if (error != lastError) Log("SMTC update failed", error);
                    lastError = error;
                    published = false;
                    mediaButtons_.reset();
                    previous = {};
                    artwork.Cancel();
                    artwork.waitingTrack.reset();
                    { std::lock_guard lock(mailbox_->mutex); mailbox_->accepting = false; mailbox_->seekDuration = 0; mailbox_->requests.clear(); }
                    try {
                        controls.IsPlayEnabled(false);
                        controls.IsPauseEnabled(false);
                        controls.IsNextEnabled(false);
                        controls.IsPreviousEnabled(false);
                        controls.PlaybackStatus(MediaPlaybackStatus::Stopped);
                        controls.DisplayUpdater().ClearAll();
                        controls.DisplayUpdater().Update();
                    } catch (...) {}
                    UpdateDeckIndicator(0);
                }
                DWORD delay = (settings_.load() & 1) ? pollingMs_.load() : INFINITE;
                if (artwork.waitingTrack && artwork.pending) {
                    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
                        artwork.deadline - ArtworkState::Clock::now());
                    delay = (std::min)(delay, static_cast<DWORD>(
                        (std::max)(remaining, std::chrono::milliseconds::zero()).count()));
                }
                const DWORD wait = MsgWaitForMultipleObjects(2, events, FALSE, delay, QS_ALLINPUT);
                if (wait == WAIT_OBJECT_0) break;
                if (wait == WAIT_FAILED) throw_last_error();
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        } catch (...) {
            Log("SMTC worker exited after an error; re-enable SMTC to restart", to_hresult());
            UpdateDeckIndicator(0);
        }
        FlushTargetHistory();
        mailbox_->Close();
        if (controls) {
            if (subscribed) { try { controls.ButtonPressed(buttonToken); } catch (...) {} }
            if (positionSubscribed) { try { controls.PlaybackPositionChangeRequested(positionToken); } catch (...) {} }
            try {
                controls.PlaybackStatus(MediaPlaybackStatus::Closed);
                controls.IsEnabled(false);
                controls.DisplayUpdater().ClearAll();
                controls.DisplayUpdater().Update();
            } catch (...) {}
            controls = nullptr;
        }
        if (window) DestroyWindow(window);
        if (windowClass) UnregisterClassW(MAKEINTATOM(windowClass), g_module);
        // 在退出 COM apartment 之前释放该线程持有的 WinRT 会话管理器。
        // Release the thread-owned WinRT session manager before leaving its COM apartment.
        sessionManager = nullptr;
        if (apartment) uninit_apartment();
        // 清理完所有线程资源后才允许宿主回收并重新创建线程。
        // Allow worker reclamation and recreation only after all thread resources have been cleaned up.
        workerRunning_.store(false);
    }
};
}

HRESULT VDJ_API DllGetClassObject(const GUID& clsid, const GUID& iid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (clsid != CLSID_VdjPlugin8 || iid != IID_IVdjPluginBasic8) return CLASS_E_CLASSNOTAVAILABLE;
    try { *object = static_cast<IVdjPlugin8*>(new Plugin); return S_OK; }
    catch (...) { return E_OUTOFMEMORY; }
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) g_module = instance;
    return TRUE;
}
