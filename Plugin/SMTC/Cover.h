#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// 封面子系统只返回已验证、可交给 SMTC 的字节。
// 来源解析在工作线程完成，调用方仅负责把最终字节写入 WinRT 流。
// The artwork subsystem returns only validated bytes suitable for SMTC.
// Source resolution runs on its worker; the caller only writes final bytes into a WinRT stream.
namespace smtc {
using ImageBytes = std::vector<std::uint8_t>;
using Cancelled = std::function<bool()>;
constexpr std::size_t MaxArtworkBytes = 10 * 1000 * 1000;
constexpr std::size_t MaxArtworkInputBytes = 20 * 1000 * 1000;
constexpr unsigned MaxArtworkDimension = 5000;
// 输入最多读取 20 MB；发布结果限制为 10 MB 和 5000×5000，超出时按比例缩小。
// Read at most 20 MB; published artwork is limited to 10 MB and 5000×5000, with proportional resizing.
bool IsNetSearchPath(std::string_view path) noexcept;
bool IsNetSearchPath(std::wstring_view path) noexcept;
ImageBytes NormalizeArtwork(ImageBytes bytes, const Cancelled& cancelled = [] { return false; });

// 只读文件标签并返回内嵌图片，不修改文件，不使用文件图标。
// Read embedded artwork from file tags without modifying the file or using its icon.
ImageBytes ReadEmbeddedArtwork(const std::wstring& path);
std::wstring FindCoverLink(const std::wstring& database, const std::wstring& track,
    const Cancelled& cancelled = [] { return false; });
ImageBytes DownloadArtwork(const std::wstring& url, const Cancelled& cancelled);

class ArtworkWorker {
    // 只保留最新任务与结果；generation 变化即取消旧任务，无历史缓存。
    // Keep only the latest task and result; generation changes cancel old tasks, with no history cache.
public:
    struct Result { std::uint64_t ticket; ImageBytes image; };
    explicit ArtworkWorker(std::function<void()> ready = {});
    ~ArtworkWorker();
    std::uint64_t Request(std::string path, std::string home, std::string cacheKey = {});
    void Cancel();
    std::optional<Result> Take();
    bool Running() const noexcept { return running_.load(); }
private:
    // pending_ 和 result_ 都是单槽位；新 ticket 使旧任务的 cancelled() 立即成立。
    // pending_ and result_ are single slots; a new ticket immediately makes an older job's cancelled() true.
    struct Job { std::uint64_t ticket = 0; std::string path, home, cacheKey; };
    void Run() noexcept;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::atomic<bool> stopped_{false};
    std::atomic<bool> running_{true};
    std::atomic<std::uint64_t> generation_{0};
    std::optional<Job> pending_;
    std::optional<Result> result_;
    std::function<void()> ready_;
    std::mutex lifecycleMutex_;
    std::thread thread_;
};
}
