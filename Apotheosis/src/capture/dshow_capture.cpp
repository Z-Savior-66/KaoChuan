#include "dshow_capture.h"
#include "dshow_helpers.h"
#include "runtime/pipeline_timings.h"
#include "runtime/kx_diagnostics.h"

#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#define NOMINMAX
#include <Windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <wrl/client.h>

#include "../mem/gpu_ready_event.h"
#include "gpu_color_ops.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace dshow
{
namespace
{
std::string WideToUtf8(const wchar_t* value)
{
    if (!value || !*value) return {};
    const int count = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (count <= 1) return {};
    std::string result(static_cast<size_t>(count), '\0');
    if (!WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), count, nullptr, nullptr))
        return {};
    result.pop_back();
    return result;
}

void FreeMediaType(AM_MEDIA_TYPE* type)
{
    if (!type) return;
    if (type->cbFormat) CoTaskMemFree(type->pbFormat);
    if (type->pUnk) type->pUnk->Release();
    CoTaskMemFree(type);
}

const char* FormatName(const GUID& subtype)
{
    if (subtype == MEDIASUBTYPE_YUY2) return "YUY2";
    if (subtype == MEDIASUBTYPE_MJPG) return "MJPG";
    if (subtype == MEDIASUBTYPE_NV12) return "NV12";
    if (subtype == MEDIASUBTYPE_RGB24) return "RGB24";
    if (subtype == MEDIASUBTYPE_RGB32) return "RGB32";
    return nullptr;
}

dshow::detail::RawFormat ParseRawFormat(const std::string& format)
{
    using dshow::detail::RawFormat;
    if (format == "NV12") return RawFormat::Nv12;
    if (format == "YUY2") return RawFormat::Yuy2;
    if (format == "RGB24") return RawFormat::Rgb24;
    if (format == "RGB32") return RawFormat::Rgb32;
    if (format == "MJPG") return RawFormat::Mjpg;
    return RawFormat::Unknown;
}

bool ExtractVideoDimensions(const AM_MEDIA_TYPE* type, int& w, int& h,
                            LONG& rawBiHeight, LONGLONG& nominalInterval,
                            DWORD& imageSize, bool& isVideoInfo)
{
    w = h = 0;
    rawBiHeight = 0;
    nominalInterval = 0;
    imageSize = 0;
    isVideoInfo = true;
    if (!type || !type->pbFormat) return false;
    if (type->formattype == FORMAT_VideoInfo
        && type->cbFormat >= sizeof(VIDEOINFOHEADER))
    {
        const auto* header = reinterpret_cast<const VIDEOINFOHEADER*>(type->pbFormat);
        w = std::abs(header->bmiHeader.biWidth);
        rawBiHeight = header->bmiHeader.biHeight;
        h = std::abs(rawBiHeight);
        nominalInterval = header->AvgTimePerFrame;
        imageSize = header->bmiHeader.biSizeImage;
        isVideoInfo = true;
        return true;
    }
    if (type->formattype == FORMAT_VideoInfo2
        && type->cbFormat >= sizeof(VIDEOINFOHEADER2))
    {
        const auto* header = reinterpret_cast<const VIDEOINFOHEADER2*>(type->pbFormat);
        w = std::abs(header->bmiHeader.biWidth);
        rawBiHeight = header->bmiHeader.biHeight;
        h = std::abs(rawBiHeight);
        nominalInterval = header->AvgTimePerFrame;
        imageSize = header->bmiHeader.biSizeImage;
        isVideoInfo = false;
        return true;
    }
    return false;
}

void AddCapabilities(IBaseFilter* filter, Device& device)
{
    ComPtr<IEnumPins> pins;
    if (FAILED(filter->EnumPins(&pins))) return;
    ComPtr<IPin> pin;
    while (pins->Next(1, &pin, nullptr) == S_OK)
    {
        PIN_DIRECTION direction{};
        ComPtr<IAMStreamConfig> config;
        if (SUCCEEDED(pin->QueryDirection(&direction)) && direction == PINDIR_OUTPUT
            && SUCCEEDED(pin.As(&config)))
        {
            int count = 0, size = 0;
            if (SUCCEEDED(config->GetNumberOfCapabilities(&count, &size))
                && size == sizeof(VIDEO_STREAM_CONFIG_CAPS) && count > 0 && count < 4096)
            {
                std::vector<BYTE> buffer(static_cast<size_t>(size));
                for (int i = 0; i < count; ++i)
                {
                    AM_MEDIA_TYPE* type = nullptr;
                    const HRESULT hr = config->GetStreamCaps(i, &type, buffer.data());
                    if (FAILED(hr) || !type) { FreeMediaType(type); continue; }
                    const char* format = FormatName(type->subtype);
                    int w = 0, h = 0;
                    LONG rawBiHeight = 0;
                    LONGLONG nominalInterval = 0;
                    DWORD imageSize = 0;
                    bool isVideoInfo = true;
                    ExtractVideoDimensions(type, w, h, rawBiHeight, nominalInterval, imageSize, isVideoInfo);
                    const auto* limits = reinterpret_cast<const VIDEO_STREAM_CONFIG_CAPS*>(buffer.data());
                    if (format && w > 0 && h > 0 && w <= 8192 && h <= 8192)
                    {
                        auto found = std::find_if(device.caps.begin(), device.caps.end(),
                            [&](const MFCapability& cap) {
                                return cap.format == format && cap.width == w && cap.height == h;
                            });
                        if (found == device.caps.end())
                        {
                            device.caps.push_back({format, w, h, {}, true});
                            found = std::prev(device.caps.end());
                        }
                        for (const LONGLONG interval : {nominalInterval, limits->MinFrameInterval})
                        {
                            const int fps = interval > 0 ? static_cast<int>(std::lround(10000000.0 / interval)) : 0;
                            if (fps <= 0 || fps > 1000) continue;
                            if (std::find(found->fps.begin(), found->fps.end(), fps) == found->fps.end())
                                found->fps.push_back(fps);
                        }
                    }
                    FreeMediaType(type);
                }
            }
        }
        pin.Reset();
    }
    for (auto& cap : device.caps)
        std::sort(cap.fps.begin(), cap.fps.end());
}

std::vector<Device> EnumerateOnStaThread()
{
    std::vector<Device> devices;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return devices;
    ComPtr<ICreateDevEnum> enumerator;
    if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&enumerator))))
    {
        ComPtr<IEnumMoniker> monikers;
        if (enumerator->CreateClassEnumerator(CLSID_VideoInputDeviceCategory,
                                             &monikers, 0) == S_OK && monikers)
        {
            ComPtr<IMoniker> moniker;
            while (monikers->Next(1, &moniker, nullptr) == S_OK)
            {
                Device device;
                device.index = static_cast<int>(devices.size());
                ComPtr<IPropertyBag> bag;
                if (SUCCEEDED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag))))
                {
                    VARIANT name;
                    VariantInit(&name);
                    if (SUCCEEDED(bag->Read(L"FriendlyName", &name, nullptr)) && name.vt == VT_BSTR)
                        device.name = WideToUtf8(name.bstrVal);
                    VariantClear(&name);
                }
                ComPtr<IBaseFilter> filter;
                if (SUCCEEDED(moniker->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&filter))))
                    AddCapabilities(filter.Get(), device);
                devices.push_back(std::move(device));
                moniker.Reset();
            }
        }
    }
    enumerator.Reset();
    CoUninitialize();
    return devices;
}

const GUID* SubtypeFor(const std::string& format)
{
    if (format == "YUY2") return &MEDIASUBTYPE_YUY2;
    if (format == "MJPG") return &MEDIASUBTYPE_MJPG;
    if (format == "NV12") return &MEDIASUBTYPE_NV12;
    if (format == "RGB24") return &MEDIASUBTYPE_RGB24;
    if (format == "RGB32") return &MEDIASUBTYPE_RGB32;
    return nullptr;
}

int64_t NowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct __declspec(uuid("0579154A-2B53-4994-B0D0-E773148EFF85")) ISampleGrabberCB : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample*) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE*, long) = 0;
};

struct __declspec(uuid("6B652FFF-11FE-4FCE-92AD-0266B5D7C78F")) ISampleGrabber : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long*, long*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample**) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB*, long) = 0;
};

const GUID kSampleGrabberClsid =
    {0xC1F400A0, 0x3F08, 0x11D3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
const GUID kNullRendererClsid =
    {0xC1F400A4, 0x3F08, 0x11D3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};

ComPtr<IPin> FindPinByDirection(IBaseFilter* filter, PIN_DIRECTION wanted)
{
    ComPtr<IEnumPins> pins;
    if (!filter || FAILED(filter->EnumPins(&pins)) || !pins)
        return {};
    ComPtr<IPin> pin;
    while (pins->Next(1, &pin, nullptr) == S_OK)
    {
        PIN_DIRECTION dir{};
        if (SUCCEEDED(pin->QueryDirection(&dir)) && dir == wanted)
            return pin;
        pin.Reset();
    }
    return {};
}

void DisconnectFilterPins(IGraphBuilder* graph, IBaseFilter* filter)
{
    if (!graph || !filter) return;
    ComPtr<IEnumPins> pins;
    if (FAILED(filter->EnumPins(&pins)) || !pins) return;
    ComPtr<IPin> pin;
    while (pins->Next(1, &pin, nullptr) == S_OK)
    {
        ComPtr<IPin> peer;
        if (SUCCEEDED(pin->ConnectedTo(&peer)) && peer)
        {
            graph->Disconnect(peer.Get());
            graph->Disconnect(pin.Get());
        }
        pin.Reset();
    }
}

void LogGraphFilters(IGraphBuilder* graph)
{
    if (!graph) return;
    ComPtr<IEnumFilters> filters;
    if (FAILED(graph->EnumFilters(&filters)) || !filters) return;
    std::string chain;
    ComPtr<IBaseFilter> f;
    while (filters->Next(1, &f, nullptr) == S_OK)
    {
        FILTER_INFO info{};
        if (SUCCEEDED(f->QueryFilterInfo(&info)))
        {
            if (info.pGraph) info.pGraph->Release();
            if (!chain.empty()) chain += " | ";
            chain += WideToUtf8(info.achName);
        }
        f.Reset();
    }
    if (!chain.empty())
        std::cout << "[DirectShow] Graph filters: " << chain << std::endl;
}

class FrameCallback final : public ISampleGrabberCB
{
public:
    FrameCallback(const dshow::detail::RawCropLayout& layout, int opticChannels, bool bottomUp,
                  runtime::kx::Layout diagnostic)
        : layout_(layout),
          optic_channels_(opticChannels),
          optic_stride_(bottomUp ? -layout.stride : layout.stride),
          diagnostic_(diagnostic)
    {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override
    {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(ISampleGrabberCB))
        {
            *output = static_cast<ISampleGrabberCB*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE* data, long length) override
    {
        if (!data || length <= 0) return S_OK;
        const int64_t received = NowNs();
        if (runtime::kx::enabled())
            runtime::kx::frame(data, static_cast<size_t>(length), diagnostic_, received, "DirectShow");
        runtime::timing::Scope copyTime(runtime::timing::Step::CaptureCopy, received);
        if (optic_channels_ > 0 && layout_.stride > 0
            && static_cast<size_t>(length) / static_cast<size_t>(layout_.stride) >= static_cast<size_t>(layout_.height))
            optic_luma_.offer(data, layout_.width, layout_.height, optic_stride_, optic_channels_, received);

        if (layout_.format == dshow::detail::RawFormat::Mjpg)
        {
            staging_pixels_.assign(data, data + length);
        }
        else if (!dshow::detail::CopyRawCenterRoi(
                     layout_, data, static_cast<size_t>(length), staging_pixels_))
        {
            return S_OK;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            pixels_.swap(staging_pixels_);
            capture_ns_ = received;
            has_frame_ = true;
            ++source_frame_count_;
            if (!source_fps_start_ns_) source_fps_start_ns_ = received;
            const int64_t elapsed = received - source_fps_start_ns_;
            if (elapsed >= 1000000000LL)
            {
                source_fps_.store(static_cast<int>(std::llround(
                    static_cast<double>(source_frame_count_) * 1000000000.0 / elapsed)),
                    std::memory_order_relaxed);
                source_frame_count_ = 0;
                source_fps_start_ns_ = received;
            }
        }
        cv_.notify_one();
        return S_OK;
    }
    bool WaitFrame(int timeoutMs)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)),
                            [&] { return has_frame_; });
    }
    bool Take(std::vector<BYTE>& pixels, int64_t& captured)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(20), [&] { return has_frame_; });
        if (!has_frame_) return false;
        pixels.swap(pixels_);
        captured = capture_ns_;
        runtime::timing::interval(runtime::timing::Step::CaptureRead, captured, NowNs(), captured);
        has_frame_ = false;
        return true;
    }
    int SourceFpsEstimate() const { return source_fps_.load(std::memory_order_relaxed); }
    int CropSide() const { return layout_.crop; }
    const dshow::detail::RawCropLayout& CropLayout() const { return layout_; }
    void SetOpticLumaArea(capture::OpticLumaArea area) { optic_luma_.setArea(area); }
    capture::OpticLumaFrame TakeOpticLuma() { return optic_luma_.take(); }
    void OfferDecodedOpticLuma(const cv::Mat& decoded, int64_t capturedNs) {
        optic_luma_.offer(decoded, capturedNs);
    }
private:
    std::atomic<ULONG> refs_{1};
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<BYTE> staging_pixels_;
    std::vector<BYTE> pixels_;
    int64_t capture_ns_ = 0;
    bool has_frame_ = false;
    dshow::detail::RawCropLayout layout_;
    int optic_channels_ = 0;
    int optic_stride_ = 0;
    runtime::kx::Layout diagnostic_;
    int source_frame_count_ = 0;
    int64_t source_fps_start_ns_ = 0;
    std::atomic<int> source_fps_{0};
    capture::OpticLumaTap optic_luma_;
};

ComPtr<IBaseFilter> FilterAtIndex(int index)
{
    ComPtr<IBaseFilter> filter;
    ComPtr<ICreateDevEnum> enumerator;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&enumerator)))) return filter;
    ComPtr<IEnumMoniker> monikers;
    if (enumerator->CreateClassEnumerator(CLSID_VideoInputDeviceCategory,
                                         &monikers, 0) != S_OK || !monikers) return filter;
    ComPtr<IMoniker> moniker;
    for (int i = 0; monikers->Next(1, &moniker, nullptr) == S_OK; ++i)
    {
        if (i == index)
        {
            moniker->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&filter));
            break;
        }
        moniker.Reset();
    }
    return filter;
}

bool SelectMode(IAMStreamConfig* config, int width, int height,
                int fps, const std::string& format)
{
    if (!config || width <= 0 || height <= 0 || fps <= 0) return false;
    const GUID* subtype = SubtypeFor(format);
    if (!subtype) return false;
    int count = 0, size = 0;
    if (FAILED(config->GetNumberOfCapabilities(&count, &size))
        || size != sizeof(VIDEO_STREAM_CONFIG_CAPS) || count < 1 || count > 4096)
        return false;

    struct MatchedCap
    {
        AM_MEDIA_TYPE* type = nullptr;
    };
    std::vector<MatchedCap> matched;
    std::vector<dshow::detail::CapabilityCandidate> candidates;
    std::vector<BYTE> buffer(static_cast<size_t>(size));

    for (int i = 0; i < count; ++i)
    {
        AM_MEDIA_TYPE* type = nullptr;
        if (FAILED(config->GetStreamCaps(i, &type, buffer.data())) || !type)
        {
            FreeMediaType(type);
            continue;
        }
        int w = 0, h = 0;
        LONG rawBiHeight = 0;
        LONGLONG nominalInterval = 0;
        DWORD imageSize = 0;
        bool isVideoInfo = true;
        const bool hasDims = ExtractVideoDimensions(
            type, w, h, rawBiHeight, nominalInterval, imageSize, isVideoInfo);
        if (hasDims && type->subtype == *subtype && w == width && h == height)
        {
            const auto* limits = reinterpret_cast<const VIDEO_STREAM_CONFIG_CAPS*>(buffer.data());
            const int localIdx = static_cast<int>(matched.size());
            matched.push_back({type});
            candidates.push_back({
                localIdx,
                limits->MinFrameInterval,
                limits->MaxFrameInterval,
                nominalInterval,
                isVideoInfo
            });
        }
        else
        {
            FreeMediaType(type);
        }
    }

    const auto ordered = dshow::detail::SelectCapabilityCandidates(candidates, fps);
    bool accepted = false;
    for (const auto& choice : ordered)
    {
        AM_MEDIA_TYPE* type = matched[static_cast<size_t>(choice.index)].type;
        if (choice.interval > 0)
        {
            if (type->formattype == FORMAT_VideoInfo && type->pbFormat
                && type->cbFormat >= sizeof(VIDEOINFOHEADER))
            {
                reinterpret_cast<VIDEOINFOHEADER*>(type->pbFormat)->AvgTimePerFrame = choice.interval;
            }
            else if (type->formattype == FORMAT_VideoInfo2 && type->pbFormat
                     && type->cbFormat >= sizeof(VIDEOINFOHEADER2))
            {
                reinterpret_cast<VIDEOINFOHEADER2*>(type->pbFormat)->AvgTimePerFrame = choice.interval;
            }
        }
        if (SUCCEEDED(config->SetFormat(type)))
        {
            accepted = true;
            break;
        }
    }

    for (auto& item : matched)
        FreeMediaType(item.type);
    return accepted;
}

class Capture final : public IScreenCapture
{
public:
    Capture(int index, int width, int height, int fps, const std::string& format, int side)
        : side_(std::max(1, side)), target_fps_(std::max(0, fps)), format_(format)
    {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(initialized)) throw std::runtime_error("DirectShow COM initialization failed");
        com_initialized_ = true;
        try
        {
            Open(index, width, height, fps, format);
            if (format_ != "MJPG") InitializeGpuPipeline();
        }
        catch (...) { Close(); throw; }
    }

    ~Capture() override { Close(); }

    cv::Mat GetNextFrameCpu() override { return {}; }

    bool SupportsEventWait() const override { return true; }
    bool WaitFrame(int timeoutMs) override
    {
        return callback_ ? static_cast<FrameCallback*>(callback_.Get())->WaitFrame(timeoutMs) : false;
    }

    void EnableRawNv12(bool enabled) override {
        raw_nv12_enabled_ = enabled && format_ == "NV12" && callback_ &&
            static_cast<FrameCallback*>(callback_.Get())->CropSide() == side_;
    }
    bool RawNv12Enabled() const override { return raw_nv12_enabled_; }
    void SetOpticLumaArea(capture::OpticLumaArea area) override {
        if (callback_) static_cast<FrameCallback*>(callback_.Get())->SetOpticLumaArea(area);
    }
    capture::OpticLumaFrame TakeOpticLuma() override {
        return callback_ ? static_cast<FrameCallback*>(callback_.Get())->TakeOpticLuma() : capture::OpticLumaFrame{};
    }
    capture::RawNv12Frame GetNextFrameNv12() override {
        if (!raw_nv12_enabled_) return {};
        auto pixels = std::make_shared<std::vector<uint8_t>>();
        int64_t captured = 0;
        auto* callback = static_cast<FrameCallback*>(callback_.Get());
        if (!callback->Take(*pixels, captured)) return {};
        const int64_t nowNs = NowNs();
        if (!pacer_.allow(target_fps_, source_fps_, nowNs)) return {};
        const int side = callback->CropSide();
        capture::RawNv12Frame frame{std::move(pixels), side, side, side, 0, 0, side, side, captured};
        frame.limitedRange = true;
        if (frame.empty()) return {};
        last_capture_ns_ = captured;
        return frame;
    }

    GpuImage GetNextFrameGpu() override
    {
        auto& pixels = frame_pixels_;
        int64_t captured = 0;
        auto* callback = static_cast<FrameCallback*>(callback_.Get());
        if (!callback->Take(pixels, captured))
        {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_wait_log_ >= std::chrono::seconds(3))
            {
                std::cerr << "[DirectShow] Graph is running but no frame callback was received."
                          << std::endl;
                last_wait_log_ = now;
            }
            return {};
        }

        const auto& layout = callback->CropLayout();
        const size_t required = format_ == "MJPG" ? 1u : layout.packedBytes;
        if (stride_ <= 0 || height_ <= 0 || required == 0 || pixels.size() < required)
        {
            if (!bad_frame_logged_)
            {
                std::cerr << "[DirectShow] Sample size " << pixels.size()
                          << " is smaller than " << format_ << " frame "
                          << required << std::endl;
                bad_frame_logged_ = true;
            }
            return {};
        }
        if (!first_frame_logged_)
        {
            std::cout << "[DirectShow] First frame received: " << width_ << "x"
                      << height_ << ", cropped=" << pixels.size() << " bytes"
                      << std::endl;
            first_frame_logged_ = true;
        }

        const int64_t nowNs = NowNs();
        if (!pacer_.allow(target_fps_, source_fps_, nowNs))
            return {};

        runtime::timing::Scope conversionTime(runtime::timing::Step::CaptureConvertSubmit, captured);
        const int crop = layout.crop;
        if (gpu_pipeline_ready_ && crop > 0)
        {
            GpuImage frame = ConvertCropGpu(pixels.data(), crop);
            if (!frame.empty())
            {
                last_capture_ns_ = captured;
                return frame;
            }
            // Preserve capture if CUDA cannot process a frame.
            cudaStreamSynchronize(gpu_stream_);
            gpu_pipeline_ready_ = false;
            std::cerr << "[DirectShow] GPU conversion unavailable for " << format_
                      << "; using CPU conversion." << std::endl;
        }

        cv::Mat output;
        if (format_ == "NV12")
        {
            cv::Mat cropped(crop + crop / 2, crop, CV_8UC1, pixels.data());
            cv::cvtColor(cropped, converted_, cv::COLOR_YUV2BGR_NV12);
            output = converted_;
        }
        else if (format_ == "YUY2")
        {
            cv::Mat cropped(crop, crop, CV_8UC2, pixels.data());
            cv::cvtColor(cropped, output, cv::COLOR_YUV2BGR_YUY2);
        }
        else if (format_ == "MJPG")
        {
            cv::Mat encoded(1, static_cast<int>(pixels.size()), CV_8UC1, pixels.data());
            cv::Mat decoded = cv::imdecode(encoded, cv::IMREAD_COLOR);
            if (decoded.empty()) return {};
            callback->OfferDecodedOpticLuma(decoded, captured);
            const int mjpgCrop = std::min({decoded.cols, decoded.rows, side_});
            const cv::Rect center((decoded.cols - mjpgCrop) / 2,
                                  (decoded.rows - mjpgCrop) / 2, mjpgCrop, mjpgCrop);
            output = decoded(center).clone();
        }
        else if (format_ == "RGB32")
        {
            cv::Mat cropped(crop, crop, CV_8UC4, pixels.data());
            cv::cvtColor(cropped, output, cv::COLOR_BGRA2BGR);
        }
        else
        {
            output = cv::Mat(crop, crop, CV_8UC3, pixels.data());
        }

        if (output.empty()) return {};
        if (output.cols != side_ || output.rows != side_)
            cv::resize(output, output, cv::Size(side_, side_), 0, 0, cv::INTER_LINEAR);
        GpuImage& gpu = gpu_slots_[next_gpu_slot_++ % gpu_slots_.size()];
        gpu.setReadyEvent({});
        if (!gpu.upload(output.data, output.rows, output.cols, 3, output.step))
        {
            if (!upload_error_logged_)
            {
                std::cerr << "[DirectShow] GPU frame upload failed." << std::endl;
                upload_error_logged_ = true;
            }
            return {};
        }
        last_capture_ns_ = captured;
        return gpu;
    }

    int GetSourceFpsEstimate() const override
    {
        const int observed = static_cast<const FrameCallback*>(callback_.Get())->SourceFpsEstimate();
        return observed > 0 ? observed : source_fps_;
    }
    int64_t GetLastFrameCaptureNs() const override { return last_capture_ns_; }
    void SetTargetFps(int fps) override
    {
        const int normalized = std::max(0, fps);
        if (target_fps_ != normalized)
        {
            target_fps_ = normalized;
            pacer_.reset();
        }
    }
    bool HandlesTargetFps() const override { return true; }

private:
    bool raw_nv12_enabled_ = false;
    struct PinnedHostSlot
    {
        unsigned char* data = nullptr;
        cudaEvent_t upload_done = nullptr;
        bool pending = false;
    };

    void InitializeGpuPipeline()
    {
        const auto& layout = static_cast<FrameCallback*>(callback_.Get())->CropLayout();
        const int crop = layout.crop;
        if (crop <= 0) return;

        size_t hostSlotBytes = layout.packedBytes;
        if (format_ == "YUY2")
            hostSlotBytes = static_cast<size_t>(crop) * crop * 3;
        if (hostSlotBytes == 0) return;

        if (cudaStreamCreateWithFlags(&gpu_stream_, cudaStreamNonBlocking) != cudaSuccess)
            return;

        if (format_ == "NV12")
        {
            if (!gpu_staging_.create(crop + crop / 2, crop, 1))
                return;
        }
        else if (format_ == "RGB32")
        {
            if (!gpu_staging_.create(crop, crop, 4))
                return;
        }

        if (crop != side_ && !gpu_full_.create(crop, crop, 3))
            return;

        for (auto& output : gpu_slots_)
            if (!output.create(side_, side_, 3))
                return;

        for (auto& host : pinned_host_slots_)
        {
            if (cudaHostAlloc(reinterpret_cast<void**>(&host.data), hostSlotBytes,
                              cudaHostAllocDefault) != cudaSuccess
                || cudaEventCreateWithFlags(&host.upload_done, cudaEventDisableTiming)
                    != cudaSuccess)
                return;
        }
        gpu_pipeline_ready_ = true;
        std::cout << "[DirectShow] GPU pipeline ready: " << format_
                  << " crop=" << crop << "x" << crop
                  << " -> out=" << side_ << "x" << side_ << std::endl;
    }

    GpuImage ConvertCropGpu(const unsigned char* pixels, int crop)
    {
        auto& host = pinned_host_slots_[next_pinned_slot_++ % pinned_host_slots_.size()];
        if (host.pending)
        {
            if (cudaEventSynchronize(host.upload_done) != cudaSuccess) return {};
            host.pending = false;
        }

        const bool direct = (crop == side_);
        GpuImage& output = gpu_slots_[next_gpu_slot_++ % gpu_slots_.size()];
        if (!output.create(side_, side_, 3)) return {};
        output.setReadyEvent({});

        GpuImage& bgrTarget = direct ? output : gpu_full_;
        if (!direct && !bgrTarget.create(crop, crop, 3)) return {};

        if (format_ == "NV12")
        {
            const size_t packedBytes = static_cast<size_t>(crop) * (crop + crop / 2);
            std::memcpy(host.data, pixels, packedBytes);
            if (!gpu_staging_.upload(host.data, crop + crop / 2, crop, 1, crop, gpu_stream_))
                return {};
            if (cudaEventRecord(host.upload_done, gpu_stream_) != cudaSuccess)
                return {};
            host.pending = true;
            launch_nv12_to_bgr_bt601_limited_u8(
                gpu_staging_.data(), gpu_staging_.step(),
                gpu_staging_.data() + static_cast<size_t>(crop) * gpu_staging_.step(),
                gpu_staging_.step(), bgrTarget.data(), bgrTarget.step(), crop, crop, gpu_stream_);
        }
        else if (format_ == "RGB32")
        {
            const size_t rowBytes = static_cast<size_t>(crop) * 4;
            std::memcpy(host.data, pixels, rowBytes * crop);
            if (!gpu_staging_.upload(host.data, crop, crop, 4, rowBytes, gpu_stream_))
                return {};
            if (cudaEventRecord(host.upload_done, gpu_stream_) != cudaSuccess)
                return {};
            host.pending = true;
            launch_bgra_to_bgr_u8(
                gpu_staging_.data(), gpu_staging_.step(),
                bgrTarget.data(), bgrTarget.step(), crop, crop, gpu_stream_);
        }
        else if (format_ == "RGB24")
        {
            const size_t rowBytes = static_cast<size_t>(crop) * 3;
            std::memcpy(host.data, pixels, rowBytes * crop);
            if (!bgrTarget.upload(host.data, crop, crop, 3, rowBytes, gpu_stream_))
                return {};
            if (cudaEventRecord(host.upload_done, gpu_stream_) != cudaSuccess)
                return {};
            host.pending = true;
        }
        else if (format_ == "YUY2")
        {
            const size_t rowBytes = static_cast<size_t>(crop) * 3;
            cv::Mat yuy2(crop, crop, CV_8UC2, const_cast<unsigned char*>(pixels));
            cv::Mat bgr(crop, crop, CV_8UC3, host.data, rowBytes);
            cv::cvtColor(yuy2, bgr, cv::COLOR_YUV2BGR_YUY2);
            if (!bgrTarget.upload(host.data, crop, crop, 3, rowBytes, gpu_stream_))
                return {};
            if (cudaEventRecord(host.upload_done, gpu_stream_) != cudaSuccess)
                return {};
            host.pending = true;
        }
        else
        {
            return {};
        }

        if (cudaGetLastError() != cudaSuccess)
            return {};

        if (!direct)
        {
            launch_resize_bgr_u8_bilinear(
                bgrTarget.data(), bgrTarget.step(), crop, crop,
                output.data(), output.step(), side_, side_, gpu_stream_);
            if (cudaGetLastError() != cudaSuccess)
                return {};
        }

        auto ready = ready_events_.record(gpu_stream_);
        if (!ready && cudaStreamSynchronize(gpu_stream_) != cudaSuccess)
            return {};
        output.setReadyEvent(std::move(ready));
        return output;
    }

    void Open(int index, int width, int height, int fps, const std::string& format)
    {
        const auto require = [](HRESULT hr, const char* stage) {
            if (SUCCEEDED(hr)) return;
            char message[128];
            std::snprintf(message, sizeof(message), "%s failed (0x%08lX)",
                          stage, static_cast<unsigned long>(hr));
            throw std::runtime_error(message);
        };
        filter_ = FilterAtIndex(index);
        if (!filter_) throw std::runtime_error("DirectShow device index is no longer present");
        if (FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&graph_)))
            || FAILED(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&builder_)))
            || FAILED(builder_->SetFiltergraph(graph_.Get()))
            || FAILED(graph_->AddFilter(filter_.Get(), L"Capture device")))
            throw std::runtime_error("DirectShow graph creation failed");

        ComPtr<IAMStreamConfig> config;
        require(builder_->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                        filter_.Get(), IID_PPV_ARGS(&config)),
                "FindInterface(IAMStreamConfig)");
        if (!SelectMode(config.Get(), width, height, fps, format))
            throw std::runtime_error("DirectShow refused selected video mode");

        if (FAILED(CoCreateInstance(kSampleGrabberClsid, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&grabber_filter_)))
            || FAILED(grabber_filter_.As(&grabber_)))
            throw std::runtime_error("DirectShow Sample Grabber is unavailable");
        AM_MEDIA_TYPE wanted{};
        wanted.majortype = MEDIATYPE_Video;
        const GUID* wantedSubtype = SubtypeFor(format);
        if (!wantedSubtype) throw std::runtime_error("DirectShow pixel format is unsupported");
        wanted.subtype = *wantedSubtype;
        wanted.formattype = GUID_NULL;
        if (FAILED(grabber_->SetMediaType(&wanted))
            || FAILED(graph_->AddFilter(grabber_filter_.Get(), L"Frame grabber"))
            || FAILED(CoCreateInstance(kNullRendererClsid, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&null_renderer_)))
            || FAILED(graph_->AddFilter(null_renderer_.Get(), L"Null renderer")))
            throw std::runtime_error("DirectShow frame sink creation failed");

        bool directConnected = false;
        ComPtr<IPin> capturePin;
        if (SUCCEEDED(builder_->FindPin(filter_.Get(), PINDIR_OUTPUT, &PIN_CATEGORY_CAPTURE,
                                        &MEDIATYPE_Video, FALSE, 0, &capturePin))
            && capturePin)
        {
            ComPtr<IPin> grabberIn = FindPinByDirection(grabber_filter_.Get(), PINDIR_INPUT);
            ComPtr<IPin> grabberOut = FindPinByDirection(grabber_filter_.Get(), PINDIR_OUTPUT);
            ComPtr<IPin> rendererIn = FindPinByDirection(null_renderer_.Get(), PINDIR_INPUT);
            if (grabberIn && grabberOut && rendererIn
                && SUCCEEDED(graph_->ConnectDirect(capturePin.Get(), grabberIn.Get(), nullptr))
                && SUCCEEDED(graph_->ConnectDirect(grabberOut.Get(), rendererIn.Get(), nullptr)))
            {
                directConnected = true;
            }
            else
            {
                DisconnectFilterPins(graph_.Get(), filter_.Get());
                DisconnectFilterPins(graph_.Get(), grabber_filter_.Get());
                DisconnectFilterPins(graph_.Get(), null_renderer_.Get());
            }
        }
        if (!directConnected)
        {
            std::cout << "[DirectShow] ConnectDirect unavailable for " << format_
                      << "; falling back to RenderStream." << std::endl;
            require(builder_->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                                           filter_.Get(), grabber_filter_.Get(),
                                           null_renderer_.Get()), "RenderStream");
        }
        LogGraphFilters(graph_.Get());

        AM_MEDIA_TYPE connected{};
        if (FAILED(grabber_->GetConnectedMediaType(&connected)))
            throw std::runtime_error("DirectShow cannot read output video mode");
        DWORD imageSize = 0;
        LONGLONG frameInterval = 0;
        LONG rawBiHeight = 0;
        bool isVideoInfo = true;
        ExtractVideoDimensions(&connected, width_, height_, rawBiHeight, frameInterval, imageSize, isVideoInfo);
        bottom_up_ = (format == "RGB24" || format == "RGB32") && rawBiHeight > 0;
        if (connected.cbFormat) CoTaskMemFree(connected.pbFormat);
        if (connected.pUnk) connected.pUnk->Release();
        if (connected.subtype != *wantedSubtype || width_ <= 0 || height_ <= 0)
            throw std::runtime_error("DirectShow did not produce the selected pixel format");
        const int channels = format == "RGB32" ? 4 : format == "RGB24" ? 3
                           : format == "YUY2" ? 2 : 1;
        stride_ = format == "MJPG" ? 1 : ((width_ * channels + 3) & ~3);
        const int rows = format == "NV12" ? height_ + height_ / 2 : height_;
        if (imageSize > 0 && rows > 0 && imageSize % rows == 0
            && imageSize / rows >= static_cast<DWORD>(width_ * channels))
            stride_ = static_cast<int>(imageSize / rows);

        const auto cropLayout = dshow::detail::MakeRawCropLayout(
            ParseRawFormat(format_), width_, height_, stride_, side_, bottom_up_);
        callback_.Attach(new FrameCallback(
            cropLayout,
            format == "MJPG" ? 0 : channels,
            bottom_up_,
            {width_, height_, bottom_up_ ? -stride_ : stride_,
             format == "NV12" ? runtime::kx::PixelFormat::Nv12
             : format == "YUY2" ? runtime::kx::PixelFormat::Yuy2
             : format == "RGB24" ? runtime::kx::PixelFormat::Bgr24
             : format == "RGB32" ? runtime::kx::PixelFormat::Bgra32
             : runtime::kx::PixelFormat::Unsupported}));
        require(grabber_->SetOneShot(FALSE), "SetOneShot");
        require(grabber_->SetBufferSamples(FALSE), "SetBufferSamples");
        require(grabber_->SetCallback(callback_.Get(), 1), "SetCallback");

        ComPtr<IMediaFilter> graphClock;
        bool clockDisabled = false;
        if (SUCCEEDED(graph_.As(&graphClock)) && graphClock)
            clockDisabled = SUCCEEDED(graphClock->SetSyncSource(nullptr));

        require(graph_.As(&control_), "QueryInterface(IMediaControl)");
        require(control_->Run(), "IMediaControl::Run");
        source_fps_ = frameInterval > 0
            ? static_cast<int>(std::lround(10000000.0 / frameInterval)) : fps;
        last_wait_log_ = std::chrono::steady_clock::now();
        std::cout << "[DirectShow] Opened device #" << index << " at "
                  << format_ << " " << width_ << "x" << height_
                  << " @ " << source_fps_ << " fps"
                  << " stride=" << stride_
                  << (bottom_up_ ? " bottom-up" : " top-down")
                  << " direct=" << (directConnected ? "yes" : "no")
                  << " clock=" << (clockDisabled ? "off" : "default") << std::endl;
    }

    void Close()
    {
        if (control_) control_->Stop();
        if (grabber_) grabber_->SetCallback(nullptr, 1);
        callback_.Reset();
        control_.Reset();
        null_renderer_.Reset();
        grabber_.Reset();
        grabber_filter_.Reset();
        filter_.Reset();
        builder_.Reset();
        graph_.Reset();
        if (gpu_stream_)
            cudaStreamSynchronize(gpu_stream_);
        for (auto& host : pinned_host_slots_)
        {
            if (host.upload_done) cudaEventDestroy(host.upload_done);
            if (host.data) cudaFreeHost(host.data);
            host = {};
        }
        if (gpu_stream_)
        {
            cudaStreamDestroy(gpu_stream_);
            gpu_stream_ = nullptr;
        }
        if (com_initialized_) CoUninitialize();
        com_initialized_ = false;
    }

    ComPtr<IGraphBuilder> graph_;
    ComPtr<ICaptureGraphBuilder2> builder_;
    ComPtr<IBaseFilter> filter_;
    ComPtr<IBaseFilter> grabber_filter_;
    ComPtr<IBaseFilter> null_renderer_;
    ComPtr<ISampleGrabber> grabber_;
    ComPtr<ISampleGrabberCB> callback_;
    ComPtr<IMediaControl> control_;
    int side_ = 1;
    std::string format_;
    int target_fps_ = 0;
    int source_fps_ = 0;
    int width_ = 0;
    int height_ = 0;
    int stride_ = 0;
    int64_t last_capture_ns_ = 0;
    dshow::detail::FramePacer pacer_;
    std::vector<BYTE> frame_pixels_;
    cv::Mat converted_;
    std::array<GpuImage, 8> gpu_slots_;
    size_t next_gpu_slot_ = 0;
    cudaStream_t gpu_stream_ = nullptr;
    bool gpu_pipeline_ready_ = false;
    GpuImage gpu_staging_;
    GpuImage gpu_full_;
    GpuReadyEventPool<8> ready_events_;
    std::array<PinnedHostSlot, 8> pinned_host_slots_{};
    size_t next_pinned_slot_ = 0;
    bool bottom_up_ = false;
    bool com_initialized_ = false;
    bool first_frame_logged_ = false;
    bool bad_frame_logged_ = false;
    bool upload_error_logged_ = false;
    std::chrono::steady_clock::time_point last_wait_log_{};
};
}

std::vector<Device> EnumerateDevices()
{
    std::vector<Device> result;
    std::thread worker([&] { result = EnumerateOnStaThread(); });
    worker.join();
    return result;
}

const Device* FindByName(const std::vector<Device>& devices, const std::string& name)
{
    for (const auto& device : devices)
        if (device.name == name) return &device;
    const auto normalized = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const size_t last = value.find_last_not_of(" \t");
        if (last == std::string::npos) return std::string();
        value.resize(last + 1);
        size_t start = value.size();
        while (start > 0 && std::isdigit(static_cast<unsigned char>(value[start - 1])))
            --start;
        if (start > 0 && start < value.size() && value[start - 1] == ' ')
            value.resize(start - 1);
        return value;
    };
    const std::string wanted = normalized(name);
    const Device* match = nullptr;
    for (const auto& device : devices)
    {
        if (normalized(device.name) != wanted) continue;
        if (match) return nullptr;
        match = &device;
    }
    return match;
}

std::unique_ptr<IScreenCapture> Create(int index, int width, int height,
                                       int fps, const std::string& format,
                                       int output_side)
{
    return std::make_unique<Capture>(index, width, height, fps, format, output_side);
}
}
