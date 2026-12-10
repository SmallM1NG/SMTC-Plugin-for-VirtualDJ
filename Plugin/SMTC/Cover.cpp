#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <taglib/fileref.h>
#include <taglib/tfilestream.h>
#include <taglib/tvariant.h>
#include "Cover.h"
#include "Logger.h"
#include <chrono>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>

// 封面处理流水线：识别来源 -> 读取/下载 -> WIC 校验与缩放 -> 交付最新任务结果。
// Artwork pipeline: identify source -> read/download -> WIC validation and resizing -> deliver the newest result.
namespace smtc {
namespace {
using Clock = std::chrono::steady_clock;
struct HttpCloser { void operator()(void* value) const { if (value) WinHttpCloseHandle(value); } };
using Http = std::unique_ptr<void, HttpCloser>;

// ---------- 图片标准化 / Image normalization ----------

ImageBytes EncodeScaledPng(IWICImagingFactory* factory, IWICBitmapSource* source,
    UINT width, UINT height, const Cancelled& cancelled) {
    if (cancelled()) return {};
    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(scaler.put())) ||
        FAILED(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant))) return {};
    winrt::com_ptr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(scaler.get(), GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    winrt::com_ptr<IStream> output;
    output.attach(SHCreateMemStream(nullptr, 0));
    if (!output) return {};
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> encodedFrame;
    winrt::com_ptr<IPropertyBag2> options;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())) ||
        FAILED(encoder->Initialize(output.get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(encodedFrame.put(), options.put())) ||
        FAILED(encodedFrame->Initialize(options.get())) ||
        FAILED(encodedFrame->SetSize(width, height))) return {};
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(encodedFrame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA ||
        FAILED(encodedFrame->WriteSource(converter.get(), nullptr)) || cancelled() ||
        FAILED(encodedFrame->Commit()) || FAILED(encoder->Commit())) return {};
    STATSTG stat{};
    if (FAILED(output->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart <= 0 ||
        stat.cbSize.QuadPart > static_cast<ULONGLONG>(MaxArtworkInputBytes)) return {};
    LARGE_INTEGER start{};
    if (FAILED(output->Seek(start, STREAM_SEEK_SET, nullptr))) return {};
    ImageBytes result(static_cast<std::size_t>(stat.cbSize.QuadPart));
    ULONG read{};
    if (FAILED(output->Read(result.data(), static_cast<ULONG>(result.size()), &read)) || read != result.size()) return {};
    return result;
}

ImageBytes NormalizeArtworkImpl(ImageBytes bytes, const Cancelled& cancelled) {
    if (bytes.empty() || bytes.size() > MaxArtworkInputBytes || cancelled()) return {};
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put())))) return {};
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(factory->CreateStream(stream.put())) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put()))) return {};
    UINT width{}, height{};
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height) return {};
    if (width <= MaxArtworkDimension && height <= MaxArtworkDimension && bytes.size() <= MaxArtworkBytes)
        return bytes;
    const auto pixels = static_cast<unsigned long long>(width) * height;
    if (pixels > 100000000ull) return {};
    double scale = (std::min)({1.0, static_cast<double>(MaxArtworkDimension) / width,
        static_cast<double>(MaxArtworkDimension) / height});
    if (bytes.size() > MaxArtworkBytes)
        scale = (std::min)(scale, std::sqrt(static_cast<double>(MaxArtworkBytes) / bytes.size()) * 0.9);
    UINT targetWidth = (std::max)(1u, static_cast<UINT>(std::lround(width * scale)));
    UINT targetHeight = (std::max)(1u, static_cast<UINT>(std::lround(height * scale)));
    for (unsigned attempt = 0; attempt < 8 && !cancelled(); ++attempt) {
        auto encoded = EncodeScaledPng(factory.get(), frame.get(), targetWidth, targetHeight, cancelled);
        if (encoded.empty()) return {};
        if (encoded.size() <= MaxArtworkBytes) {
            LogEvent(LogLevel::Info, "Artwork",
                "Artwork resized; source=%ux%u bytes=%zu; output=%ux%u bytes=%zu",
                width, height, bytes.size(), targetWidth, targetHeight, encoded.size());
            return encoded;
        }
        const double reduction = (std::min)(0.9,
            std::sqrt(static_cast<double>(MaxArtworkBytes) / encoded.size()) * 0.9);
        const UINT nextWidth = (std::max)(1u, static_cast<UINT>(std::floor(targetWidth * reduction)));
        const UINT nextHeight = (std::max)(1u, static_cast<UINT>(std::floor(targetHeight * reduction)));
        if (nextWidth == targetWidth && nextHeight == targetHeight) return {};
        targetWidth = nextWidth;
        targetHeight = nextHeight;
    }
    return {};
}

// ---------- 来源解析 / Source resolution ----------

std::wstring Attribute(IXmlReader* reader, const wchar_t* name) {
    if (reader->MoveToAttributeByName(name, nullptr) != S_OK) return {};
    const wchar_t* value{};
    UINT size{};
    std::wstring result;
    if (reader->GetValue(&value, &size) == S_OK && value && size <= 32768) result.assign(value, size);
    reader->MoveToElement();
    return result;
}

bool SamePath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

ImageBytes ReadCachedArtwork(const std::wstring& home, const std::wstring& path,
    const std::wstring& cacheKey, const Cancelled& cancelled) {
    const auto directory = std::filesystem::path(home) / L"Cache" / L"Covers";
    const auto filename = std::filesystem::path(path).filename();
    std::vector<std::pair<std::wstring, std::string>> failures;
    // 精确匹配缓存前缀与艺术家、标题，找不到再试原文件名。
    // Match the cache prefix, artist and title exactly, then try the track filename.
    std::vector<std::wstring> candidates;
    if (!cacheKey.empty()) {
        for (const auto* prefix : {L"BI-", L"IT-", L"DC-", L"URL-"})
            candidates.emplace_back(prefix + cacheKey);
    }
    candidates.push_back(filename.stem().wstring());
    candidates.push_back(filename.wstring());
    for (const auto& key : candidates) {
        if (cancelled()) return {};
        if (key.empty()) continue;
        const auto candidate = key + L".jpg";
        if (key.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos) {
            failures.emplace_back(candidate, "invalid filename characters");
            continue;
        }
        const auto file = directory / candidate;
        std::ifstream image(file, std::ios::binary | std::ios::ate);
        if (!image) {
            std::error_code error;
            const auto status = std::filesystem::status(file, error);
            if (status.type() == std::filesystem::file_type::not_found)
                failures.emplace_back(candidate, "file not found");
            else
                failures.emplace_back(candidate, error ? "could not open or inspect file; error=" +
                    std::to_string(error.value()) : "could not open file");
            continue;
        }
        const auto size = image.tellg();
        if (size <= 0 || size > static_cast<std::streamoff>(MaxArtworkInputBytes)) {
            failures.emplace_back(candidate, size < 0 ? "could not read file size" :
                size == 0 ? "empty file" : "file exceeds 20 MB input limit");
            continue;
        }
        ImageBytes bytes(static_cast<std::size_t>(size));
        image.seekg(0);
        if (!image.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
            failures.emplace_back(candidate, "could not read file");
            continue;
        }
        if (cancelled()) return {};
        if (auto normalized = NormalizeArtworkImpl(std::move(bytes), cancelled); !normalized.empty()) return normalized;
        failures.emplace_back(candidate, "image rejected by format or dimension validation");
    }
    if (cancelled()) return {};
    if (cacheKey.empty()) LogEvent(LogLevel::Debug, "Artwork",
        "VirtualDJ cache miss; artist/title filename was unavailable");
    for (const auto& [candidate, reason] : failures)
        LogEvent(LogLevel::Debug, "Artwork", "VirtualDJ cache miss; filename=\"%s\"; reason=%s",
            winrt::to_string(candidate).c_str(), reason.c_str());
    return {};
}

ImageBytes Resolve(const std::string& path, const std::string& home, const std::string& cacheKey,
    const Cancelled& cancelled) {
    const std::wstring widePath(winrt::to_hstring(path));
    const bool online = IsNetSearchPath(widePath);
    if (!online) {
        auto bytes = ReadEmbeddedArtwork(widePath);
        if (cancelled()) return {};
        if (auto normalized = NormalizeArtworkImpl(std::move(bytes), cancelled); !normalized.empty()) {
            LogEvent(LogLevel::Info, "Artwork", "Embedded tag image found; bytes=%zu", normalized.size());
            return normalized;
        }
        if (!home.empty()) {
            auto cached = ReadCachedArtwork(std::wstring(winrt::to_hstring(home)), widePath,
                std::wstring(winrt::to_hstring(cacheKey)), cancelled);
            if (!cached.empty()) {
                LogEvent(LogLevel::Info, "Artwork", "VirtualDJ cached image found; bytes=%zu", cached.size());
                return cached;
            }
        }
        return {};
    }
    if (cancelled()) return {};
    if (home.empty()) { LogEvent(LogLevel::Warning, "Artwork", "Online cover lookup skipped: VirtualDJ data folder is unavailable"); return {}; }
    const auto database = std::filesystem::path(std::wstring(winrt::to_hstring(home))) / L"database.xml";
    const auto url = FindCoverLink(database.wstring(), widePath, cancelled);
    if (!url.empty() && !cancelled()) {
        LogEvent(LogLevel::Info, "Artwork", "Main database cover link found; downloading image");
        auto image = DownloadArtwork(url, cancelled);
        if (image.empty() && !cancelled()) LogEvent(LogLevel::Warning, "Artwork", "Online cover download failed or image was rejected; no automatic retry for this track");
        return image;
    }
    if (!cancelled()) LogEvent(LogLevel::Info, "Artwork", "No usable online cover link obtained from the main database; no automatic retry for this track");
    return {};
}
}

// ---------- 可复用读取接口 / Reusable source readers ----------

bool IsNetSearchPath(std::string_view path) noexcept {
    constexpr std::string_view prefix = "netsearch://";
    if (path.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const char value = path[i];
        const char expected = prefix[i];
        if ((value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value) != expected) return false;
    }
    return true;
}

bool IsNetSearchPath(std::wstring_view path) noexcept {
    constexpr std::wstring_view prefix = L"netsearch://";
    return path.size() >= prefix.size() &&
        CompareStringOrdinal(path.data(), static_cast<int>(prefix.size()), prefix.data(),
            static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

ImageBytes NormalizeArtwork(ImageBytes bytes, const Cancelled& cancelled) {
    return NormalizeArtworkImpl(std::move(bytes), cancelled);
}

ImageBytes ReadEmbeddedArtwork(const std::wstring& path) {
    if (path.empty() || IsNetSearchPath(path)) return {};
    TagLib::FileStream stream(path.c_str(), true);
    if (!stream.isOpen()) return {};
    TagLib::FileRef file(&stream, false);
    if (file.isNull()) return {};
    ImageBytes fallback;
    for (const auto& picture : file.complexProperties("PICTURE")) {
        const auto data = picture.value("data").toByteVector();
        if (data.isEmpty() || data.size() > MaxArtworkInputBytes) continue;
        ImageBytes bytes(data.begin(), data.end());
        if (picture.value("pictureType").toString() == "Front Cover") return bytes;
        if (fallback.empty()) fallback = std::move(bytes);
    }
    return fallback;
}

std::wstring FindCoverLink(const std::wstring& database, const std::wstring& track,
    const Cancelled& cancelled) {
    // 流式只读 XML，禁止 DTD，限制深度、文件大小和扫描时间。
    // Stream XML read-only, prohibit DTDs and bound depth, file size and scan time.
    winrt::com_ptr<IStream> input;
    if (FAILED(SHCreateStreamOnFileEx(database.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
        FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, input.put()))) return {};
    STATSTG stat{};
    if (FAILED(input->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > 512ull * 1024 * 1024) return {};
    winrt::com_ptr<IXmlReader> reader;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), reader.put_void(), nullptr))) return {};
    if (FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64)) ||
        FAILED(reader->SetInput(input.get()))) return {};
    const auto started = Clock::now();
    const std::wstring id = IsNetSearchPath(track) ? track.substr(12) : L"";
    bool inSong = false, selected = false;
    XmlNodeType node{};
    while (!cancelled() && Clock::now() - started < std::chrono::seconds(4) && reader->Read(&node) == S_OK) {
        const wchar_t* name{};
        if (FAILED(reader->GetLocalName(&name, nullptr)) || !name) continue;
        if (node == XmlNodeType_Element && wcscmp(name, L"Song") == 0) {
            const bool empty = reader->IsEmptyElement() != FALSE;
            selected = SamePath(Attribute(reader.get(), L"FilePath"), track);
            inSong = !empty;
        } else if (node == XmlNodeType_EndElement && wcscmp(name, L"Song") == 0) {
            inSong = false; selected = false;
        } else if (node == XmlNodeType_Element && inSong && wcscmp(name, L"Link") == 0) {
            const bool matches = selected || (!id.empty() && Attribute(reader.get(), L"NetSearch") == id);
            if (matches) return Attribute(reader.get(), L"Cover");
        }
    }
    return {};
}

ImageBytes DownloadArtwork(const std::wstring& url, const Cancelled& cancelled) {
    if (url.empty() || url.size() > 8192 || cancelled()) return {};
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength =
        parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) ||
        parts.dwUserNameLength || parts.dwPasswordLength) return {};
    Http session(WinHttpOpen(L"VirtualDJ-SMTC/0.2.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session) return {};
    WinHttpSetTimeouts(session.get(), 1000, 1000, 1000, 1000);
    DWORD redirects = 1;
    WinHttpSetOption(session.get(), WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &redirects, sizeof(redirects));
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    Http connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection || cancelled()) return {};
    std::wstring target(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (target.empty()) target = L"/";
    const wchar_t* accept[] = {L"image/*", nullptr};
    Http request(WinHttpOpenRequest(connection.get(), L"GET", target.c_str(), nullptr,
        WINHTTP_NO_REFERER, accept, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!request) return {};
    // 封面请求不继承浏览器登录信息、Cookie 或 Windows 自动认证。
    // Cover requests do not inherit browser credentials, cookies or automatic Windows authentication.
    DWORD disabled = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled));
    DWORD auth = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_AUTOLOGON_POLICY, &auth, sizeof(auth));
    struct AsyncState {
        std::atomic<unsigned> refs{1};
        HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::atomic<DWORD> status{0}, length{0};
        std::array<std::uint8_t, 16384> buffer{};
        void Release() { if (refs.fetch_sub(1) == 1) delete this; }
        ~AsyncState() { if (done) CloseHandle(done); }
        static void CALLBACK Callback(HINTERNET, DWORD_PTR context, DWORD event, void*, DWORD bytes) {
            auto* state = reinterpret_cast<AsyncState*>(context);
            if (!state) return;
            if (event == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) { state->Release(); return; }
            if (event == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE || event == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
                event == WINHTTP_CALLBACK_STATUS_READ_COMPLETE || event == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
                state->length.store(bytes); state->status.store(event); SetEvent(state->done);
            }
        }
    };
    auto* state = new AsyncState;
    struct StateOwner { AsyncState* state; ~StateOwner() { state->Release(); } } owner{state};
    if (!state->done) return {};
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state);
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) return {};
    if (WinHttpSetStatusCallback(request.get(), AsyncState::Callback,
        WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK) return {};
    // 取消请求后仍可能回调，直到 HANDLE_CLOSING 才释放句柄持有的上下文引用。
    // Callbacks can arrive after cancellation; retain handle-owned context until HANDLE_CLOSING.
    state->refs.fetch_add(1);
    Http active(request.release());
    const auto started = Clock::now();
    const auto wait = [&](DWORD expected) {
        // 整个下载共享五秒期限，每 25 ms 检查取消，避免旧请求拖延切歌。
        // Use a shared five-second download deadline and check cancellation every 25 ms to avoid delaying track changes.
        while (!cancelled() && Clock::now() - started < std::chrono::seconds(5)) {
            const DWORD result = WaitForSingleObject(state->done, 25);
            if (result == WAIT_OBJECT_0) return state->status.load() == expected && !cancelled();
            if (result != WAIT_TIMEOUT) break;
        }
        return false;
    };
    if (!WinHttpSendRequest(active.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, context) || !wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE)) return {};
    if (!WinHttpReceiveResponse(active.get(), nullptr) || !wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return {};
    DWORD status{}, size = sizeof(status);
    if (!WinHttpQueryHeaders(active.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200) return {};
    ImageBytes bytes;
    for (;;) {
        if (cancelled() || !WinHttpReadData(active.get(), state->buffer.data(), static_cast<DWORD>(state->buffer.size()), nullptr) ||
            !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return {};
        const DWORD read = state->length.load();
        if (!read) return NormalizeArtworkImpl(std::move(bytes), cancelled);
        if (bytes.size() + read > MaxArtworkInputBytes) return {};
        bytes.insert(bytes.end(), state->buffer.begin(), state->buffer.begin() + read);
    }
}

// ---------- 单任务封面工作线程 / Single-job artwork worker ----------

ArtworkWorker::ArtworkWorker(std::function<void()> ready) : ready_(std::move(ready)), thread_([this] { Run(); }) {}
ArtworkWorker::~ArtworkWorker() {
    stopped_.store(true);
    Cancel();
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
}
std::uint64_t ArtworkWorker::Request(std::string path, std::string home, std::string cacheKey) {
    // 已退出的线程仍有可回收句柄；仅在新任务到来时重建，不循环重试失败曲目。
    // An exited thread remains joinable; recreate it on a new request without retrying failed tracks in a loop.
    std::lock_guard lifecycle(lifecycleMutex_);
    if (!running_.load()) {
        if (thread_.joinable()) thread_.join();
        LogEvent(LogLevel::Info, "Artwork", "New artwork request; restarting exited worker");
        running_.store(true);
        try { thread_ = std::thread([this] { Run(); }); }
        catch (...) { running_.store(false); throw; }
    }
    std::lock_guard lock(mutex_);
    const auto ticket = ++generation_;
    pending_ = Job{ticket, std::move(path), std::move(home), std::move(cacheKey)};
    result_.reset();
    wake_.notify_one();
    return ticket;
}
void ArtworkWorker::Cancel() {
    std::lock_guard lock(mutex_);
    ++generation_;
    pending_.reset(); result_.reset();
}
std::optional<ArtworkWorker::Result> ArtworkWorker::Take() {
    std::lock_guard lock(mutex_);
    auto result = std::move(result_);
    result_.reset();
    return result;
}
void ArtworkWorker::Run() noexcept {
    bool apartment = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartment = true;
        while (!stopped_.load()) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return stopped_.load() || pending_.has_value(); });
                if (stopped_.load()) break;
                job = std::move(*pending_); pending_.reset();
            }
            const auto cancelled = [&] { return stopped_.load() || generation_.load() != job.ticket; };
            LogEvent(LogLevel::Debug, "Artwork", "Artwork lookup started; request=%llu", static_cast<unsigned long long>(job.ticket));
            ImageBytes image;
            try { image = Resolve(job.path, job.home, job.cacheKey, cancelled); }
            catch (...) { LogEvent(LogLevel::Error, "Artwork", "Lookup exception; HRESULT=0x%08lX", static_cast<unsigned long>(winrt::to_hresult())); }
            bool notify = false;
            {
                std::lock_guard lock(mutex_);
                if (!cancelled()) { result_ = Result{job.ticket, std::move(image)}; notify = true; }
                else LogEvent(LogLevel::Debug, "Artwork", "Artwork result ignored because the track changed or SMTC stopped; request=%llu", static_cast<unsigned long long>(job.ticket));
            }
            if (notify && ready_) ready_();
        }
    } catch (...) { LogEvent(LogLevel::Error, "Artwork", "Worker failed; HRESULT=0x%08lX", static_cast<unsigned long>(winrt::to_hresult())); }
    if (apartment) winrt::uninit_apartment();
    running_.store(false);
}
}
