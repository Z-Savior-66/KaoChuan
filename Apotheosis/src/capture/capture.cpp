#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <iostream>
#include <atomic>
#include <thread>
#include <mutex>
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <timeapi.h>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <optional>
#include <queue>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "capture.h"
#include "capture_recovery.h"
#include "depth/depth_worker.h"
#include "runtime/world_state.h"
#include "runtime/inference_geometry.h"
#include "runtime/active_hotkey.h"
#include "runtime/optic_recognition.h"
#include "capture/auto_capture.h"
#include "crosshair/crosshair_runtime.h"
#include "tensorrt/nvinf.h"
#include "Apotheosis.h"
#include "keycodes.h"
#include "keyboard_listener.h"
#include "other_tools.h"
#include "mf_capture.h"
#include "magewell_capture.h"
#include "capture_card_probe.h"
#include "dshow_capture.h"
#include "hws_capture.h"
#include "stream_capture.h"
#include "ndi_capture.h"
#include "l2_capture.h"
#include "dxgi_capture.h"
#include "win32_capture.h"
#include "wgc_capture.h"
#include "runtime/active_hotkey.h"
#include "runtime/latency_probe.h"
#include "runtime/config_snapshot.h"
#include "runtime/sched_boost.h"
#include "gpu_color_ops.h"
#include <cuda_runtime.h>
#include "capture_utils.h"
#include "macro/rule_sources.h"

extern std::atomic<bool> detector_model_changed;

cv::Mat latestFrame;
std::atomic<uint64_t> latestFrameVersion{0};
std::atomic<int> cpuFrameDemand{0};
std::mutex frameMutex;

int screenWidth = 0;
int screenHeight = 0;

std::atomic<int> captureFrameCount(0);
std::atomic<int> captureFps(0);
std::chrono::time_point<std::chrono::high_resolution_clock> captureFpsStartTime;

std::atomic<int> captureSourceFps(0);
std::atomic<int> captureSourceFrameCount(0);

std::atomic<int> captureSenderSpanFps(0);
std::atomic<int> captureWireLostFps(0);
std::atomic<int> capturePartialLostFps(0);
std::atomic<int> capturePcapKernelDroppedFps(0);
std::atomic<int> capturePcapIfDroppedFps(0);
std::chrono::time_point<std::chrono::high_resolution_clock> captureSourceFpsStartTime;

std::deque<cv::Mat> frameQueue;

namespace
{

struct CaptureThreadConfig
{
    std::string capture_device;
    std::string capture_source;
    std::string capture_device_api;
    std::string capture_stream_url;
    std::string capture_ndi_source;
    std::string capture_l2_device;
    std::string capture_dxgi_output;
    std::string capture_wgc_target;
    std::string capture_format;
    int  capture_width  = 0;
    int  capture_height = 0;
    int  capture_fps    = 0;
    bool capture_gpu_decode = true;
    bool capture_nv12_direct = true;
    int  detection_resolution = 0;
    bool adaptive_inference_size = false;
    bool circle_mask = false;
    std::string backend;
    std::vector<std::string> screenshot_button;
    int  screenshot_delay = 0;
    bool show_window = false;
    bool auto_capture_enabled = false;
    bool verbose = false;

};

CaptureThreadConfig SnapshotCaptureConfig()
{
    std::lock_guard<std::recursive_mutex> cfgLock(configMutex);
    CaptureThreadConfig snapshot;
    snapshot.capture_device = config.capture_device;
    snapshot.capture_source = config.capture_source;
    snapshot.capture_device_api = config.capture_device_api;
    snapshot.capture_stream_url = config.capture_stream_url;
    snapshot.capture_ndi_source = config.capture_ndi_source;
    snapshot.capture_l2_device = config.capture_l2_device;
    snapshot.capture_dxgi_output = config.capture_dxgi_output;
    snapshot.capture_wgc_target = config.capture_wgc_target;
    snapshot.capture_format = config.capture_format;
    snapshot.capture_width  = config.capture_width;
    snapshot.capture_height = config.capture_height;
    snapshot.capture_fps    = config.capture_fps;
    snapshot.capture_gpu_decode = config.capture_gpu_decode;
    snapshot.capture_nv12_direct = config.capture_nv12_direct;
    snapshot.detection_resolution = config.detection_resolution;
    snapshot.adaptive_inference_size = config.adaptive_inference_size;
    snapshot.circle_mask = config.circle_mask;
    snapshot.backend = config.backend;
    snapshot.screenshot_button = config.screenshot_button;
    snapshot.screenshot_delay = config.screenshot_delay;
    snapshot.show_window = config.show_window;
    snapshot.auto_capture_enabled = config.auto_capture_enabled;
    snapshot.verbose = config.verbose;

    return snapshot;
}

class TimerResolutionGuard
{
public:
    void Enable()
    {
        if (!enabled_)
        {
            timeBeginPeriod(1);
            enabled_ = true;
        }
    }

    void Disable()
    {
        if (enabled_)
        {
            timeEndPeriod(1);
            enabled_ = false;
        }
    }

    ~TimerResolutionGuard()
    {
        Disable();
    }

private:
    bool enabled_{ false };
};

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

class PreciseSleeper
{
public:
    PreciseSleeper()
    {
        timer_ = CreateWaitableTimerExW(
            nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION | CREATE_WAITABLE_TIMER_MANUAL_RESET,
            TIMER_ALL_ACCESS);
        if (!timer_)
        {
            timer_ = CreateWaitableTimerExW(
                nullptr, nullptr,
                CREATE_WAITABLE_TIMER_MANUAL_RESET,
                TIMER_ALL_ACCESS);
        }
    }

    ~PreciseSleeper()
    {
        if (timer_) CloseHandle(timer_);
    }

    PreciseSleeper(const PreciseSleeper&) = delete;
    PreciseSleeper& operator=(const PreciseSleeper&) = delete;

    bool sleep_until(std::chrono::steady_clock::time_point tp)
    {
        if (!timer_) return false;
        auto now = std::chrono::steady_clock::now();
        if (now >= tp) return true;
        const long long ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(tp - now).count();
        LARGE_INTEGER due;
        due.QuadPart = -(ns / 100);
        if (due.QuadPart == 0) due.QuadPart = -1;
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE))
            return false;
        WaitForSingleObject(timer_, INFINITE);
        return true;
    }

private:
    HANDLE timer_{ nullptr };
};

class ScreenshotWriter
{
public:
    ScreenshotWriter()
    {
        writerThread_ = std::thread([this]() { Run(); });
    }

    ~ScreenshotWriter()
    {
        Stop();
    }

    void Enqueue(const std::string& filename, cv::Mat frame)
    {
        if (filename.empty() || frame.empty())
            return;

        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= maxPendingFrames_)
            queue_.pop();
        queue_.emplace(filename, std::move(frame));
        cv_.notify_one();
    }

private:
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_one();

        if (writerThread_.joinable())
            writerThread_.join();
    }

    void Run()
    {
        std::error_code ec;
        std::filesystem::create_directories("screenshots", ec);

        while (true)
        {
            std::pair<std::string, cv::Mat> job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
                if (stop_ && queue_.empty())
                    break;

                job = std::move(queue_.front());
                queue_.pop();
            }

            try
            {
                const std::filesystem::path outputPath = std::filesystem::path("screenshots") / job.first;
                cv::imwrite(outputPath.string(), job.second);
            }
            catch (const std::exception& e)
            {
                std::cerr << "[Capture] Screenshot save failed: " << e.what() << std::endl;
            }
            catch (...)
            {
                std::cerr << "[Capture] Screenshot save failed: unknown exception." << std::endl;
            }
        }
    }

private:
    static constexpr size_t maxPendingFrames_ = 8;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<std::pair<std::string, cv::Mat>> queue_;
    std::thread writerThread_;
    bool stop_{ false };
};

// Use pinned staging memory and a dedicated stream so preview downloads
// can sleep while the GPU finishes the frame and the transfer.
class HostFrameReadback
{
public:
    HostFrameReadback()
    {
        if (cudaStreamCreateWithFlags(&stream_, cudaStreamNonBlocking) != cudaSuccess)
            return;
        if (cudaEventCreateWithFlags(&done_, cudaEventDisableTiming | cudaEventBlockingSync)
            != cudaSuccess)
        {
            cudaStreamDestroy(stream_);
            stream_ = nullptr;
        }
    }

    HostFrameReadback(const HostFrameReadback&) = delete;
    HostFrameReadback& operator=(const HostFrameReadback&) = delete;

    ~HostFrameReadback()
    {
        if (stream_) cudaStreamSynchronize(stream_);
        if (host_) cudaFreeHost(host_);
        if (done_) cudaEventDestroy(done_);
        if (stream_) cudaStreamDestroy(stream_);
    }

    void Download(const GpuImage& gpu, cv::Mat& dst)
    {
        if (gpu.empty())
        {
            dst.release();
            return;
        }
        const size_t rowBytes = static_cast<size_t>(gpu.cols()) * gpu.channels();
        const size_t bytes = rowBytes * gpu.rows();
        if (stream_ && bytes > capacity_)
        {
            unsigned char* fresh = nullptr;
            if (cudaHostAlloc(reinterpret_cast<void**>(&fresh), bytes, cudaHostAllocDefault)
                == cudaSuccess)
            {
                if (host_) cudaFreeHost(host_);
                host_ = fresh;
                capacity_ = bytes;
            }
        }
        if (!stream_ || !host_ || bytes > capacity_)
        {
            gpu.download(dst);
            return;
        }

        cudaError_t status = cudaSuccess;
        if (gpu.readyEvent())
            status = cudaStreamWaitEvent(stream_, gpu.readyEvent(), 0);
        if (status == cudaSuccess)
            status = cudaMemcpy2DAsync(host_, rowBytes, gpu.data(), gpu.step(),
                                      rowBytes, gpu.rows(), cudaMemcpyDeviceToHost, stream_);
        if (status == cudaSuccess)
            status = cudaEventRecord(done_, stream_);
        if (status == cudaSuccess)
            status = cudaEventSynchronize(done_);
        if (status != cudaSuccess)
        {
            // Finish any queued access while the source frame is still alive.
            cudaStreamSynchronize(stream_);
            gpu.download(dst);
            return;
        }

        // Published Mats outlive this staging buffer; give each its own storage.
        cv::Mat(gpu.rows(), gpu.cols(), CV_MAKETYPE(CV_8U, gpu.channels()),
                host_, rowBytes).copyTo(dst);
    }

private:
    cudaStream_t stream_ = nullptr;
    cudaEvent_t done_ = nullptr;
    unsigned char* host_ = nullptr;
    size_t capacity_ = 0;
};

// Retain only the latest pending capture so color work never queues old images.
// This worker is independent of preview readback and handles both CPU/GPU input.
class FrameColorWorker
{
public:
    FrameColorWorker() {
        crosshair_runtime::reset_frame_search();
        thread_ = std::thread([this]() { Run(); });
    }
    ~FrameColorWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
            cpu_.release();
            gpu_.release();
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
        crosshair_runtime::reset_frame_search();
    }
    void Submit(const cv::Mat& cpu, const GpuImage& gpu, runtime::FrameContext frame) {
        if (!crosshair_runtime::capture_frequency_active() || !crosshair_runtime::capture_search_due()) return;
        // CPU capture buffers may be reused by their backend after submission.
        cv::Mat ownedCpu = gpu.empty() ? cpu.clone() : cv::Mat{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_) return;
            cpu_ = std::move(ownedCpu);
            gpu_ = gpu;
            frame_ = frame;
            pending_ = true;
        }
        cv_.notify_one();
    }
private:
    void Run() {
        while (true) {
            cv::Mat cpu;
            GpuImage gpu;
            runtime::FrameContext frame;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this]() { return stop_ || pending_; });
                if (stop_) break;
                cpu = std::move(cpu_);
                gpu = std::move(gpu_);
                gpu_.release();
                frame = frame_;
                pending_ = false;
            }
            try {
                crosshair_runtime::process_capture_frame(cpu, gpu, frame);
            } catch (const std::exception& e) {
                std::cerr << "[FrameColorWorker] " << e.what() << std::endl;
            } catch (...) {
                std::cerr << "[FrameColorWorker] unknown exception" << std::endl;
            }
        }
    }
    std::mutex mutex_;
    std::condition_variable cv_;
    cv::Mat cpu_;
    GpuImage gpu_;
    runtime::FrameContext frame_{};
    bool stop_ = false, pending_ = false;
    std::thread thread_;
};

// Preview and laser host readback retain only the latest pending capture.
class HostCopyWorker
{
public:
    HostCopyWorker()
    {
        thread_ = std::thread([this]() { Run(); });
    }

    ~HostCopyWorker()
    {
        Stop();
    }

    void Submit(GpuImage gpu, bool needCrosshair)
    {
        if (gpu.empty()) return;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (stop_) return;
            pending_ = std::move(gpu);
            pendingCrosshair_ = needCrosshair;
            hasPending_ = true;
        }
        cv_.notify_one();
    }

private:
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            stop_ = true;
        }
        cv_.notify_one();
        if (thread_.joinable())
            thread_.join();
    }

    void Run()
    {
        HostFrameReadback readback;
        while (true)
        {
            GpuImage gpu;
            bool needCrosshair = false;
            {
                std::unique_lock<std::mutex> lk(mutex_);
                cv_.wait(lk, [this]() { return stop_ || hasPending_; });
                if (stop_ && !hasPending_) break;
                gpu = std::move(pending_);
                pending_.release();
                needCrosshair = pendingCrosshair_;
                hasPending_ = false;
            }
            if (gpu.empty()) continue;

            try
            {
                cv::Mat host;
                runtime::timing::Scope previewTime(runtime::timing::Step::PreviewCopy,gpu.captureNs());
                readback.Download(gpu, host);
                previewTime.finish();
                const auto capture_ns = gpu.captureNs();
                gpu.release();

                if (host.empty()) continue;

                {
                    std::lock_guard<std::mutex> lk(frameMutex);
                    latestFrame = host;
                    latestFrameVersion.fetch_add(1, std::memory_order_release);
                    if (frameQueue.size() >= 1)
                        frameQueue.pop_front();
                    frameQueue.push_back(latestFrame);
                }
                frameCV.notify_all();

                if (needCrosshair)
                    crosshair_runtime::process_frame(host, capture_ns);
            }
            catch (const std::exception& e)
            {
                std::cerr << "[HostCopyWorker] " << e.what() << std::endl;
            }
            catch (...)
            {
                std::cerr << "[HostCopyWorker] unknown exception" << std::endl;
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    GpuImage pending_;
    bool pendingCrosshair_{ false };
    bool hasPending_{ false };
    bool stop_{ false };
    std::thread thread_;
};


}

std::vector<cv::Mat> getBatchFromQueue(int batch_size)
{
    std::vector<cv::Mat> batch;
    std::lock_guard<std::mutex> lk(frameMutex);
    const size_t target_size = (batch_size > 0) ? static_cast<size_t>(batch_size) : 0;
    const size_t n = std::min(frameQueue.size(), target_size);

    for (size_t i = 0; i < n; ++i)
        batch.push_back(frameQueue[frameQueue.size() - n + i]);

    while (batch.size() < target_size && !batch.empty())
        batch.push_back(batch.back().clone());
    return batch;
}

void captureThread(int CAPTURE_WIDTH, int CAPTURE_HEIGHT)
{
    try
    {
        sched_boost::LiveThreadBoost threadBoost;
        detection_resolution_changed.exchange(false);
        capture_method_changed.exchange(false);
        CaptureThreadConfig currentCfg = SnapshotCaptureConfig();
        std::shared_ptr<const Config> worldConfig;
        std::string worldContext;
        if (currentCfg.verbose)
            std::cout << "[Capture] OpenCV version: " << CV_VERSION << std::endl;

        int captureWidth = std::max(1, CAPTURE_WIDTH);
        int captureHeight = std::max(1, CAPTURE_HEIGHT);
        if (currentCfg.detection_resolution > 0)
        {
            captureWidth = currentCfg.detection_resolution;
            captureHeight = currentCfg.detection_resolution;
        }

        auto createCapturer = [&](const CaptureThreadConfig& cfg, int width, int height) -> std::unique_ptr<IScreenCapture>
        {
            (void)width; (void)height;
            try
            {
                const bool crop_enabled = true;
                const int  out_side = std::max(1, cfg.detection_resolution);

                if (cfg.capture_source == "ndi")
                    return ndi_capture::Create(cfg.capture_ndi_source, out_side);
                if (cfg.capture_source == "l2")
                    return l2_capture::Create(cfg.capture_l2_device, out_side,
                                              runtime::detectionSize(out_side, cfg.adaptive_inference_size).height,
                                              cfg.capture_gpu_decode);

                if (cfg.capture_source == "dxgi")
                    return dxgi_capture::Create(cfg.capture_dxgi_output, out_side);
                if (cfg.capture_source == "win32")
                    return win32_capture::Create(cfg.capture_dxgi_output, out_side);
                if (cfg.capture_source == "wgc")
                    return wgc_capture::Create(cfg.capture_wgc_target, out_side);

                if (stream_capture::IsNetworkSource(cfg.capture_source))
                    return stream_capture::Create(cfg.capture_source,
                                                  cfg.capture_stream_url, out_side);

                if (cfg.capture_device_api == "hws")
                    return hws_capture::Create(cfg.capture_device, cfg.capture_format,
                                               cfg.capture_width, cfg.capture_height,
                                               cfg.capture_fps, out_side);

                if (magewell::IsDeviceKey(cfg.capture_device))
                {
                    auto sdk_capture = magewell::Create(cfg.capture_device, out_side,
                                                        cfg.capture_fps);
                    if (!sdk_capture)
                        std::cerr << "[Capture] Selected Magewell SDK channel is unavailable. "
                                     "Check the card, driver, and Magewell runtime." << std::endl;
                    return sdk_capture;
                }

                if (cfg.capture_device_api == "dshow") {
                    const auto devices = dshow::EnumerateDevices();
                    const auto* selected = dshow::FindByName(devices, cfg.capture_device);
                    if (!selected) {
                        std::cerr << "[Capture] Selected DirectShow device \"" << cfg.capture_device
                                  << "\" is not present. No substitution is performed."
                                  << std::endl;
                        return nullptr;
                    }
                    std::string format = cfg.capture_format;
                    int width = cfg.capture_width;
                    int height = cfg.capture_height;
                    int fps = cfg.capture_fps;
                    MFDeviceInfo capability;
                    capability.name = selected->name;
                    capability.friendly_name = selected->name;
                    capability.caps = selected->caps;
                    if (!mfcap::Validate(capability, format, width, height, fps)) {
                        std::string reason;
                        if (!mfcap::PickBest(capability, width, height, fps,
                                             format, width, height, fps, &reason)) {
                            std::cerr << "[Capture] DirectShow has no usable mode for "
                                      << cfg.capture_device << std::endl;
                            return nullptr;
                        }
                    }
                    return dshow::Create(selected->index, width, height, fps, format, out_side);
                }

                const auto devices = MFCapture::EnumerateDevices();
                int device_index = -1;
                for (const auto& d : devices)
                    if (d.friendly_name == cfg.capture_device) { device_index = d.index; break; }

                if (device_index < 0)
                {
                    std::cerr << "[Capture] Selected capture card \"" << cfg.capture_device
                              << "\" is NOT present (" << devices.size()
                              << " device(s) found). No substitution is performed; "
                                 "open the capture settings and pick a connected card."
                              << std::endl;
                    return nullptr;
                }

                auto probed = MFCapture::EnumerateDevicesWithCaps(device_index);
                const MFDeviceInfo* selected = capture_card::FindByName(probed, cfg.capture_device);
                if (!selected || selected->caps.empty()) {
                    std::cerr << "[Capture] Media Foundation could not negotiate a usable mode for "
                              << cfg.capture_device << ". Check the selected API or device mode."
                              << std::endl;
                    return nullptr;
                }

                if (cfg.verbose)
                    std::cout << "[Capture] Capture card: " << cfg.capture_device
                              << " | " << cfg.capture_format
                              << " " << cfg.capture_width << "x" << cfg.capture_height
                              << "@" << cfg.capture_fps << "fps"
                              << " | crop " << out_side << "x"
                              << runtime::detectionSize(out_side, cfg.adaptive_inference_size).height
                              << " | " << (cfg.capture_gpu_decode ? "GPU" : "CPU") << std::endl;

                return std::make_unique<MFCapture>(
                    cfg.capture_width,
                    cfg.capture_height,
                    out_side,
                    crop_enabled,
                    cfg.capture_fps,
                    cfg.capture_format,
                    device_index,
                    cfg.capture_gpu_decode,
                    runtime::detectionSize(out_side, cfg.adaptive_inference_size).height);
            }
            catch (const std::exception& e)
            {
                std::cerr << "[Capture] Failed to initialize capture card: " << e.what() << std::endl;
                return nullptr;
            }
        };

        std::unique_ptr<IScreenCapture> capturer = createCapturer(currentCfg, captureWidth, captureHeight);
        if (capturer)
            capturer->SetTargetFps(currentCfg.capture_fps);
        auto lastCapturerCreateAttempt = std::chrono::steady_clock::now();

        auto clearCaptureFrames = [&]()
        {
            {
                std::lock_guard<std::mutex> lock(frameMutex);
                latestFrame.release();
                latestFrameVersion.fetch_add(1, std::memory_order_release);
                frameQueue.clear();
            }
            frameCV.notify_all();
        };

        auto clearDetections = [&]()
        {
            std::lock_guard<std::mutex> lock(detectionBuffer.mutex);
            detectionBuffer.boxes.clear();
            detectionBuffer.precise_boxes.clear();
            detectionBuffer.classes.clear();
            detectionBuffer.confidences.clear();
            detectionBuffer.bumpVersionLocked();
            detectionBuffer.cv.notify_all();
        };

        auto markCaptureUnavailable = [&]()
        {
            clearCaptureFrames();
            clearDetections();
            captureFps.store(0);
            captureSourceFps.store(0);
            runtime::latency::noteDeviceFrameAgeUs(-1);
            frameCV.notify_one();
        };

        bool captureUnavailable = false;
        auto setCaptureUnavailable = [&]()
        {
            if (captureUnavailable)
                return;
            captureUnavailable = true;
            markCaptureUnavailable();
        };
        auto setCaptureAvailable = [&]()
        {
            captureUnavailable = false;
        };

        setCaptureUnavailable();

        TimerResolutionGuard timerResolution;
        PreciseSleeper preciseSleeper;
        std::optional<std::chrono::steady_clock::duration> frameDuration;
        bool eventSourceAboveLimit = false;
        auto updateFrameDuration = [&](int captureFpsSetting)
        {
            eventSourceAboveLimit = false;
            if (captureFpsSetting > 0)
            {
                timerResolution.Enable();
                const auto frameMs = std::chrono::duration<double, std::milli>(1000.0 / captureFpsSetting);
                frameDuration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(frameMs);
            }
            else
            {
                timerResolution.Disable();
                frameDuration.reset();
            }
        };
        updateFrameDuration(currentCfg.capture_fps);

        captureFpsStartTime = std::chrono::high_resolution_clock::now();
        captureSourceFpsStartTime = captureFpsStartTime;

        auto frameStartTime = std::chrono::steady_clock::now();
        auto applyFrameLimiter = [&]()
        {
            if (frameDuration.has_value())
            {
                const auto target = frameStartTime + frameDuration.value();
                const auto now = std::chrono::steady_clock::now();
                if (now < target)
                {
                    constexpr auto kSpinMargin = std::chrono::microseconds(200);
                    if (target - now > kSpinMargin)
                    {
                        if (!preciseSleeper.sleep_until(target - kSpinMargin))
                        {
                            std::this_thread::sleep_until(target - kSpinMargin);
                        }
                    }
                    while (std::chrono::steady_clock::now() < target)
                    {
                    }
                }
                frameStartTime = target;
                const auto post = std::chrono::steady_clock::now();
                if (post - frameStartTime > frameDuration.value() * 4)
                    frameStartTime = post;
            }
            else
            {
                frameStartTime = std::chrono::steady_clock::now();
            }
        };

        ScreenshotWriter screenshotWriter;
        auto lastSaveTime = std::chrono::steady_clock::now();
        auto lastSuccessfulFrameTime = std::chrono::steady_clock::now();
        capture::FrameRecovery frameRecovery(lastSuccessfulFrameTime);
        bool rawNv12SessionFallback = false;
        constexpr auto staleFrameTimeout = std::chrono::milliseconds(500);

        auto lastPreviewSubmitTime = std::chrono::steady_clock::now();
        bool needFirstPreviewSubmit = true;
        constexpr auto kPreviewSubmitInterval = std::chrono::microseconds(11000);

        struct CaptureCudaGuard
        {
            cudaStream_t stream{ nullptr };
            GpuReadyEventPool<8> maskEvents;
            CaptureCudaGuard()
            {
                cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking);
            }
            ~CaptureCudaGuard()
            {
                if (stream) cudaStreamDestroy(stream);
            }
        };
        CaptureCudaGuard captureCuda;

        HostCopyWorker hostCopyWorker;
        FrameColorWorker frameColorWorker;

        while (!shouldExit && !session_stop_requested.load())
        {
            try
            {
                const auto scheduling = runtime_config::read();
                threadBoost.update(scheduling->use_mmcss,
                                   scheduling->mmcss_task_name.c_str());
                const bool resolutionChanged = detection_resolution_changed.exchange(false);
                const bool captureChanged = capture_method_changed.exchange(false);
                const bool fpsChanged = capture_fps_changed.exchange(false);
                const bool previousAdaptiveSize = currentCfg.adaptive_inference_size;
                currentCfg = SnapshotCaptureConfig();

            if (fpsChanged)
            {
                updateFrameDuration(currentCfg.capture_fps);
                if (capturer) capturer->SetTargetFps(currentCfg.capture_fps);
            }

            const bool needsReinit = resolutionChanged || captureChanged
                || previousAdaptiveSize != currentCfg.adaptive_inference_size;

            if (needsReinit)
            {
                if (captureChanged) runtime::optics::resetSource();
                eventSourceAboveLimit = false;
                rawNv12SessionFallback = false;
                setCaptureUnavailable();

                if (currentCfg.detection_resolution > 0)
                {
                    captureWidth = currentCfg.detection_resolution;
                    captureHeight = currentCfg.detection_resolution;
                }

                capturer.reset();
                capturer = createCapturer(currentCfg, captureWidth, captureHeight);
                if (capturer)
                    capturer->SetTargetFps(currentCfg.capture_fps);
                lastCapturerCreateAttempt = std::chrono::steady_clock::now();
                frameRecovery.reset(lastCapturerCreateAttempt);
                lastSuccessfulFrameTime = lastCapturerCreateAttempt;
                if (currentCfg.verbose)
                    std::cout << "[Capture] Reinitialized capture backend." << std::endl;
            }

            if (capturer && capturer->HasStopped())
            {
                capturer.reset();
                setCaptureUnavailable();
            }
            if (!capturer)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastCapturerCreateAttempt >= std::chrono::seconds(1))
                {
                    capturer = createCapturer(currentCfg, captureWidth, captureHeight);
                    if (capturer)
                        capturer->SetTargetFps(currentCfg.capture_fps);
                    lastCapturerCreateAttempt = now;

                    if (capturer)
                    {
                        lastSuccessfulFrameTime = now;
                        frameRecovery.reset(std::chrono::steady_clock::now());
                        if (currentCfg.verbose)
                            std::cout << "[Capture] Capture backend recovered." << std::endl;
                    }
                }

                setCaptureUnavailable();
                if (!frameDuration.has_value())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                applyFrameLimiter();
                continue;
            }

            const bool screenshotEnabled =
                !currentCfg.screenshot_button.empty() && currentCfg.screenshot_button[0] != "None";
            const auto screenshotNow = std::chrono::steady_clock::now();
            const auto screenshotElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                screenshotNow - lastSaveTime
            ).count();
            const bool screenshotRequested =
                screenshotEnabled &&
                isAnyKeyPressed(currentCfg.screenshot_button) &&
                screenshotElapsedMs >= currentCfg.screenshot_delay;

            cv::Mat screenshotCpu;
            cv::Mat detectionFrame;

            const auto directSettings = runtime_config::read();
            const bool cpuDemand = cpuFrameDemand.load(std::memory_order_acquire) > 0;
            bool directColor = !crosshair_runtime::same_frame_crosshair_active();
            if (!directColor && directSettings) {
                const auto& colorProfile = crosshairProfileFor(*directSettings, runtime::g_active_hotkey_index.load());
                directColor = colorProfile.crosshair_force_new_result && !colorProfile.crosshair_frequency_enabled;
            }
            const bool worldMode1 = directSettings && directSettings->world.enabled && directSettings->world.mode == 1;
            // Whole-image consumers retain their existing BGR delivery path.
            const bool directNv12 = currentCfg.capture_nv12_direct && !rawNv12SessionFallback && currentCfg.capture_gpu_decode &&
                g_detector && g_detector->backend()==DetectorBackend::TensorRT && directColor &&
                !currentCfg.circle_mask && !currentCfg.show_window && !currentCfg.auto_capture_enabled &&
                !screenshotRequested && !crosshair_runtime::cpu_path_active() && !cpuDemand &&
                !macros::visionRequested() && !worldMode1;
            capturer->EnableRawNv12(directNv12);
            capturer->SetOpticLumaArea(runtime::optics::zoomLumaArea());
            capture::RawNv12Frame screenshotNv12;
            GpuImage screenshotGpu;
            if (capturer->RawNv12Enabled()) screenshotNv12=capturer->GetNextFrameNv12();
            else screenshotGpu=capturer->GetNextFrameGpu();
            if (auto luma = capturer->TakeOpticLuma(); !luma.gray.empty())
                runtime::optics::publishZoomLuma(std::move(luma));
            if (currentCfg.adaptive_inference_size && !screenshotNv12.empty())
                screenshotNv12=screenshotNv12.centerHeight(runtime::detectionSize(screenshotNv12.viewWidth,true).height);
            screenshotGpu.setCaptureNs(capturer->GetLastFrameCaptureNs());
            // All capture backends deliver a centered square. A shared ROI keeps
            // network/card/desktop capture, color search and previews identical.
            if (currentCfg.adaptive_inference_size && !screenshotGpu.empty()) {
                const int h = std::min(screenshotGpu.rows(),runtime::detectionSize(screenshotGpu.cols(),true).height);
                screenshotGpu = screenshotGpu.subRect(0, (screenshotGpu.rows()-h)/2,
                                                       screenshotGpu.cols(), h);
            }
            bool freshCpuFrameThisIter = false;
            bool gpuMaskApplied = false;

            if (!screenshotGpu.empty() || !screenshotNv12.empty())
                runtime::latency::noteCaptureForStats(runtime::latency::markCapture(capturer->GetLastFrameCaptureNs()));

            if (currentCfg.circle_mask && !screenshotGpu.empty())
            {
                cudaEvent_t srcEvent = screenshotGpu.readyEvent();
                if (srcEvent)
                    cudaStreamWaitEvent(captureCuda.stream, srcEvent, 0);
                launch_circle_mask_bgr_u8(
                    screenshotGpu.data(), screenshotGpu.step(),
                    screenshotGpu.cols(), screenshotGpu.rows(),
                    captureCuda.stream);
                auto maskEvent = captureCuda.maskEvents.record(captureCuda.stream);
                if (!maskEvent && cudaStreamSynchronize(captureCuda.stream) != cudaSuccess)
                    throw std::runtime_error("CUDA mask completion failed");
                screenshotGpu.setReadyEvent(std::move(maskEvent));
                gpuMaskApplied = true;
            }

            const bool detectorNeedsCpu = !g_detector
                || g_detector->backend() != DetectorBackend::TensorRT;
            const bool needCpuStrict = screenshotRequested
                || detectorNeedsCpu;
            const bool cpuColourActive = crosshair_runtime::cpu_path_active();
            const bool needCpuAsync = currentCfg.show_window
                || cpuColourActive || cpuDemand;

            if (!screenshotGpu.empty())
            {
                if (needCpuStrict)
                {
                    screenshotGpu.download(screenshotCpu);
                    freshCpuFrameThisIter = true;
                }
                if (needCpuAsync)
                {
                    const auto now = std::chrono::steady_clock::now();
                    auto interval = kPreviewSubmitInterval;
                    if (cpuColourActive || cpuDemand)
                        interval = std::chrono::microseconds(8000);
                    if (needFirstPreviewSubmit
                        || now - lastPreviewSubmitTime >= interval)
                    {
                        hostCopyWorker.Submit(screenshotGpu, cpuColourActive);
                        lastPreviewSubmitTime = now;
                        needFirstPreviewSubmit = false;
                    }
                }
            }
            else if (screenshotNv12.empty())
            {
                screenshotCpu = capturer->GetNextFrameCpu();
                if (currentCfg.adaptive_inference_size && !screenshotCpu.empty()) {
                    const int h = std::min(screenshotCpu.rows,runtime::detectionSize(screenshotCpu.cols,true).height);
                    screenshotCpu = screenshotCpu(cv::Rect(0, (screenshotCpu.rows-h)/2,
                                                         screenshotCpu.cols, h));
                }
                freshCpuFrameThisIter = !screenshotCpu.empty();
                if (freshCpuFrameThisIter)
                    runtime::latency::noteCaptureForStats(runtime::latency::markCapture(capturer->GetLastFrameCaptureNs()));
            }

            if (screenshotNv12.empty() && screenshotGpu.empty() && screenshotCpu.empty())
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastSuccessfulFrameTime >= staleFrameTimeout)
                    setCaptureUnavailable();

                // A stalled UVC reader/graph can remain "running" forever.
                // Release it before retrying, rather than requiring a process
                // restart. Desktop/network sources have different idle rules.
                if (currentCfg.capture_source == "device" &&
                    frameRecovery.shouldReopen(now, currentCfg.capture_fps)) {
                    // Do not endlessly reopen a driver in the same new path
                    // if that path never delivers. An explicit reinit retries
                    // the user's requested optimization; its setting is kept.
                    if (capturer->RawNv12Enabled()) rawNv12SessionFallback = true;
                    std::cerr << "[Capture] " << currentCfg.capture_device_api
                              << (frameRecovery.hasDelivered() ? " frame delivery stalled" : " first frame timed out")
                              << "; reopening device \"" << currentCfg.capture_device << "\" "
                              << currentCfg.capture_format << " " << currentCfg.capture_width << "x"
                              << currentCfg.capture_height << "@" << currentCfg.capture_fps
                              << " source_fps_est=" << capturer->GetSourceFpsEstimate()
                              << (rawNv12SessionFallback ? " using compatibility BGR delivery" : "") << std::endl;
                    capturer.reset();
                    lastCapturerCreateAttempt = std::chrono::steady_clock::now();
                    eventSourceAboveLimit = false;
                    setCaptureUnavailable();
                    continue;
                }

                if (capturer->SupportsEventWait()) capturer->WaitFrame(4);
                else std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            if (currentCfg.circle_mask && !gpuMaskApplied && !screenshotCpu.empty())
                screenshotCpu = apply_circle_mask(screenshotCpu);

            if (screenshotGpu.empty() && cpuColourActive
                && !screenshotCpu.empty())
                crosshair_runtime::process_frame(screenshotCpu, capturer->GetLastFrameCaptureNs());

            runtime::timing::interval(runtime::timing::Step::CaptureDelivery,capturer->GetLastFrameCaptureNs(),
                runtime::timing::nowNs(),capturer->GetLastFrameCaptureNs(),runtime::latency::loadCaptureSeq());
            detectionFrame = screenshotCpu;
            const auto frameSettings = runtime_config::read();
            const int captureHotkey = runtime::g_active_hotkey_index.load();
            bool aimActive = false;
            if (currentCfg.auto_capture_enabled && captureHotkey >= 0 &&
                size_t(captureHotkey) < frameSettings->hotkeys.size()) {
                const auto& hotkey = frameSettings->hotkeys[captureHotkey];
                const auto unbound = [](const std::string& key) {
                    return key.empty() || key == "None" || key.find(u8"始终活跃") != std::string::npos;
                };
                if (hotkey.enabled && !hotkey.keys.empty()) {
                    aimActive = std::none_of(hotkey.keys.begin(), hotkey.keys.end(), unbound);
                    if (!aimActive)
                        aimActive = std::any_of(hotkey.keys.begin(), hotkey.keys.end(), [&](const auto& key) {
                            return !unbound(key) && isAnyKeyPressed({key});
                        });
                }
            }
            if (currentCfg.auto_capture_enabled && !screenshotGpu.empty())
                AutoCapture::submit_frame(screenshotGpu,
                    {runtime::latency::loadCaptureSeq(), capturer->GetLastFrameCaptureNs(),
                     screenshotGpu.cols(), screenshotGpu.rows(), aimActive});
            if (currentCfg.auto_capture_enabled && screenshotGpu.empty() && !screenshotCpu.empty())
                AutoCapture::submit_frame(screenshotCpu,
                    {runtime::latency::loadCaptureSeq(), capturer->GetLastFrameCaptureNs(),
                     screenshotCpu.cols, screenshotCpu.rows, aimActive});

            if (g_detector && !screenshotNv12.empty())
            {
                const runtime::FrameContext context{runtime::latency::loadCaptureSeq(),screenshotNv12.captureNs,
                    screenshotNv12.viewWidth,screenshotNv12.viewHeight,aimActive};
                g_detector->processFrameNv12(std::move(screenshotNv12),context);
            }
            else if (g_detector)
            {
                const runtime::FrameContext colorContext{
                    runtime::latency::loadCaptureSeq(), capturer->GetLastFrameCaptureNs(),
                    !screenshotGpu.empty() ? screenshotGpu.cols() : screenshotCpu.cols,
                    !screenshotGpu.empty() ? screenshotGpu.rows() : screenshotCpu.rows, aimActive};
                frameColorWorker.Submit(screenshotCpu, screenshotGpu, colorContext);
                const auto worldSnapshot = frameSettings;
                if (worldConfig != worldSnapshot) {
                    worldConfig = worldSnapshot;
                    worldContext = runtime::worldContextKey(*worldConfig);
                    depth::configure(worldConfig->world, worldContext);
                }
                const bool usedCpuDetectionOverride = false;
                const bool detectorAcceptsGpu =
                    g_detector->backend() == DetectorBackend::TensorRT;
                if (!screenshotGpu.empty() && !usedCpuDetectionOverride && detectorAcceptsGpu)
                {
                    const runtime::FrameContext context{runtime::latency::loadCaptureSeq(), capturer->GetLastFrameCaptureNs(),
                                                        screenshotGpu.cols(), screenshotGpu.rows(), aimActive};
                    g_detector->processFrameGpu(std::move(screenshotGpu), context);
                }
                else
                {
                    if (detectionFrame.empty() && !screenshotGpu.empty())
                    {
                        screenshotGpu.download(detectionFrame);
                    }
                    if (!detectionFrame.empty())
                        g_detector->processFrame(detectionFrame, {runtime::latency::loadCaptureSeq(), capturer->GetLastFrameCaptureNs(),
                                                                detectionFrame.cols, detectionFrame.rows, aimActive});
                }
            }

            lastSuccessfulFrameTime = std::chrono::steady_clock::now();
            frameRecovery.received(lastSuccessfulFrameTime);
            setCaptureAvailable();

            if (freshCpuFrameThisIter && !screenshotCpu.empty())
            {
                {
                    std::lock_guard<std::mutex> lock(frameMutex);
                    latestFrame = screenshotCpu;
                    latestFrameVersion.fetch_add(1, std::memory_order_release);
                    if (frameQueue.size() >= 1)
                        frameQueue.pop_front();
                    frameQueue.push_back(latestFrame);
                }
                frameCV.notify_all();
            }

            if (screenshotRequested && !screenshotCpu.empty())
            {
                cv::Mat saveMat = screenshotCpu.clone();
                if (!saveMat.empty())
                {
                    auto epoch_time = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()
                    ).count();
                    std::string filename = std::to_string(epoch_time) + ".jpg";
                    screenshotWriter.Enqueue(filename, std::move(saveMat));
                    lastSaveTime = screenshotNow;
                }
            }

            captureFrameCount++;
            captureSourceFrameCount++;
            auto currentTime = std::chrono::high_resolution_clock::now();
            std::chrono::duration<double> elapsedTime = currentTime - captureFpsStartTime;
            if (elapsedTime.count() >= 1.0)
            {
                captureFps = static_cast<int>(captureFrameCount / elapsedTime.count());
                captureFrameCount = 0;
                captureFpsStartTime = currentTime;
            }

            std::chrono::duration<double> sourceElapsed = currentTime - captureSourceFpsStartTime;
            if (sourceElapsed.count() >= 1.0)
            {
                const int producerFps = capturer ? capturer->GetSourceFpsEstimate() : 0;
                captureSourceFps = producerFps > 0
                    ? producerFps
                    : static_cast<int>(captureSourceFrameCount / sourceElapsed.count());
                captureSourceFrameCount = 0;
                captureSourceFpsStartTime = currentTime;

                if (capturer)
                {
                    runtime::latency::noteDeviceFrameAgeUs(capturer->GetDeviceFrameAgeUs());
                    captureSenderSpanFps.store(capturer->GetSenderSpanFps());
                    captureWireLostFps.store(capturer->GetWireLostFps());
                    capturePartialLostFps.store(capturer->GetPartialLostFps());
                    capturePcapKernelDroppedFps.store(capturer->GetPcapKernelDroppedFps());
                    capturePcapIfDroppedFps.store(capturer->GetPcapIfDroppedFps());
                }
                else
                {
                    runtime::latency::noteDeviceFrameAgeUs(-1);
                    captureSenderSpanFps.store(0);
                    captureWireLostFps.store(0);
                    capturePartialLostFps.store(0);
                    capturePcapKernelDroppedFps.store(0);
                    capturePcapIfDroppedFps.store(0);
                }
            }

                // A backend that already paces delivery must not be paced a
                // second time here. In particular, DirectShow waits for its
                // frame callback inside GetNextFrameGpu(); an independent
                // 240 Hz sleep makes its callback-to-consume age drift across
                // an entire frame period before snapping back.
                bool shouldLimit = !capturer->SupportsEventWait()
                    && !capturer->HandlesTargetFps();
                if (capturer->SupportsEventWait()
                    && !capturer->HandlesTargetFps()
                    && frameDuration.has_value()
                    && currentCfg.capture_fps > 0)
                {
                    int sourceEstimate = capturer->GetSourceFpsEstimate();
                    if (sourceEstimate <= 0)
                        sourceEstimate = captureSourceFps.load();
                    const int tolerance = std::max(2, currentCfg.capture_fps / 100);
                    if (sourceEstimate > currentCfg.capture_fps + tolerance)
                        eventSourceAboveLimit = true;
                    shouldLimit = eventSourceAboveLimit;
                }

                if (shouldLimit)
                    applyFrameLimiter();
                else
                    frameStartTime = std::chrono::steady_clock::now();
            }
            catch (const std::exception& e)
            {
                std::cerr << "[Capture] Loop exception: " << e.what() << std::endl;
                capturer.reset();
                setCaptureUnavailable();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            catch (...)
            {
                std::cerr << "[Capture] Loop exception: unknown." << std::endl;
                capturer.reset();
                setCaptureUnavailable();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "[Capture] Unhandled exception: " << e.what() << std::endl;
        throw;
    }
}
