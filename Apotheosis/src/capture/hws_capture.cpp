#include "hws_capture.h"
#include "vendor/hwscapture.h"
#include "../runtime/latency_probe.h"
#include "../runtime/pipeline_timings.h"

#include <objbase.h>

#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace hws_capture {
namespace {

// Resolve the vendor ABI on demand. Other capture backends can run without it.
struct Sdk {
    HMODULE library = nullptr;
    bool initialized = false;
    decltype(&HWS_Init) init = nullptr;
    decltype(&HWS_Shutdown) shutdown = nullptr;
    decltype(&HWS_GetApiVersion) apiVersion = nullptr;
    decltype(&HWS_RefreshDeviceList) refresh = nullptr;
    decltype(&HWS_GetVideoDeviceCount) deviceCount = nullptr;
    decltype(&HWS_GetVideoDeviceInfo) deviceInfo = nullptr;
    decltype(&HWS_GetVideoCapabilityCount) capabilityCount = nullptr;
    decltype(&HWS_GetVideoCapability) capability = nullptr;
    decltype(&HWS_CreateVideoInput) createInput = nullptr;
    decltype(&HWS_SetVideoInputConfig) setInput = nullptr;
    decltype(&HWS_SetVideoFrameCallback) setCallback = nullptr;
    decltype(&HWS_Start) start = nullptr;
    decltype(&HWS_Stop) stop = nullptr;
    decltype(&HWS_DestroyPort) destroy = nullptr;

    ~Sdk() { unload(); }

    void unload() {
        if (initialized) shutdown();
        if (library) FreeLibrary(library);
        initialized = false;
        library = nullptr;
    }

    template<class Function>
    void resolve(Function& function, const char* name) const {
        function = reinterpret_cast<Function>(GetProcAddress(library, name));
        if (!function) throw std::runtime_error(std::string("hwscapture.dll: missing ") + name);
    }

    void load() {
        if (initialized) return;
        wchar_t program[32768];
        const DWORD length = GetModuleFileNameW(nullptr, program, static_cast<DWORD>(std::size(program)));
        if (!length || length >= std::size(program))
            throw std::runtime_error("cannot locate hwscapture.dll beside Apotheosis.exe");
        const auto path = std::filesystem::path(program).parent_path() / L"hwscapture.dll";
        library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                                       LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library)
            throw std::runtime_error("cannot load x64 hwscapture.dll (Windows error " +
                                     std::to_string(GetLastError()) + ")");
        try {
            resolve(init, "HWS_Init");
            resolve(shutdown, "HWS_Shutdown");
            resolve(apiVersion, "HWS_GetApiVersion");
            resolve(refresh, "HWS_RefreshDeviceList");
            resolve(deviceCount, "HWS_GetVideoDeviceCount");
            resolve(deviceInfo, "HWS_GetVideoDeviceInfo");
            resolve(capabilityCount, "HWS_GetVideoCapabilityCount");
            resolve(capability, "HWS_GetVideoCapability");
            resolve(createInput, "HWS_CreateVideoInput");
            resolve(setInput, "HWS_SetVideoInputConfig");
            resolve(setCallback, "HWS_SetVideoFrameCallback");
            resolve(start, "HWS_Start");
            resolve(stop, "HWS_Stop");
            resolve(destroy, "HWS_DestroyPort");
            check(init(), "HWS_Init");
            initialized = true;
            if (apiVersion() != HWS_SDK_API_VERSION)
                throw std::runtime_error("hwscapture.dll must be from HWS Capture SDK v6.0.0");
        } catch (...) {
            unload();
            throw;
        }
    }

    static void check(HWS_RESULT result, const char* operation) {
        if (result != HWS_OK)
            throw std::runtime_error(std::string(operation) + " failed (" +
                                     std::to_string(result) + ")");
    }
};

// Enumeration and port lifecycle share the same COM apartment and SDK instance.
class SdkThread {
public:
    SdkThread() : worker_([this] { run(); }) {}

    ~SdkThread() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        worker_.join();
    }

    template<class Function>
    auto call(Function function) {
        using Result = std::invoke_result_t<Function, Sdk&>;
        auto task = std::make_shared<std::packaged_task<Result(Sdk&)>>(
            [function = std::move(function)](Sdk& sdk) { sdk.load(); return function(sdk); });
        auto result = task->get_future();
        {
            std::lock_guard lock(mutex_);
            commands_.emplace_back([task](Sdk& sdk) { (*task)(sdk); });
        }
        ready_.notify_one();
        return result.get();
    }

private:
    void run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            Sdk sdk;
            for (;;) {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return stopping_ || !commands_.empty(); });
                if (stopping_ && commands_.empty()) break;
                auto command = std::move(commands_.front());
                commands_.pop_front();
                lock.unlock();
                command(sdk);
            }
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::function<void(Sdk&)>> commands_;
    bool stopping_ = false;
    std::thread worker_;
};

// Stop the SDK and join its COM thread as soon as the final operation or
// capture ends, before the process enters static destruction.
class SdkSession {
public:
    SdkSession() {
        auto& pool = state();
        std::lock_guard lock(pool.mutex);
        if (!pool.thread) pool.thread = std::make_unique<SdkThread>();
        ++pool.users;
        thread_ = pool.thread.get();
    }

    ~SdkSession() {
        auto& pool = state();
        std::lock_guard lock(pool.mutex);
        if (--pool.users == 0) pool.thread.reset();
    }

    SdkSession(const SdkSession&) = delete;
    SdkSession& operator=(const SdkSession&) = delete;
    SdkThread* operator->() const { return thread_; }

private:
    struct Pool {
        std::mutex mutex;
        std::unique_ptr<SdkThread> thread;
        int users = 0;
    };
    static Pool& state() {
        static Pool pool;
        return pool;
    }
    SdkThread* thread_ = nullptr;
};

const char* formatName(HWS_PIXEL_FORMAT format) {
    switch (format) {
        case HWS_PIXFMT_NV12: return "NV12";
        case HWS_PIXFMT_YUY2: return "YUY2";
        case HWS_PIXFMT_RGB24: return "RGB24";
        case HWS_PIXFMT_RGB32: return "RGB32";
        case HWS_PIXFMT_MJPG: return "MJPG";
        default: return nullptr;
    }
}

HWS_PIXEL_FORMAT parseFormat(const std::string& name) {
    for (auto format : {HWS_PIXFMT_NV12, HWS_PIXFMT_YUY2, HWS_PIXFMT_RGB24,
                        HWS_PIXFMT_RGB32, HWS_PIXFMT_MJPG})
        if (name == formatName(format)) return format;
    return HWS_PIXFMT_UNKNOWN;
}

std::string deviceKey(std::string_view id) {
    // The path is stable across enumeration and hex keeps it safe in both INI readers.
    constexpr char hex[] = "0123456789abcdef";
    std::string key = "hws:";
    for (unsigned char byte : id) {
        key += hex[byte >> 4];
        key += hex[byte & 15];
    }
    return key;
}

bool validMode(HWS_PIXEL_FORMAT format, int width, int height) {
    return formatName(format) && width > 0 && height > 0 && width <= 8192 && height <= 8192 &&
        ((format != HWS_PIXFMT_NV12 && format != HWS_PIXFMT_YUY2) || !(width & 1)) &&
        (format != HWS_PIXFMT_NV12 || !(height & 1));
}

void readFormats(const Sdk& sdk, MFDeviceInfo& device) {
    const int count = sdk.capabilityCount(device.index);
    for (int index = 0; index < count; ++index) {
        HWS_VIDEO_FORMAT mode{};
        if (sdk.capability(device.index, index, &mode) != HWS_OK ||
            !validMode(mode.pixelFormat, mode.width, mode.height) ||
            mode.fpsNum <= 0 || mode.fpsDen <= 0) continue;
        const int fps = static_cast<int>(std::lround(double(mode.fpsNum) / mode.fpsDen));
        if (fps < 1 || fps > 1000) continue;
        const char* format = formatName(mode.pixelFormat);
        auto cap = std::find_if(device.caps.begin(), device.caps.end(), [&](const auto& item) {
            return item.format == format && item.width == mode.width && item.height == mode.height;
        });
        if (cap == device.caps.end()) {
            device.caps.push_back({format, mode.width, mode.height, {fps}, true});
        } else if (std::find(cap->fps.begin(), cap->fps.end(), fps) == cap->fps.end()) {
            cap->fps.push_back(fps);
        }
    }
    for (auto& cap : device.caps) std::sort(cap.fps.begin(), cap.fps.end());
    device.caps_probed = true;
}

std::vector<MFDeviceInfo> readDevices(const Sdk& sdk) {
    Sdk::check(sdk.refresh(), "HWS_RefreshDeviceList");
    const int count = sdk.deviceCount();
    if (count < 0) throw std::runtime_error("HWS_GetVideoDeviceCount failed");
    std::vector<MFDeviceInfo> devices;
    for (int index = 0; index < count; ++index) {
        HWS_DEVICE_INFO info{};
        if (sdk.deviceInfo(index, &info) != HWS_OK || !info.id[0]) continue;
        MFDeviceInfo device{};
        device.index = index;
        device.friendly_name = deviceKey({info.id, strnlen(info.id, sizeof(info.id))});
        device.name = std::string(info.name, strnlen(info.name, sizeof(info.name)));
        if (device.name.empty()) device.name = "HWS " + std::to_string(index + 1);
        devices.push_back(std::move(device));
    }
    return devices;
}

struct Frame {
    std::shared_ptr<const std::vector<uint8_t>> pixels;
    int side;
    HWS_PIXEL_FORMAT format;
    capture::Nv12ColorSpec color;
    int64_t received;
};

class HwsCapture final : public IScreenCapture {
public:
    explicit HwsCapture(int side) : side_(side) {}

    ~HwsCapture() override {
        if (port_) sdk_->call([this](Sdk& sdk) { close(sdk); });
    }

    void select(const std::string& key, std::string format, int width, int height, int fps) {
        sdk_->call([&](Sdk& sdk) {
            auto devices = readDevices(sdk);
            auto selected = std::find_if(devices.begin(), devices.end(), [&](const auto& device) {
                return device.friendly_name == key;
            });
            if (selected == devices.end()) throw std::runtime_error("selected HWS device is offline");
            auto pixelFormat = parseFormat(format);
            if (!validMode(pixelFormat, width, height) || fps < 1 || fps > 1000) {
                readFormats(sdk, *selected);
                if (!mfcap::PickBest(*selected, width, height, fps, format, width, height, fps))
                    throw std::runtime_error("no supported HWS formats found");
                pixelFormat = parseFormat(format);
            }
            const HWS_VIDEO_INPUT_CONFIG config{selected->index, width, height, fps, pixelFormat,
                HWS_COLOR_SPACE_AUTO, HWS_COLOR_RANGE_AUTO, 4};
            open(sdk, config);
        });
        std::cout << "[Capture] HWS SDK requested " << format << " "
                  << width << 'x' << height << '@' << fps << std::endl;
    }

private:
    void open(Sdk& sdk, const HWS_VIDEO_INPUT_CONFIG& config) {
        port_ = sdk.createInput();
        if (!port_) throw std::runtime_error("HWS_CreateVideoInput failed");
        try {
            Sdk::check(sdk.setInput(port_, &config), "HWS_SetVideoInputConfig");
            Sdk::check(sdk.setCallback(port_, onFrame, this), "HWS_SetVideoFrameCallback");
            Sdk::check(sdk.start(port_), "HWS_Start");
        } catch (...) {
            close(sdk);
            throw;
        }
    }

public:
    void EnableRawNv12(bool enabled) override { rawEnabled_ = enabled && !(side_ & 1); }
    bool RawNv12Enabled() const override {
        return rawEnabled_ && nv12AtOutputSize_.load(std::memory_order_relaxed);
    }
    bool SupportsEventWait() const override { return true; }
    bool WaitFrame(int ms) override {
        std::unique_lock lock(mutex_);
        return ready_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return pending_.pixels != nullptr; });
    }
    int64_t GetLastFrameCaptureNs() const override { return lastDelivered_; }
    int GetSourceFpsEstimate() const override { return sourceFps_.load(std::memory_order_relaxed); }
    void SetOpticLumaArea(capture::OpticLumaArea area) override { opticLuma_.setArea(area); }
    capture::OpticLumaFrame TakeOpticLuma() override { return opticLuma_.take(); }

    capture::RawNv12Frame GetNextFrameNv12() override {
        auto frame = take(true);
        if (!frame.pixels) return {};
        return {std::move(frame.pixels), side_, side_, side_, 0, 0, side_, side_, frame.received,
                frame.color.limitedRange, frame.color.matrix};
    }

    cv::Mat GetNextFrameCpu() override {
        auto frame = take(false);
        if (!frame.pixels) return {};
        cv::Mat bgr;
        if (frame.format == HWS_PIXFMT_MJPG) {
            const cv::Mat jpeg(1, static_cast<int>(frame.pixels->size()), CV_8UC1,
                               const_cast<uint8_t*>(frame.pixels->data()));
            auto decoded = cv::imdecode(jpeg, cv::IMREAD_COLOR);
            if (decoded.empty()) return {};
            opticLuma_.offer(decoded, frame.received);
            const int side = std::min({side_, decoded.cols, decoded.rows});
            bgr = decoded(cv::Rect((decoded.cols - side) / 2, (decoded.rows - side) / 2, side, side));
        } else if (frame.format == HWS_PIXFMT_RGB24 || frame.format == HWS_PIXFMT_RGB32) {
            const bool alpha = frame.format == HWS_PIXFMT_RGB32;
            const cv::Mat rgb(frame.side, frame.side, alpha ? CV_8UC4 : CV_8UC3,
                              const_cast<uint8_t*>(frame.pixels->data()));
            if (alpha) cv::cvtColor(rgb, bgr, cv::COLOR_BGRA2BGR);
            else bgr = rgb.clone();
        } else {
            bgr = convertYuv(frame);
        }
        if (bgr.cols != side_) cv::resize(bgr, bgr, {side_, side_});
        return bgr;
    }

private:
    void close(Sdk& sdk) {
        // Follow the vendor teardown order. The callback state lives until DestroyPort returns.
        sdk.setCallback(port_, nullptr, nullptr);
        sdk.stop(port_);
        sdk.destroy(port_);
        port_ = nullptr;
    }

    static void __stdcall onFrame(const HWS_VIDEO_FRAME* sample, void* context) noexcept {
        if (!sample) return;
        auto& self = *static_cast<HwsCapture*>(context);
        try {
            self.publish(*sample, runtime::latency::nowNs());
        } catch (...) {
            // No C++ exception may cross the SDK callback boundary.
        }
    }

    void publish(const HWS_VIDEO_FRAME& sample, int64_t received) {
        if (!sample.data[0] || !validMode(sample.pixelFormat, sample.width, sample.height)) return;
        // Concurrent or backlogged producers may drop frames without holding up the SDK.
        std::unique_lock producer(producerMutex_, std::try_to_lock);
        if (!producer) return;
        noteSourceFrame(received);
        for (auto& buffer : buffers_) {
            if (buffer && buffer.use_count() != 1) continue;
            if (!buffer) buffer = std::make_shared<std::vector<uint8_t>>();
            const int side = copySample(sample, *buffer, received);
            if (!side) return;
            // Raw callbacks carry no color metadata. Use limited YUV and the
            // SDK's SD/HD automatic matrix convention with original dimensions.
            const capture::Nv12ColorSpec color{true, sample.height >= 720 ?
                capture::Nv12ColorMatrix::Bt709 : capture::Nv12ColorMatrix::Bt601};
            {
                std::lock_guard lock(mutex_);
                if (received <= lastPublished_) return;
                pending_ = {buffer, side, sample.pixelFormat, color, received};
                lastPublished_ = received;
                nv12AtOutputSize_.store(sample.pixelFormat == HWS_PIXFMT_NV12 && side == side_,
                                        std::memory_order_relaxed);
            }
            ready_.notify_one();
            return;
        }
    }

    int copySample(const HWS_VIDEO_FRAME& sample, std::vector<uint8_t>& dst, int64_t received) {
        const int stride = sample.stride[0];
        const bool nv12 = sample.pixelFormat == HWS_PIXFMT_NV12;
        const bool yuy2 = sample.pixelFormat == HWS_PIXFMT_YUY2;
        const int channels = nv12 ? 1 : yuy2 ? 2 : sample.pixelFormat == HWS_PIXFMT_RGB24 ? 3 : 4;
        int side = std::min({side_, sample.width, sample.height});
        if (sample.pixelFormat == HWS_PIXFMT_MJPG) {
            // HWS v6 uses stride[0] as the compressed byte count for MJPEG.
            const auto maxBytes = std::max<int64_t>(65536, int64_t(sample.width) * sample.height * 4);
            if (stride <= 0 || stride > maxBytes) return 0;
            dst.assign(sample.data[0], sample.data[0] + stride);
            return side;
        }
        if (stride == INT_MIN || std::abs(stride) < sample.width * channels ||
            ((nv12 || yuy2) && stride < 0)) return 0;
        if (nv12 || yuy2) side &= ~1;
        if (side < 2) return 0;
        const int left = ((sample.width - side) / 2) & ((nv12 || yuy2) ? ~1 : ~0);
        const int top = ((sample.height - side) / 2) & (nv12 ? ~1 : ~0);
        const int uvStride = sample.stride[1] ? sample.stride[1] : stride;
        if (nv12 && uvStride < sample.width) return 0;
        const int rowBytes = side * channels;
        dst.resize(size_t(rowBytes) * (nv12 ? side + side / 2 : side));
        for (int row = 0; row < side; ++row)
            std::memcpy(dst.data() + size_t(row) * rowBytes,
                        sample.data[0] + ptrdiff_t(top + row) * stride + left * channels, rowBytes);
        if (nv12) {
            const auto* uv = sample.data[1] ? sample.data[1]
                : sample.data[0] + size_t(stride) * sample.height;
            for (int row = 0; row < side / 2; ++row)
                std::memcpy(dst.data() + size_t(side + row) * side,
                            uv + size_t(top / 2 + row) * uvStride + left, side);
        }
        const auto* lumaBase = stride < 0 ? sample.data[0] + ptrdiff_t(sample.height - 1) * stride : sample.data[0];
        opticLuma_.offer(lumaBase, sample.width, sample.height, stride, channels, received);
        return side;
    }

    static cv::Mat convertYuv(const Frame& frame) {
        const int side = frame.side;
        const bool nv12 = frame.format == HWS_PIXFMT_NV12;
        cv::Mat bgr(side, side, CV_8UC3);
        const auto* plane = frame.pixels->data();
        const auto* uv = plane + size_t(side) * side;
        for (int row = 0; row < side; ++row) {
            const auto* y = plane + size_t(row) * side * (nv12 ? 1 : 2);
            const auto* chroma = nv12 ? uv + size_t(row / 2) * side : y;
            auto* output = bgr.ptr<cv::Vec3b>(row);
            for (int col = 0; col < side; ++col) {
                const int pair = col & ~1;
                const auto color = nv12
                    ? capture::nv12ToBgr(y[col], chroma[pair], chroma[pair + 1], frame.color)
                    : capture::nv12ToBgr(y[2 * col], chroma[2 * pair + 1], chroma[2 * pair + 3], frame.color);
                output[col] = {color.b, color.g, color.r};
            }
        }
        return bgr;
    }

    Frame take(bool nv12Only) {
        Frame frame{};
        {
            std::lock_guard lock(mutex_);
            if (nv12Only && (pending_.format != HWS_PIXFMT_NV12 || pending_.side != side_))
                return {};
            frame = std::exchange(pending_, {});
        }
        if (frame.pixels) {
            lastDelivered_ = frame.received;
            runtime::timing::interval(runtime::timing::Step::CaptureRead, frame.received,
                                      runtime::timing::nowNs(), frame.received);
        }
        return frame;
    }

    void noteSourceFrame(int64_t received) {
        if (!fpsStart_) fpsStart_ = received;
        ++fpsFrames_;
        const int64_t elapsed = received - fpsStart_;
        if (elapsed < 1000000000LL) return;
        sourceFps_.store(static_cast<int>(std::lround(fpsFrames_ * 1e9 / elapsed)),
                         std::memory_order_relaxed);
        fpsStart_ = received;
        fpsFrames_ = 0;
    }

    SdkSession sdk_;
    const int side_;
    HWS_PORT port_ = nullptr;
    bool rawEnabled_ = false;
    std::atomic<bool> nv12AtOutputSize_{false};
    std::atomic<int> sourceFps_{0};
    int64_t fpsStart_ = 0;
    int fpsFrames_ = 0;
    int64_t lastDelivered_ = 0;
    int64_t lastPublished_ = 0;
    std::mutex producerMutex_;
    std::array<std::shared_ptr<std::vector<uint8_t>>, 4> buffers_;
    std::mutex mutex_;
    std::condition_variable ready_;
    Frame pending_{};
    capture::OpticLumaTap opticLuma_;
};

}

std::vector<MFDeviceInfo> EnumerateDevices(std::string& error) {
    error.clear();
    try {
        SdkSession session;
        return session->call([](Sdk& sdk) {
            auto devices = readDevices(sdk);
            for (auto& device : devices) readFormats(sdk, device);
            return devices;
        });
    } catch (const std::exception& e) {
        error = e.what();
        return {};
    }
}

std::unique_ptr<IScreenCapture> Create(const std::string& key, const std::string& format,
                                       int width, int height, int fps, int outputSide) {
    if (key.empty() || outputSide < 2) return {};
    try {
        auto capture = std::make_unique<HwsCapture>(outputSide);
        capture->select(key, format, width, height, fps);
        return capture;
    } catch (const std::exception& e) {
        std::cerr << "[Capture] HWS SDK: " << e.what() << std::endl;
        return {};
    }
}

}
