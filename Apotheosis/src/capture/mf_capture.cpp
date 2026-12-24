#include "mf_capture.h"
#include "capture_card_probe.h"
#include "dshow_capture.h"
#include "runtime/interruptible_slot.h"
#include "raw_frame_layout.h"
#include "output_geometry.h"
#include "runtime/latency_probe.h"
#include "runtime/kx_diagnostics.h"
#include "runtime/config_snapshot.h"
#include "runtime/sched_boost.h"
#include "config.h"

#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include "gpu_color_ops.h"
#include "mf_nv12_color.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
std::string WideToUtf8(const wchar_t* text)
{
    if (!text || !*text)
        return std::string();
    const int required = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1)
        return std::string();
    std::string result(static_cast<size_t>(required), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), required,
                            nullptr, nullptr) == 0)
        return {};
    result.resize(static_cast<size_t>(required - 1));
    return result;
}

ComPtr<IMFAttributes> CreateVideoDeviceAttributes()
{
    ComPtr<IMFAttributes> attrs;
    if (FAILED(MFCreateAttributes(&attrs, 1)))
        return nullptr;
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                   MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    return attrs;
}

const GUID& SubtypeFor(MFCapture::Format f)
{
    switch (f)
    {
    case MFCapture::Format::Nv12:  return MFVideoFormat_NV12;
    case MFCapture::Format::Mjpg:  return MFVideoFormat_MJPG;
    case MFCapture::Format::Yuy2:  return MFVideoFormat_YUY2;
    case MFCapture::Format::Rgb32:
    default:                       return MFVideoFormat_RGB32;
    }
}

bool GetSubType(IMFMediaType* type, GUID* subtype)
{
    return type && subtype && SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, subtype));
}

std::string ExplainMediaTypeError(HRESULT hr)
{
    char code[32]{};
    std::snprintf(code, sizeof(code), "hr=0x%08lX", static_cast<unsigned long>(hr));
    std::string text = code;
    if (hr == static_cast<HRESULT>(0x80070005))
        text += u8" [E_ACCESSDENIED: 设备正被另一个进程独占]";
    else if (hr == static_cast<HRESULT>(0xC00D3704))
        text += u8" [MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED: 设备被拔出或重置]";
    else if (hr == static_cast<HRESULT>(0xC00D3E85))
        text += u8" [MF_E_SHUTDOWN: 设备对象已被关闭]";
    else if (hr == static_cast<HRESULT>(0xC00D36B4))
        text += u8" [MF_E_INVALIDMEDIATYPE: 驱动/固件不接受该媒体类型]";
    return text;
}

// 手动指定：设备能力列表里没有请求的 格式/分辨率/帧率 时，仍然按用户填写的组合组装一个
// IMFMediaType，直接交给设备裁决（source reader 已禁用自动转换，所以这里不会被主机缩放糊弄过去）。
// 成功说明设备其实支持这个组合、只是没在能力列表里声明；失败就把设备返回的 HRESULT 原样报出。
bool BuildCustomMediaType(IMFSourceReader* reader, GUID wantSubtype,
                          int wantW, int wantH, int wantFps,
                          ComPtr<IMFMediaType>& out, std::string& how)
{
    out.Reset();
    ComPtr<IMFMediaType> templateType;
    long long best = -1;
    for (DWORD i = 0;; ++i)
    {
        ComPtr<IMFMediaType> t;
        const HRESULT hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &t);
        if (hr == MF_E_NO_MORE_TYPES)
            break;
        if (FAILED(hr) || !t)
            continue;
        GUID sub{};
        if (!GetSubType(t.Get(), &sub))
            continue;
        UINT32 w = 0, h = 0;
        if (FAILED(MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0)
            continue;
        const long long pixels = static_cast<long long>(w) * static_cast<long long>(h);
        const long long wanted = static_cast<long long>(wantW) * static_cast<long long>(wantH);
        long long distance = pixels > wanted ? pixels - wanted : wanted - pixels;
        if (sub != wantSubtype) distance += 1000000000LL;   // 同格式优先做模板
        if (best < 0 || distance < best)
        {
            best = distance;
            templateType = t;
        }
    }

    ComPtr<IMFMediaType> fresh;
    if (FAILED(MFCreateMediaType(&fresh)) || !fresh)
    {
        how = "MFCreateMediaType failed";
        return false;
    }
    if (templateType)
        fresh->CopyAllItems(templateType.Get());
    fresh->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    fresh->SetGUID(MF_MT_SUBTYPE, wantSubtype);
    fresh->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(fresh.Get(), MF_MT_FRAME_SIZE,
                       static_cast<UINT32>(wantW), static_cast<UINT32>(wantH));
    MFSetAttributeRatio(fresh.Get(), MF_MT_FRAME_RATE, static_cast<UINT32>(wantFps), 1);
    MFSetAttributeRatio(fresh.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    // 模板里的帧率范围/默认步长可能和手填值冲突，去掉让驱动按实际能力裁决
    fresh->DeleteItem(MF_MT_FRAME_RATE_RANGE_MIN);
    fresh->DeleteItem(MF_MT_FRAME_RATE_RANGE_MAX);
    if (wantSubtype != MFVideoFormat_MJPG)
    {
        LONG stride = 0;
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(wantSubtype.Data1, wantW, &stride)) && stride != 0)
            fresh->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(stride));
    }
    out = fresh;
    how = templateType ? u8"以同格式原生类型为模板改写" : u8"从零组装媒体类型";
    return true;
}

bool SelectExactMediaType(IMFSourceReader* reader,
                          GUID wantSubtype,
                          int wantW, int wantH, int wantFps,
                          double& outFps,
                          std::string& out_error)
{
    outFps = 0.0;
    out_error.clear();

    if (!reader)
    {
        out_error = "source reader unavailable";
        return false;
    }
    if (wantW <= 0 || wantH <= 0)
    {
        out_error = "no resolution selected (pick one from the device capability list)";
        return false;
    }
    if (wantFps <= 0)
    {
        out_error = "no frame rate selected (pick one from the device capability list)";
        return false;
    }

    const char* wantName = "OTHER";
    if (wantSubtype == MFVideoFormat_NV12)  wantName = "NV12";
    if (wantSubtype == MFVideoFormat_MJPG)  wantName = "MJPG";
    if (wantSubtype == MFVideoFormat_YUY2)  wantName = "YUY2";
    if (wantSubtype == MFVideoFormat_RGB32) wantName = "RGB32";

    struct TypeInfo
    {
        ComPtr<IMFMediaType> type;
        int    w = 0;
        int    h = 0;
        double fps = 0.0;
    };

    std::vector<TypeInfo>            sameFormat;
    std::vector<TypeInfo>            sameRes;
    std::vector<std::string>         otherFormats;
    std::vector<std::pair<int,int>>  allResolutions;
    constexpr size_t kNoExactMatch = static_cast<size_t>(-1);
    size_t exactIndex = kNoExactMatch;

    for (DWORD i = 0;; ++i)
    {
        ComPtr<IMFMediaType> t;
        const HRESULT hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &t);
        if (hr == MF_E_NO_MORE_TYPES)
            break;
        if (FAILED(hr) || !t)
            continue;

        GUID sub{};
        if (!GetSubType(t.Get(), &sub))
            continue;

        UINT32 w = 0, h = 0;
        if (FAILED(MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0 || w > INT_MAX / 4 || h > INT_MAX)
            continue;

        TypeInfo info;
        info.type = t;
        info.w = static_cast<int>(w);
        info.h = static_cast<int>(h);
        UINT32 num = 0, den = 0;
        if (SUCCEEDED(MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &num, &den)) && den != 0 && num != 0)
            info.fps = static_cast<double>(num) / den;
        else if (SUCCEEDED(MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE_RANGE_MAX, &num, &den)) && den != 0 && num != 0)
            info.fps = static_cast<double>(num) / den;

        if (sub != wantSubtype)
        {
            const char* other = "OTHER";
            if      (sub == MFVideoFormat_NV12)  other = "NV12";
            else if (sub == MFVideoFormat_MJPG)  other = "MJPG";
            else if (sub == MFVideoFormat_YUY2)  other = "YUY2";
            else if (sub == MFVideoFormat_RGB32) other = "RGB32";
            if (std::find(otherFormats.begin(), otherFormats.end(), std::string(other)) == otherFormats.end())
                otherFormats.push_back(other);
            continue;
        }

        const std::pair<int,int> wh{ info.w, info.h };
        if (std::find(allResolutions.begin(), allResolutions.end(), wh) == allResolutions.end())
            allResolutions.push_back(wh);

        const bool sameResolution = (info.w == wantW && info.h == wantH);

        if (sameResolution
            && std::abs(info.fps - static_cast<double>(wantFps)) <= 1.0
            && exactIndex == kNoExactMatch)
        {
            exactIndex = sameRes.size();
        }

        sameFormat.push_back(info);
        if (sameResolution)
            sameRes.push_back(std::move(info));
    }

    const TypeInfo* exact =
        (exactIndex == kNoExactMatch) ? nullptr : &sameRes[exactIndex];

    const auto joinRes = [](const std::vector<std::pair<int,int>>& v) {
        std::ostringstream os;
        for (size_t i = 0; i < v.size(); ++i)
        {
            if (i) os << ", ";
            os << v[i].first << "x" << v[i].second;
        }
        return os.str();
    };
    const auto joinNames = [](const std::vector<std::string>& v) {
        std::ostringstream os;
        for (size_t i = 0; i < v.size(); ++i) { if (i) os << ", "; os << v[i]; }
        return os.str();
    };

    // 手动指定：能力列表里没有这个组合时，按用户填写的组合直接向设备申请一次，
    // 让设备自己回答接受还是拒绝（拒绝时把它的 HRESULT 原样报出来）。
    const auto tryManual = [&](const std::string& nativeReason) -> bool {
        ComPtr<IMFMediaType> custom;
        std::string how;
        if (!BuildCustomMediaType(reader, wantSubtype, wantW, wantH, wantFps, custom, how))
        {
            out_error = nativeReason + u8"；" + how;
            return false;
        }
        const HRESULT setHr = reader->SetCurrentMediaType(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, custom.Get());
        if (SUCCEEDED(setHr))
        {
            outFps = static_cast<double>(wantFps);
            out_error.clear();
            std::cerr << "[MFCapture] 手动指定的 " << wantName << " " << wantW << "x" << wantH << "@"
                      << wantFps << "fps 被设备接受（" << how
                      << u8"；该组合不在设备能力列表内）" << std::endl;
            return true;
        }
        std::ostringstream os;
        os << u8"手动指定 " << wantName << " " << wantW << "x" << wantH << "@" << wantFps
           << u8"fps 被设备拒绝（" << ExplainMediaTypeError(setHr)
           << u8"）；设备能力列表里也没有这个组合：" << nativeReason;
        out_error = os.str();
        return false;
    };

    if (sameFormat.empty())
    {
        std::ostringstream os;
        os << "device does not offer the requested pixel format " << wantName;
        if (!otherFormats.empty())
            os << "; it offers: " << joinNames(otherFormats);
        else
            os << "; it offers no usable pixel format at all";
        if (tryManual(os.str()))
            return true;
        return false;
    }

    if (sameRes.empty())
    {
        std::ostringstream os;
        os << "device does not offer " << wantW << "x" << wantH << " in " << wantName
           << "; that format supports: " << joinRes(allResolutions);
        if (tryManual(os.str()))
            return true;
        return false;
    }

    if (!exact)
    {
        std::ostringstream os;
        os << "device does not support " << wantName << " " << wantW << "x" << wantH
           << " @ " << wantFps << "fps; that combination supports fps:";
        std::vector<int> rates;
        for (const auto& t : sameRes)
        {
            const int r = static_cast<int>(std::lround(t.fps));
            if (std::find(rates.begin(), rates.end(), r) == rates.end())
                rates.push_back(r);
        }
        std::sort(rates.begin(), rates.end());
        for (int r : rates) os << " " << r;
        if (tryManual(os.str()))
            return true;
        return false;
    }

    const HRESULT setHr = reader->SetCurrentMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, exact->type.Get());
    if (FAILED(setHr))
    {
        std::ostringstream os;
        os << "device refused to switch to " << wantName << " " << wantW << "x" << wantH
           << " @ " << wantFps << "fps (SetCurrentMediaType failed, "
           << ExplainMediaTypeError(setHr) << ")";
        out_error = os.str();
        return false;
    }

    outFps = exact->fps;
    return true;
}

bool QueryCurrentFrameGeometry(IMFSourceReader* reader, int& width, int& height, int& stride,
                               capture::Nv12ColorSpec& color)
{
    width = height = stride = 0;
    if (!reader)
        return false;

    ComPtr<IMFMediaType> current;
    if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current)) || !current)
        return false;

    color = capture::readMfNv12Color(current.Get());

    UINT32 w = 0, h = 0;
    if (FAILED(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0 || w > INT_MAX / 4 || h > INT_MAX)
        return false;
    width = static_cast<int>(w);
    height = static_cast<int>(h);

    UINT32 declaredStride = 0;
    if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &declaredStride)) && declaredStride > 0)
        stride = static_cast<int>(declaredStride);
    else
    {
        GUID subtype{};
        LONG defaultStride = 0;
        if (SUCCEEDED(current->GetGUID(MF_MT_SUBTYPE, &subtype)) &&
            SUCCEEDED(MFGetStrideForBitmapInfoHeader(subtype.Data1, width, &defaultStride)))
            stride = defaultStride;
        else
            stride = width * (subtype == MFVideoFormat_RGB32 ? 4
                            : subtype == MFVideoFormat_YUY2 ? 2 : 1);
    }
    return true;
}

double QpcNow100ns()
{
    LARGE_INTEGER counter{}, freq{};
    if (!QueryPerformanceCounter(&counter) || !QueryPerformanceFrequency(&freq)
        || freq.QuadPart <= 0)
        return -1.0;
    return static_cast<double>(counter.QuadPart) * 1.0e7 / static_cast<double>(freq.QuadPart);
}

double FileTimeNow100ns()
{
    FILETIME ft{};
#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0602)
    GetSystemTimePreciseAsFileTime(&ft);
#else
    GetSystemTimeAsFileTime(&ft);
#endif
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<double>(u.QuadPart);
}
struct SampleResult
{
    HRESULT status = S_OK;
    DWORD flags = 0;
    ComPtr<IMFSample> sample;
    int64_t capture_ns = 0;
    uint64_t device_timestamp = 0;
    double qpc100ns = -1;
    double file100ns = -1;
};

class SampleCallback final : public IMFSourceReaderCallback
{
public:
    runtime::InterruptibleSlot<SampleResult> slot;
    void SetDiagnosticLayout(runtime::kx::Layout layout) {
        std::lock_guard lock(diagnostic_mutex_);diagnostic_layout_=layout;
    }
    void SetReader(IMFSourceReader* reader)
    {
        std::lock_guard<std::mutex> lock(reader_mutex_);
        reader_ = reader;
        stopped_ = false;
    }
    void Stop()
    {
        std::lock_guard<std::mutex> lock(reader_mutex_);
        stopped_ = true;
        reader_.Reset();
    }
    uint64_t deliveredFrames() const { return delivered_frames_.load(std::memory_order_relaxed); }
    void RequestNext()
    {
        ComPtr<IMFSourceReader> reader;
        {
            std::lock_guard<std::mutex> lock(reader_mutex_);
            if (stopped_) return;
            reader = reader_;
        }
        if (!reader) return;
        const HRESULT hr = reader->ReadSample(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, nullptr, nullptr, nullptr);
        if (FAILED(hr))
        {
            SampleResult error;
            error.status = hr;
            slot.publish(std::move(error));
        }
    }
    STDMETHODIMP QueryInterface(REFIID iid, void** output) override
    {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFSourceReaderCallback))
        {
            *output = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    STDMETHODIMP OnReadSample(HRESULT status, DWORD, DWORD flags,
                             LONGLONG, IMFSample* sample) override
    {
        SampleResult result;
        result.capture_ns = runtime::latency::nowNs();
        result.qpc100ns = QpcNow100ns();
        result.file100ns = FileTimeNow100ns();
        result.status = status;
        result.flags = flags;
        result.sample = sample;
        if (sample)
        {
            sample->GetUINT64(MFSampleExtension_DeviceTimestamp, &result.device_timestamp);
            if (SUCCEEDED(status) && !(flags & MF_SOURCE_READERF_ERROR))
                delivered_frames_.fetch_add(1, std::memory_order_relaxed);
        }
        if(sample && runtime::kx::enabled()) {
            runtime::kx::Layout layout;
            {std::lock_guard lock(diagnostic_mutex_);layout=diagnostic_layout_;}
            ComPtr<IMFMediaBuffer> diagnosticBuffer;
            BYTE* pixels=nullptr;DWORD maximum=0,length=0;
            if(layout.format!=runtime::kx::PixelFormat::Unsupported &&
               SUCCEEDED(sample->ConvertToContiguousBuffer(&diagnosticBuffer)) && diagnosticBuffer &&
               SUCCEEDED(diagnosticBuffer->Lock(&pixels,&maximum,&length))) {
                runtime::kx::frame(pixels,length,layout,result.capture_ns,"MF");
                diagnosticBuffer->Unlock();
            } else runtime::kx::missingFrame(result.capture_ns,"MF");
        }
        slot.publish(std::move(result));
        // 立即请求下一帧。读线程忙时 slot 会覆盖旧 sample，只留下最新帧。
        if (SUCCEEDED(status) && !(flags & (MF_SOURCE_READERF_ERROR |
                                             MF_SOURCE_READERF_ENDOFSTREAM |
                                             MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)))
            RequestNext();
        return S_OK;
    }
    STDMETHODIMP OnFlush(DWORD) override { slot.close(); return S_OK; }
    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
private:
    std::atomic<ULONG> refs_{1};
    std::mutex diagnostic_mutex_;
    runtime::kx::Layout diagnostic_layout_;
    std::mutex reader_mutex_;
    ComPtr<IMFSourceReader> reader_;
    bool stopped_ = true;
    std::atomic<uint64_t> delivered_frames_{0};
};
}

MFCapture::Format MFCapture::ParseFormat(const std::string& s)
{
    if (s == "MJPG")  return Format::Mjpg;
    if (s == "YUY2" || s == "YUYV") return Format::Yuy2;
    if (s == "RGB32" || s == "RGBA" || s == "BGRA") return Format::Rgb32;
    return Format::Nv12;
}

const char* MFCapture::FormatLabel(Format f)
{
    switch (f)
    {
    case Format::Mjpg:  return "MJPG";
    case Format::Yuy2:  return "YUY2";
    case Format::Rgb32: return "RGB32";
    case Format::Nv12:
    default:            return "NV12";
    }
}

MFCapture::MFCapture(int src_width,
                     int src_height,
                     int out_side,
                     bool crop_enabled,
                     int capture_fps,
                     const std::string& format,
                     int device_index,
                     bool gpu_decode,
                     int out_height)
    : src_width_(std::max(0, src_width))
    , src_height_(std::max(0, src_height))
    , out_side_(std::max(1, out_side))
    , out_height_(crop_enabled && out_height > 0 ? out_height : out_side_)
    , crop_enabled_(crop_enabled)
    , capture_fps_(std::max(0, capture_fps))
    , format_(ParseFormat(format))
    , device_index_(std::max(0, device_index))
    , gpu_decode_(gpu_decode)
{
    source_fps_start_ = std::chrono::steady_clock::now();
    target_fps_.store(capture_fps_);
    receive_thread_ = std::thread(&MFCapture::ReceiveThread, this);
}

MFCapture::~MFCapture()
{
    should_stop_.store(true);
    if (receive_thread_.joinable())
        receive_thread_.join();

    if (gpu_stream_)
        cudaStreamSynchronize(gpu_stream_);

    if (pinned_jpeg_buffer_)
    {
        cudaFreeHost(pinned_jpeg_buffer_);
        pinned_jpeg_buffer_ = nullptr;
        pinned_jpeg_capacity_ = 0;
    }

    if (gpu_stream_)
    {
        cudaStreamDestroy(gpu_stream_);
        gpu_stream_ = nullptr;
    }
}

std::vector<MFDeviceInfo> MFCapture::EnumerateDevices()
{
    std::vector<MFDeviceInfo> devices;
    const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninit = SUCCEEDED(coInit);
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
    {
        ComPtr<IMFAttributes> attrs = CreateVideoDeviceAttributes();
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        if (attrs && SUCCEEDED(MFEnumDeviceSources(attrs.Get(), &activates, &count)))
        {
            for (UINT32 i = 0; i < count; ++i)
            {
                wchar_t* name = nullptr;
                UINT32 nameLen = 0;
                std::string label;
                if (SUCCEEDED(activates[i]->GetAllocatedString(
                        MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &nameLen)))
                {
                    label = WideToUtf8(name);
                    CoTaskMemFree(name);
                }

                MFDeviceInfo info;
                info.index = static_cast<int>(i);
                info.friendly_name = label;
                std::ostringstream display;
                display << u8"设备 #" << i;
                if (!label.empty())
                    display << " - " << label;
                info.name = display.str();
                devices.push_back(std::move(info));
                activates[i]->Release();
            }
            CoTaskMemFree(activates);
        }
        MFShutdown();
    }
    if (shouldUninit)
        CoUninitialize();
    return devices;
}

namespace
{

struct KnownFormat
{
    const GUID* guid;
    const char* name;
    bool        supported;
};

const KnownFormat kKnownFormats[] = {
    { &MFVideoFormat_NV12,   "NV12",  true  },
    { &MFVideoFormat_MJPG,   "MJPG",  true  },
    { &MFVideoFormat_YUY2,   "YUY2",  true  },
    { &MFVideoFormat_RGB32,  "RGB32", true  },
    { &MFVideoFormat_ARGB32, "RGB32", true  },
    { &MFVideoFormat_H264,   "H264",  false },
    { &MFVideoFormat_H264_ES,"H264",  false },
    { &MFVideoFormat_P010,   "P010",  false },
    { &MFVideoFormat_P016,   "P016",  false },
    { &MFVideoFormat_I420,   "I420",  false },
    { &MFVideoFormat_IYUV,   "IYUV",  false },
    { &MFVideoFormat_YV12,   "YV12",  false },
    { &MFVideoFormat_UYVY,   "UYVY",  false },
    { &MFVideoFormat_M4S2,   "M4S2",  false },
    { &MFVideoFormat_NV11,   "NV11",  false },
    { &MFVideoFormat_MP43,   "MP43",  false },
    { &MFVideoFormat_MP4S,   "MP4S",  false },
};

std::string FormatNameFromSubtype(REFGUID subtype, bool& supported)
{
    for (const auto& k : kKnownFormats)
    {
        if (IsEqualGUID(subtype, *k.guid))
        {
            supported = k.supported;
            return k.name;
        }
    }
    supported = false;
    wchar_t buf[64]{};
    StringFromGUID2(subtype, buf, 64);
    return WideToUtf8(buf);
}

int RoundFps(UINT32 num, UINT32 den)
{
    if (den == 0) return 0;
    return static_cast<int>(std::lround(static_cast<double>(num) / den));
}

}

bool MFCapture::ProbeCapabilities(MFDeviceInfo& dev)
{
    dev.caps.clear();
    dev.caps_probed = true;
    dev.probe_error.clear();

    const auto fail = [&](const char* step, HRESULT hr) {
        char code[16]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
        dev.probe_error = std::string(step) + " failed (" + code + ")";
    };

    const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninit = SUCCEEDED(coInit);

    bool ok = false;
    const HRESULT startupHr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (SUCCEEDED(startupHr))
    {
        ComPtr<IMFAttributes> attrs = CreateVideoDeviceAttributes();
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        const HRESULT enumHr = attrs
            ? MFEnumDeviceSources(attrs.Get(), &activates, &count) : E_FAIL;
        if (SUCCEEDED(enumHr))
        {
            if (dev.index >= 0 && static_cast<UINT32>(dev.index) < count)
            {
                IMFActivate* activate = activates[dev.index];

                ComPtr<IMFMediaSource> source;
                const HRESULT activateHr = activate->ActivateObject(
                    __uuidof(IMFMediaSource),
                    reinterpret_cast<void**>(source.GetAddressOf()));
                if (SUCCEEDED(activateHr))
                {
                    ComPtr<IMFSourceReader> reader;
                    const HRESULT readerHr = MFCreateSourceReaderFromMediaSource(
                        source.Get(), nullptr, &reader);
                    if (SUCCEEDED(readerHr))
                    {
                        for (DWORD i = 0; ; ++i)
                        {
                            ComPtr<IMFMediaType> mt;
                            const HRESULT hr = reader->GetNativeMediaType(
                                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                i, mt.GetAddressOf());
                            if (hr == MF_E_NO_MORE_TYPES)
                                break;
                            if (FAILED(hr))
                            {
                                if (i == 0) fail("GetNativeMediaType", hr);
                                break;
                            }

                            GUID sub{};
                            if (FAILED(mt->GetGUID(MF_MT_SUBTYPE, &sub)))
                                continue;

                            UINT32 w = 0, h = 0;
                            if (FAILED(MFGetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, &w, &h)))
                                continue;
                            if (w == 0 || h == 0)
                                continue;

                            UINT32 num = 0, den = 0;
                            if (FAILED(MFGetAttributeRatio(mt.Get(), MF_MT_FRAME_RATE, &num, &den)))
                            {
                                if (FAILED(MFGetAttributeRatio(
                                        mt.Get(), MF_MT_FRAME_RATE_RANGE_MAX, &num, &den)))
                                    continue;
                            }
                            const int fps = RoundFps(num, den);
                            if (fps <= 0) continue;

                            bool supported = false;
                            const std::string fname = FormatNameFromSubtype(sub, supported);

                            MFCapability* slot = nullptr;
                            for (auto& c : dev.caps)
                            {
                                if (c.format == fname && c.width == static_cast<int>(w)
                                    && c.height == static_cast<int>(h))
                                {
                                    slot = &c;
                                    break;
                                }
                            }
                            if (!slot)
                            {
                                MFCapability c;
                                c.format    = fname;
                                c.width     = static_cast<int>(w);
                                c.height    = static_cast<int>(h);
                                c.supported = supported;
                                dev.caps.push_back(std::move(c));
                                slot = &dev.caps.back();
                            }
                            if (std::find(slot->fps.begin(), slot->fps.end(), fps)
                                == slot->fps.end())
                                slot->fps.push_back(fps);
                        }

                        for (auto& c : dev.caps)
                            std::sort(c.fps.begin(), c.fps.end());

                        ok = !dev.caps.empty();
                        if (!ok && dev.probe_error.empty())
                            dev.probe_error = "MF reader returned no usable video modes";
                    }
                    else fail("MFCreateSourceReaderFromMediaSource", readerHr);
                    reader.Reset();
                    source.Reset();
                    activate->ShutdownObject();
                }
                else fail("ActivateObject", activateHr);
            }
            else dev.probe_error = "Device index changed during capability probe";
            for (UINT32 i = 0; i < count; ++i)
                activates[i]->Release();
            CoTaskMemFree(activates);
        }
        else fail("MFEnumDeviceSources", enumHr);
        MFShutdown();
    }
    else fail("MFStartup", startupHr);
    if (shouldUninit)
        CoUninitialize();

    if (!ok && dev.probe_error.empty())
        dev.probe_error = "No video modes reported by this device";
    return ok;
}

namespace capture_card
{

namespace
{
void ApplyDirectShowFallback(std::vector<MFDeviceInfo>& devices)
{
    const bool needFallback = std::any_of(devices.begin(), devices.end(),
        [](const MFDeviceInfo& d) {
            return d.caps_probed && d.caps.empty()
                && d.probe_error.find("ActivateObject failed (0xC00D36B4)") != std::string::npos;
        });
    if (!needFallback) return;

    const auto directshow = dshow::EnumerateDevices();
    for (auto& device : devices)
    {
        if (!device.caps.empty() || device.probe_error.find("ActivateObject failed (0xC00D36B4)") == std::string::npos)
            continue;
        if (const auto* alternative = dshow::FindByName(directshow, device.friendly_name))
        {
            if (!alternative->caps.empty())
            {
                device.caps = alternative->caps;
                device.directshow_fallback = true;
                device.directshow_index = alternative->index;
                device.probe_error.clear();
            }
        }
    }
}
}

std::vector<MFDeviceInfo> ProbeAll()
{
    auto devices = MFCapture::EnumerateDevicesWithCaps(-1);
    ApplyDirectShowFallback(devices);
    return devices;
}

std::vector<MFDeviceInfo> ProbeMediaFoundation()
{
    return MFCapture::EnumerateDevicesWithCaps(-1);
}

std::vector<MFDeviceInfo> ProbeDirectShow()
{
    const auto directshow = dshow::EnumerateDevices();
    std::vector<MFDeviceInfo> devices;
    devices.reserve(directshow.size());
    for (const auto& source : directshow) {
        MFDeviceInfo device;
        device.index = source.index;
        device.name = source.name;
        device.friendly_name = source.name;
        device.caps = source.caps;
        device.caps_probed = true;
        device.directshow_fallback = true;
        device.directshow_index = source.index;
        devices.push_back(std::move(device));
    }
    return devices;
}

std::vector<MFDeviceInfo> ProbeOne(int device_index)
{
    auto devices = MFCapture::EnumerateDevicesWithCaps(device_index);
    ApplyDirectShowFallback(devices);
    return devices;
}

const MFDeviceInfo* FindByName(const std::vector<MFDeviceInfo>& devs,
                               const std::string& friendly_name)
{
    if (friendly_name.empty())
        return nullptr;
    for (const auto& d : devs)
        if (d.friendly_name == friendly_name)
            return &d;
    return nullptr;
}

}

std::vector<MFDeviceInfo> MFCapture::EnumerateDevicesWithCaps(int probe_index)
{
    std::vector<MFDeviceInfo> devices = EnumerateDevices();
    for (auto& d : devices)
    {
        if (probe_index >= 0 && d.index != probe_index)
            continue;
        ProbeCapabilities(d);
    }
    return devices;
}

void MFCapture::EnableRawNv12(bool enabled)
{
    enabled = enabled && raw_nv12_supported_.load() && gpu_decode_ && format_ == Format::Nv12;
    if (raw_nv12_enabled_.exchange(enabled) == enabled) return;
    std::lock_guard<std::mutex> lock(frame_mutex_);
    raw_nv12_frame_ = {};
    while (!cpu_frame_queue_.empty()) cpu_frame_queue_.pop();
    while (!gpu_frame_queue_.empty()) gpu_frame_queue_.pop();
}

capture::RawNv12Frame MFCapture::GetNextFrameNv12()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    auto frame = std::move(raw_nv12_frame_);
    raw_nv12_frame_ = {};
    if (!frame.empty()) last_dequeued_capture_ns_ = frame.captureNs;
    return frame;
}

cv::Mat MFCapture::GetNextFrameCpu()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (cpu_frame_queue_.empty())
        return cv::Mat();
    last_dequeued_capture_ns_ = cpu_frame_queue_.front().capture_ns;
    cv::Mat frame = std::move(cpu_frame_queue_.front().image);
    cpu_frame_queue_.pop();
    return frame;
}

GpuImage MFCapture::GetNextFrameGpu()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (gpu_frame_queue_.empty())
        return GpuImage();
    last_dequeued_capture_ns_ = gpu_frame_queue_.front().capture_ns;
    GpuImage frame = std::move(gpu_frame_queue_.front().image);
    gpu_frame_queue_.pop();
    return frame;
}

bool MFCapture::EnsureGpuContext()
{
    if (gpu_stream_)
        return true;
    if (cudaStreamCreateWithFlags(&gpu_stream_, cudaStreamNonBlocking) != cudaSuccess)
    {
        std::cerr << "[MFCapture] CUDA stream creation failed." << std::endl;
        return false;
    }

    int dev = 0;
    cudaGetDevice(&dev);
    cudaDeviceProp props{};
    cudaGetDeviceProperties(&props, dev);
    npp_ctx_.hStream                            = gpu_stream_;
    npp_ctx_.nCudaDeviceId                      = dev;
    npp_ctx_.nMultiProcessorCount               = props.multiProcessorCount;
    npp_ctx_.nMaxThreadsPerMultiProcessor       = props.maxThreadsPerMultiProcessor;
    npp_ctx_.nMaxThreadsPerBlock                = props.maxThreadsPerBlock;
    npp_ctx_.nSharedMemPerBlock                 = props.sharedMemPerBlock;
    npp_ctx_.nCudaDevAttrComputeCapabilityMajor = props.major;
    npp_ctx_.nCudaDevAttrComputeCapabilityMinor = props.minor;
    cudaStreamGetFlags(gpu_stream_, &npp_ctx_.nStreamFlags);

    return true;
}

void MFCapture::ReceiveThread()
{
    sched_boost::LiveThreadBoost threadBoost;
    const HRESULT coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninit = SUCCEEDED(coInit);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
    {
        std::cerr << "[MFCapture] MFStartup failed." << std::endl;
        if (shouldUninit)
            CoUninitialize();
        receive_finished_.store(true);
        return;
    }

    ComPtr<IMFMediaSource> source;
    ComPtr<IMFSourceReader> reader;
    ComPtr<SampleCallback> callback;
    callback.Attach(new SampleCallback());
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    double negotiatedFps = 0.0;

    ComPtr<IMFAttributes> deviceAttrs = CreateVideoDeviceAttributes();
    if (!deviceAttrs || FAILED(MFEnumDeviceSources(deviceAttrs.Get(), &activates, &count)) || count == 0)
    {
        std::cerr << "[MFCapture] No video capture devices found." << std::endl;
        goto cleanup;
    }

    if (device_index_ >= static_cast<int>(count))
    {
        std::cerr << "[MFCapture] Device index " << device_index_
                  << " out of range (only " << count << " device(s) present). "
                     "No substitution is performed." << std::endl;
        open_error_ = "selected capture device is no longer present";
        goto cleanup;
    }

    if (FAILED(activates[device_index_]->ActivateObject(IID_PPV_ARGS(&source))))
    {
        std::cerr << "[MFCapture] Failed to activate capture device." << std::endl;
        goto cleanup;
    }

    {
        bool sourceAccepts = false;
        ComPtr<IMFMediaSourceEx> sourceEx;
        if (SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&sourceEx))) && sourceEx)
        {
            ComPtr<IMFAttributes> sourceAttrs;
            if (SUCCEEDED(sourceEx->GetSourceAttributes(&sourceAttrs)) && sourceAttrs)
            {
                sourceAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
                UINT32 flag = 0;
                sourceAccepts = SUCCEEDED(sourceAttrs->GetUINT32(MF_LOW_LATENCY, &flag)) && flag != 0;
            }
        }
        std::cout << "[MFCapture] MF_LOW_LATENCY: media source attributes "
                  << (sourceAccepts ? "set" : "not accessible on this source")
                  << "; source reader: set" << std::endl;
    }

    {
        reader.Reset();
        ComPtr<IMFAttributes> readerAttrs;
        MFCreateAttributes(&readerAttrs, 4);
        if (!readerAttrs || FAILED(readerAttrs->SetUnknown(
                MF_SOURCE_READER_ASYNC_CALLBACK, callback.Get())))
        {
            open_error_ = "failed to configure asynchronous Media Foundation reader";
            goto cleanup;
        }
        if (readerAttrs)
        {
            readerAttrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
            readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, FALSE);
            readerAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
            // The callback runs on Media Foundation's own work queue rather
            // than ReceiveThread. Register those reader threads as well.
            if (runtime_config::read()->use_mmcss)
                readerAttrs->SetString(MF_READWRITE_MMCSS_CLASS, L"Games");
        }
        if (FAILED(MFCreateSourceReaderFromMediaSource(source.Get(), readerAttrs.Get(), &reader)))
        {
            std::cerr << "[MFCapture] Failed to create source reader." << std::endl;
            open_error_ = "failed to create Media Foundation source reader";
            goto cleanup;
        }

        double negotiatedOut = 0.0;
        std::string why;
        const bool ok = SelectExactMediaType(reader.Get(), SubtypeFor(format_),
                                             src_width_, src_height_, capture_fps_,
                                             negotiatedOut, why);
        if (!ok)
        {
            std::cerr << "[MFCapture] " << why << std::endl;
            open_error_ = why;
            goto cleanup;
        }
        negotiatedFps = negotiatedOut;

        if (!QueryCurrentFrameGeometry(reader.Get(), frame_width_, frame_height_, frame_stride_, nv12_color_))
        {
            std::cerr << "[MFCapture] Device accepted the mode but reported no frame geometry." << std::endl;
            open_error_ = "device accepted the mode but reported no frame geometry";
            goto cleanup;
        }
    }

    if (gpu_decode_)
    {
        if (!EnsureGpuContext())
            goto cleanup;
        for (auto& slot : out_pool_)
            if (!slot.create(out_height_, out_side_, 3))
                goto cleanup;
        if (format_ != Format::Mjpg)
        {
            int left = 0, top = 0, roiW = 0, roiH = 0;
            ResolveRoi(frame_width_, frame_height_, left, top, roiW, roiH);
            const int sourceChannels = format_ == Format::Rgb32 ? 4
                                     : format_ == Format::Yuy2 ? 2 : 1;
            const int uploadRows = format_ == Format::Nv12 ? roiH + roiH / 2 : roiH;
            if (!scratch_a_.create(uploadRows, roiW, sourceChannels)
                || (format_ == Format::Nv12
                    && !scratch_b_.create(roiH / 2, roiW, 1))
                || !scratch_full_.create(roiH, roiW, 3))
                goto cleanup;
        }
        if (format_ == Format::Mjpg)
        {
            gpu_decoder_ = std::make_unique<capture::GpuJpegDecoder>();
            if (!gpu_decoder_->init())
            {
                std::cerr << "[MFCapture] nvJPEG is unavailable but MJPG was selected. "
                             "Refusing to fall back to CPU decode (that would silently cost "
                             "several ms per frame). Pick an uncompressed format instead."
                          << std::endl;
                open_error_ = "MJPG selected but nvJPEG GPU decoder is unavailable";
                goto cleanup;
            }
        }
    }

    std::cout << "[MFCapture] " << FormatLabel(format_)
              << " @ " << frame_width_ << "x" << frame_height_
              << "@" << negotiatedFps << "fps"
              << " stride=" << frame_stride_
              << " -> " << out_side_ << "x" << out_height_
              << (crop_enabled_ ? " (center-crop)" : " (scaled)")
              << " [" << (gpu_decode_ ? "GPU" : "CPU") << "]" << std::endl;
    negotiated_fps_.store(static_cast<int>(std::lround(negotiatedFps)));
    if (format_ == Format::Nv12)
        std::cout << "[MFCapture] NV12 color: " << capture::nv12ColorName(nv12_color_) << std::endl;

    source_frame_count_ = 0;
    source_fps_smoothed_ = 0.0;
    source_fps_start_ = std::chrono::steady_clock::now();
    is_open_.store(true);
    StartDecodeWorkers();
    StartProcessWorker();
    callback->SetDiagnosticLayout({frame_width_,frame_height_,frame_stride_,
        format_==Format::Nv12?runtime::kx::PixelFormat::Nv12:
        format_==Format::Yuy2?runtime::kx::PixelFormat::Yuy2:
        format_==Format::Rgb32?runtime::kx::PixelFormat::Bgra32:runtime::kx::PixelFormat::Unsupported});
    callback->SetReader(reader.Get());
    callback->RequestNext();
    while (!should_stop_.load())
    {
        const auto scheduling = runtime_config::read();
        threadBoost.update(scheduling->use_mmcss,
                           scheduling->mmcss_task_name.c_str());
        SampleResult result;
        if (!callback->slot.wait(result, should_stop_)) break;
        runtime::timing::interval(runtime::timing::Step::CaptureRead,result.capture_ns,
            runtime::timing::nowNs(),result.capture_ns);
        if (FAILED(result.status) || (result.flags & MF_SOURCE_READERF_ERROR))
        {
            open_error_ = "Media Foundation sample delivery failed: " + ExplainMediaTypeError(result.status);
            break;
        }
        if (result.flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            open_error_ = "Media Foundation source ended; reopening selected device";
            break;
        }
        if (result.flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
        {
            ComPtr<IMFMediaType> changedType;
            GUID subtype{};
            UINT32 width = 0, height = 0;
            if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &changedType))
                || FAILED(changedType->GetGUID(MF_MT_SUBTYPE, &subtype))
                || FAILED(MFGetAttributeSize(changedType.Get(), MF_MT_FRAME_SIZE, &width, &height))
                || subtype != SubtypeFor(format_) || width != src_width_ || height != src_height_
                || !QueryCurrentFrameGeometry(reader.Get(), frame_width_, frame_height_, frame_stride_, nv12_color_))
            {
                open_error_ = "capture media type changed unexpectedly; reopening selected mode";
                break;
            }
            if (format_ == Format::Nv12)
                std::cout << "[MFCapture] NV12 color changed: " << capture::nv12ColorName(nv12_color_) << std::endl;
            callback->SetDiagnosticLayout({frame_width_,frame_height_,frame_stride_,
                format_==Format::Nv12?runtime::kx::PixelFormat::Nv12:
                format_==Format::Yuy2?runtime::kx::PixelFormat::Yuy2:
                format_==Format::Rgb32?runtime::kx::PixelFormat::Bgra32:runtime::kx::PixelFormat::Unsupported});
            callback->RequestNext();
        }
        auto sample = std::move(result.sample);
        if (!sample) continue;
        device_age_.update(result.device_timestamp, result.qpc100ns,
                           result.file100ns, result.capture_ns);
        if (!result.device_timestamp && !device_age_missing_logged_)
        {
            device_age_missing_logged_ = true;
            std::cout << "[MFCapture] no device timestamp; driver frame age unavailable."
                      << std::endl;
        }

        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer)
            continue;

        BYTE* data = nullptr;
        DWORD maxLen = 0, currentLen = 0;
        if (FAILED(buffer->Lock(&data, &maxLen, &currentLen)))
            continue;

        if (data && currentLen > 0)
        {
            TickFps(callback->deliveredFrames());
            if (ShouldDispatchFrame())
            {
                if (format_ == Format::Mjpg && gpu_decode_
                    && !mjpg_cpu_fallback_ && crop_enabled_)
                    EnqueueJpegJob(data, static_cast<size_t>(currentLen), result.capture_ns);
                else
                    EnqueueProcessJob(data, static_cast<size_t>(currentLen), result.capture_ns);
            }
        }

        buffer->Unlock();
    }

cleanup:
    if (!open_error_.empty()) std::cerr << "[MFCapture] " << open_error_ << std::endl;
    callback->Stop();
    callback->slot.close();
    if (reader) reader->Flush(MF_SOURCE_READER_ALL_STREAMS);
    StopProcessWorker();
    StopDecodeWorkers();
    is_open_.store(false);
    if (activates)
    {
        for (UINT32 i = 0; i < count; ++i)
            activates[i]->Release();
        CoTaskMemFree(activates);
    }
    if (source)
        source->Shutdown();
    reader.Reset();
    source.Reset();
    device_age_.invalidate();
    receive_finished_.store(true);
    MFShutdown();
    if (shouldUninit)
        CoUninitialize();
}

void MFCapture::StartProcessWorker()
{
    process_stop_.store(false);
    process_thread_ = std::thread(&MFCapture::ProcessWorkerLoop, this);
}

void MFCapture::StopProcessWorker()
{
    process_stop_.store(true);
    process_cv_.notify_all();
    if (process_thread_.joinable())
        process_thread_.join();
    std::lock_guard<std::mutex> lock(process_mutex_);
    std::queue<ProcessJob> empty;
    process_queue_.swap(empty);
    process_free_buffers_.clear();
}

void MFCapture::EnqueueProcessJob(const uint8_t* data, size_t size, int64_t capture_ns)
{
    runtime::timing::Scope copyTime(runtime::timing::Step::CaptureCopy,capture_ns);
    if (!data || size == 0)
        return;
    const int channels = format_ == Format::Rgb32 ? 4 : format_ == Format::Yuy2 ? 2 : 1;
    if (format_ != Format::Mjpg && !capture::rawFrameFits(size, frame_width_, frame_height_,
            frame_stride_, channels, format_ == Format::Nv12))
    {
        std::cerr << "[MFCapture] Dropped truncated or invalid raw sample." << std::endl;
        return;
    }
    if (format_ != Format::Mjpg)
        optic_luma_.offer(data,frame_width_,frame_height_,frame_stride_,channels,capture_ns);
    ProcessJob job;
    job.capture_ns = capture_ns;
    {
        std::lock_guard<std::mutex> lock(process_mutex_);
        if (!process_free_buffers_.empty())
        {
            job.bytes = std::move(process_free_buffers_.back());
            process_free_buffers_.pop_back();
        }
    }

    job.width = frame_width_;
    job.height = frame_height_;
    job.stride = frame_stride_;
    job.nv12_color = nv12_color_;
    bool copied = false;
    if (format_ != Format::Mjpg && frame_width_ > 0 && frame_height_ > 0)
    {
        int left = 0, top = 0, roiW = 0, roiH = 0;
        ResolveRoi(frame_width_, frame_height_, left, top, roiW, roiH);
        const bool bottomUp = frame_stride_ < 0;
        const int srcStride = bottomUp ? -frame_stride_ : frame_stride_;
        if (format_ == Format::Nv12) { roiW &= ~1; roiH &= ~1; }
        else if (format_ == Format::Yuy2) roiW &= ~1;
        const size_t rowBytes = static_cast<size_t>(roiW) * channels;
        const size_t yEnd = static_cast<size_t>(top + roiH - 1) * srcStride
                          + static_cast<size_t>(left) * channels + rowBytes;

        if (roiW > 0 && roiH > 0 && yEnd <= size)
        {
            size_t total = rowBytes * roiH;
            if (format_ == Format::Nv12)
                total += static_cast<size_t>(roiW) * (roiH / 2);
            job.bytes.resize(total);
            for (int row = 0; row < roiH; ++row)
                std::memcpy(job.bytes.data() + static_cast<size_t>(row) * rowBytes,
                            data + static_cast<size_t>(bottomUp ? frame_height_ - 1 - (top + row) : top + row) * srcStride
                                 + static_cast<size_t>(left) * channels,
                            rowBytes);

            if (format_ == Format::Nv12)
            {
                const size_t uvBase = static_cast<size_t>(srcStride) * frame_height_;
                if (roiH >= 2)
                {
                    const size_t uvEnd = uvBase
                        + static_cast<size_t>(top / 2 + roiH / 2 - 1) * srcStride
                        + left + roiW;
                    if (uvEnd <= size)
                    {
                        uint8_t* dstUv = job.bytes.data() + rowBytes * roiH;
                        for (int row = 0; row < roiH / 2; ++row)
                            std::memcpy(dstUv + static_cast<size_t>(row) * roiW,
                                        data + uvBase
                                             + static_cast<size_t>(top / 2 + row) * srcStride + left,
                                        static_cast<size_t>(roiW));
                        copied = true;
                    }
                }
            }
            else
            {
                copied = true;
            }

            if (copied)
            {
                job.width = roiW;
                job.height = roiH;
                job.stride = static_cast<int>(rowBytes);
            }
        }
    }
    if (!copied)
    {
        job.bytes.resize(size);
        std::memcpy(job.bytes.data(), data, size);
    }

    job.queued_ns=runtime::timing::nowNs();
    if (raw_nv12_enabled_.load()) {
        if (copied && job.width == out_side_ && job.height == out_height_ &&
            !(job.width & 1) && !(job.height & 1)) {
            capture::RawNv12Frame frame;
            frame.width = frame.viewWidth = job.width;
            frame.height = frame.viewHeight = job.height;
            frame.stride = job.stride;
            frame.captureNs = capture_ns;
            frame.limitedRange = job.nv12_color.limitedRange;
            frame.colorMatrix = job.nv12_color.matrix;
            frame.storage = std::make_shared<const std::vector<uint8_t>>(std::move(job.bytes));
            {
                std::lock_guard<std::mutex> lock(frame_mutex_);
                if (raw_nv12_enabled_.load()) raw_nv12_frame_ = std::move(frame);
            }
            frame_cv_.notify_one();
            return;
        }
        // Preserve the existing resize/format behavior for unsupported geometry.
        raw_nv12_supported_.store(false);
        raw_nv12_enabled_.store(false);
    }

    {
        std::lock_guard<std::mutex> lock(process_mutex_);
        while (static_cast<int>(process_queue_.size()) >= MAX_PROCESS_QUEUE)
        {
            ProcessJob stale = std::move(process_queue_.front());
            process_queue_.pop();
            if (process_free_buffers_.size() < MAX_PROCESS_QUEUE + 8)
                process_free_buffers_.push_back(std::move(stale.bytes));
        }
        process_queue_.push(std::move(job));
    }
    process_cv_.notify_one();
}

void MFCapture::ProcessWorkerLoop()
{
    sched_boost::LiveThreadBoost threadBoost;
    static constexpr size_t HOST_RING = 8;
    std::array<ProcessJob, HOST_RING> hostRing;
    std::array<cudaEvent_t, HOST_RING> hostDone{};
    std::array<bool, HOST_RING> hostPending{};
    size_t hostIdx = 0;
    const bool rawGpu = gpu_decode_ && format_ != Format::Mjpg;
    if (rawGpu)
        for (auto& event : hostDone)
            cudaEventCreateWithFlags(&event, cudaEventDisableTiming);

    for (;;)
    {
        const auto scheduling = runtime_config::read();
        threadBoost.update(scheduling->use_mmcss,
                           scheduling->mmcss_task_name.c_str());
        ProcessJob job;
        {
            std::unique_lock<std::mutex> lock(process_mutex_);
            process_cv_.wait(lock, [this] {
                return process_stop_.load() || !process_queue_.empty();
            });
            if (process_stop_.load())
                break;
            job = std::move(process_queue_.front());
            process_queue_.pop();
        }

        runtime::timing::interval(runtime::timing::Step::CaptureProcessQueue,job.queued_ns,
            runtime::timing::nowNs(),job.capture_ns);
        const uint8_t* data = job.bytes.data();
        size_t rawSlot = 0;
        if (rawGpu)
        {
            rawSlot = hostIdx;
            hostIdx = (hostIdx + 1) % HOST_RING;
            if (hostPending[rawSlot] && hostDone[rawSlot])
                cudaEventSynchronize(hostDone[rawSlot]);
            if (!hostRing[rawSlot].bytes.empty())
            {
                std::lock_guard<std::mutex> lock(process_mutex_);
                if (process_free_buffers_.size() < MAX_PROCESS_QUEUE + HOST_RING)
                    process_free_buffers_.push_back(std::move(hostRing[rawSlot].bytes));
            }
            hostRing[rawSlot] = std::move(job);
            data = hostRing[rawSlot].bytes.data();
        }
        const ProcessJob& activeJob = rawGpu ? hostRing[rawSlot] : job;
        process_capture_ns_ = activeJob.capture_ns;
        runtime::timing::Scope conversionTime(runtime::timing::Step::CaptureConvertSubmit,activeJob.capture_ns);
        switch (format_)
        {
        case Format::Nv12:
            gpu_decode_ ? PushNv12Gpu(data, activeJob.width, activeJob.height, activeJob.stride, activeJob.nv12_color)
                        : PushNv12Cpu(data, activeJob.width, activeJob.height, activeJob.stride, activeJob.nv12_color);
            break;
        case Format::Yuy2:
            gpu_decode_ ? PushYuy2Gpu(data, activeJob.width, activeJob.height, activeJob.stride)
                        : PushYuy2Cpu(data, activeJob.width, activeJob.height, activeJob.stride);
            break;
        case Format::Rgb32:
            gpu_decode_ ? PushRgb32Gpu(data, activeJob.width, activeJob.height, activeJob.stride)
                        : PushRgb32Cpu(data, activeJob.width, activeJob.height, activeJob.stride);
            break;
        case Format::Mjpg:
            if (gpu_decode_ && !mjpg_cpu_fallback_)
                PushMjpgGpu(data, job.bytes.size());
            else
                PushMjpgCpu(data, job.bytes.size());
            break;
        }

        if (rawGpu)
        {
            if (hostDone[rawSlot])
            {
                cudaEventRecord(hostDone[rawSlot], gpu_stream_);
                hostPending[rawSlot] = true;
            }
            else
            {
                cudaStreamSynchronize(gpu_stream_);
                hostRing[rawSlot].bytes.clear();
            }
        }
        else if (!job.bytes.empty())
        {
            std::lock_guard<std::mutex> lock(process_mutex_);
            if (process_free_buffers_.size() < MAX_PROCESS_QUEUE + HOST_RING)
                process_free_buffers_.push_back(std::move(job.bytes));
        }
    }

    if (gpu_stream_)
        cudaStreamSynchronize(gpu_stream_);
    for (auto& event : hostDone)
        if (event) cudaEventDestroy(event);
}

void MFCapture::TickFps(uint64_t delivered_frames)
{
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = now - source_fps_start_;
    if (elapsed.count() >= 0.5)
    {
        const double instant = (delivered_frames - source_frame_count_) / elapsed.count();
        source_fps_smoothed_ = source_fps_smoothed_ <= 0.0
            ? instant
            : source_fps_smoothed_ * 0.75 + instant * 0.25;
        source_fps_.store(static_cast<int>(std::lround(source_fps_smoothed_)));
        source_frame_count_ = delivered_frames;
        source_fps_start_ = now;
    }
}

int MFCapture::GetDeviceFrameAgeUs() const
{
    return device_age_.read(runtime::latency::nowNs());
}

void MFCapture::EnqueueCpu(cv::Mat&& frame)
{
    if (frame.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        while (static_cast<int>(cpu_frame_queue_.size()) >= MAX_QUEUE_SIZE)
            cpu_frame_queue_.pop();
        cpu_frame_queue_.push({std::move(frame), process_capture_ns_});
    }
    frame_cv_.notify_one();
}

void MFCapture::EnqueueGpu(GpuImage&& frame)
{
    if (frame.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        while (static_cast<int>(gpu_frame_queue_.size()) >= MAX_QUEUE_SIZE)
            gpu_frame_queue_.pop();
        gpu_frame_queue_.push({std::move(frame), process_capture_ns_});
    }
    frame_cv_.notify_one();
}

bool MFCapture::WaitFrame(int timeoutMs)
{
    std::unique_lock<std::mutex> lock(frame_mutex_);
    return frame_cv_.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] {
            if(raw_nv12_enabled_.load())return !raw_nv12_frame_.empty();
            return !gpu_frame_queue_.empty() || !cpu_frame_queue_.empty();
        });
}

void MFCapture::StartDecodeWorkers()
{
    if (!(format_ == Format::Mjpg && gpu_decode_ && crop_enabled_))
        return;
    workers_stop_.store(false);
    enqueued_seq_.store(0);
    job_seq_ = 0;
    decode_workers_.clear();
    for (int i = 0; i < DECODE_WORKERS; ++i)
        decode_workers_.emplace_back(&MFCapture::DecodeWorkerLoop, this);
}

void MFCapture::StopDecodeWorkers()
{
    if (decode_workers_.empty())
        return;
    workers_stop_.store(true);
    job_cv_.notify_all();
    for (auto& t : decode_workers_)
        if (t.joinable())
            t.join();
    decode_workers_.clear();
    std::lock_guard<std::mutex> lock(job_mutex_);
    std::queue<DecodeJob> empty;
    job_queue_.swap(empty);
}

void MFCapture::EnqueueJpegJob(const uint8_t* data, size_t size, int64_t capture_ns)
{
    if (!data || size == 0)
        return;
    DecodeJob job;
    job.capture_ns = capture_ns;
    job.seq = ++job_seq_;

    // Reuse an idle JPEG buffer where possible. Keep a bounded queue so
    // short worker stalls do not immediately lower delivered FPS.
    {
        std::lock_guard<std::mutex> lock(job_mutex_);
        if (!job_free_buffers_.empty())
        {
            job.jpeg = std::move(job_free_buffers_.back());
            job_free_buffers_.pop_back();
        }
        else if (static_cast<int>(job_queue_.size()) >= MAX_JOB_QUEUE)
        {
            job.jpeg = std::move(job_queue_.front().jpeg);
            job_queue_.pop();
        }
    }
    job.jpeg.assign(data, data + size);

    {
        std::lock_guard<std::mutex> lock(job_mutex_);
        while (static_cast<int>(job_queue_.size()) >= MAX_JOB_QUEUE)
        {
            DecodeJob stale = std::move(job_queue_.front());
            job_queue_.pop();
            if (job_free_buffers_.size() < static_cast<size_t>(MAX_JOB_QUEUE) + DECODE_WORKERS)
                job_free_buffers_.push_back(std::move(stale.jpeg));
        }
        job_queue_.push(std::move(job));
    }
    job_cv_.notify_one();
}

void MFCapture::SetTargetFps(int fps)
{
    target_fps_.store(std::max(0, fps));
}

bool MFCapture::ShouldDispatchFrame()
{
    const int fps = target_fps_.load();
    if (fps <= 0)
        return true;
    const int sourceFps = negotiated_fps_.load();
    const int tolerance = std::max(2, fps / 100);
    if (sourceFps > 0 && sourceFps <= fps + tolerance)
        return true;
    const auto now = std::chrono::steady_clock::now();
    const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(1000.0 / fps));
    if (next_dispatch_.time_since_epoch().count() == 0)
    {
        next_dispatch_ = now + interval;
        return true;
    }
    if (now >= next_dispatch_)
    {
        next_dispatch_ += interval;
        if (next_dispatch_ < now)
            next_dispatch_ = now + interval;
        return true;
    }
    return false;
}

void MFCapture::DecodeWorkerLoop()
{
    sched_boost::LiveThreadBoost threadBoost;
    capture::GpuJpegDecoder decoder;
    if (!decoder.init())
    {
        std::cerr << u8"[MFCapture] decode worker: GpuJpegDecoder init 失败" << std::endl;
        return;
    }
    cudaStream_t stream = nullptr;
    if (cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess)
        return;

    constexpr int RING = 3;
    std::array<GpuImage, RING> outRing;
    GpuReadyEventPool<RING> evRing;
    size_t ringIdx = 0;

    for (;;)
    {
        const auto scheduling = runtime_config::read();
        threadBoost.update(scheduling->use_mmcss,
                           scheduling->mmcss_task_name.c_str());
        DecodeJob job;
        {
            std::unique_lock<std::mutex> lock(job_mutex_);
            job_cv_.wait(lock, [this] { return !job_queue_.empty() || workers_stop_.load(); });
            if (workers_stop_.load())
                break;
            job = std::move(job_queue_.front());
            job_queue_.pop();
        }

        const size_t slot = ringIdx;
        ringIdx = (ringIdx + 1) % RING;
        GpuImage& dst = outRing[slot];
        const bool decoded = decoder.decodeCropped(job.jpeg.data(), job.jpeg.size(),
                                                   out_side_, out_height_, dst, stream);
        if (!decoded)
        {
            // 缓冲同样要回池, 否则解码失败会持续泄漏分配。
            std::lock_guard<std::mutex> lock(job_mutex_);
            if (job_free_buffers_.size() < static_cast<size_t>(MAX_JOB_QUEUE) + DECODE_WORKERS)
                job_free_buffers_.push_back(std::move(job.jpeg));
            continue;
        }

        auto event = evRing.record(stream);
        if (!event && cudaStreamSynchronize(stream) != cudaSuccess)
        {
            std::lock_guard<std::mutex> lock(job_mutex_);
            if (job_free_buffers_.size() < static_cast<size_t>(MAX_JOB_QUEUE) + DECODE_WORKERS)
                job_free_buffers_.push_back(std::move(job.jpeg));
            continue;
        }
        GpuImage out = dst;
        out.setReadyEvent(std::move(event));
        EnqueueGpuOrdered(std::move(out), job.seq, job.capture_ns);

        // JPEG 缓冲已经用完, 回回收池给读循环复用
        {
            std::lock_guard<std::mutex> lock(job_mutex_);
            if (job_free_buffers_.size() < static_cast<size_t>(MAX_JOB_QUEUE) + DECODE_WORKERS)
                job_free_buffers_.push_back(std::move(job.jpeg));
        }
    }

    cudaStreamSynchronize(stream);
    cudaStreamDestroy(stream);
}

bool MFCapture::EnqueueGpuOrdered(GpuImage&& frame, uint64_t seq, int64_t capture_ns)
{
    if (frame.empty())
        return false;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (seq <= enqueued_seq_.load(std::memory_order_relaxed))
            return false;
        enqueued_seq_.store(seq, std::memory_order_relaxed);
        // nvJPEG 可以乱序完成，只发布目前完成的最新帧，不等待旧 worker。
        while (static_cast<int>(gpu_frame_queue_.size()) >= MAX_QUEUE_SIZE)
            gpu_frame_queue_.pop();
        gpu_frame_queue_.push({std::move(frame), capture_ns});
    }
    frame_cv_.notify_one();
    return true;
}

void MFCapture::ResolveRoi(int width, int height, int& left, int& top, int& roiW, int& roiH) const
{
    const auto region = capture::outputRegion(width, height, out_side_, out_height_, crop_enabled_);
    left = region.left; top = region.top;
    roiW = region.width; roiH = region.height;
}

GpuImage& MFCapture::nextOutSlot()
{
    current_out_idx_ = out_pool_idx_;
    GpuImage& slot = out_pool_[out_pool_idx_];
    out_pool_idx_ = (out_pool_idx_ + 1) % OUT_POOL_SIZE;
    return slot;
}

GpuImage MFCapture::ResizeToOut(const GpuImage& src)
{
    if (src.empty())
        return GpuImage();
    GpuImage& slot = nextOutSlot();
    if (!slot.create(out_height_, out_side_, 3))
        return GpuImage();
    launch_resize_bgr_u8_bilinear(src.data(), src.step(), src.cols(), src.rows(),
                                  slot.data(), slot.step(), out_side_, out_height_, gpu_stream_);
    return slot;
}

cv::Mat MFCapture::FinalizeCpu(cv::Mat bgr)
{
    if (bgr.empty())
        return cv::Mat();
    if (bgr.cols == out_side_ && bgr.rows == out_height_)
        return std::move(bgr);

    if (crop_enabled_ && bgr.cols >= out_side_ && bgr.rows >= out_height_)
    {
        const int left = (bgr.cols - out_side_) / 2;
        const int top = (bgr.rows - out_height_) / 2;
        return bgr(cv::Rect(left, top, out_side_, out_height_)).clone();
    }

    cv::Mat out;
    cv::resize(bgr, out, cv::Size(out_side_, out_height_));
    return out;
}

bool MFCapture::PushNv12Gpu(const uint8_t* data, int width, int height, int stride, capture::Nv12ColorSpec color)
{
    if (!gpu_stream_ || !data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width;

    int left, top, roiW, roiH;
    ResolveRoi(width, height, left, top, roiW, roiH);

    // EnqueueProcessJob packs the cropped Y and UV planes into adjacent rows.
    // Upload that buffer once, then point NPP's UV plane into the same allocation.
    // Keep the strided fallback for frames that were not packed by the reader.
    const bool packed = left == 0 && top == 0 && stride == roiW
                     && width == roiW && height == roiH;
    const Npp8u* pSrc[2]{};
    if (packed)
    {
        if (!scratch_a_.upload(data, roiH + roiH / 2, roiW, 1, stride, gpu_stream_))
            return false;
        pSrc[0] = scratch_a_.data();
        pSrc[1] = scratch_a_.data() + static_cast<size_t>(roiH) * scratch_a_.step();
    }
    else
    {
        if (!scratch_a_.upload(data + static_cast<size_t>(top) * stride + left,
                               roiH, roiW, 1, stride, gpu_stream_))
            return false;
        const uint8_t* uvBase = data + static_cast<size_t>(stride) * height;
        if (!scratch_b_.upload(uvBase + static_cast<size_t>(top / 2) * stride + left,
                               roiH / 2, roiW, 1, stride, gpu_stream_))
            return false;
        pSrc[0] = scratch_a_.data();
        pSrc[1] = scratch_b_.data();
    }
    NppiSize roi = { roiW, roiH };
    const bool direct = crop_enabled_ && roiW == out_side_ && roiH == out_height_;
    GpuImage& dst = direct ? nextOutSlot() : scratch_full_;
    if (!dst.create(roiH, roiW, 3))
        return false;
    if (color.matrix != capture::Nv12ColorMatrix::Legacy) {
        launch_nv12_to_bgr_color_u8(pSrc[0], scratch_a_.step(), pSrc[1],
            packed ? scratch_a_.step() : scratch_b_.step(), dst.data(), dst.step(), roiW, roiH, color, gpu_stream_);
        if (cudaGetLastError() != cudaSuccess) return false;
    }
    else if (nppiNV12ToBGR_8u_P2C3R_Ctx(pSrc, static_cast<int>(scratch_a_.step()),
                                   dst.data(), static_cast<int>(dst.step()),
                                   roi, npp_ctx_) != NPP_SUCCESS)
        return false;

    GpuImage out = direct ? dst : ResizeToOut(scratch_full_);
    if (out.empty())
        return false;
    auto event = out_events_.record(gpu_stream_);
    if (!event && cudaStreamSynchronize(gpu_stream_) != cudaSuccess) return false;
    out.setReadyEvent(std::move(event));
    EnqueueGpu(std::move(out));
    return true;
}

bool MFCapture::PushYuy2Gpu(const uint8_t* data, int width, int height, int stride)
{
    if (!gpu_stream_ || !data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width * 2;

    int left, top, roiW, roiH;
    ResolveRoi(width, height, left, top, roiW, roiH);

    if (!scratch_a_.upload(data + static_cast<size_t>(top) * stride + static_cast<size_t>(left) * 2,
                           roiH, roiW, 2, stride, gpu_stream_))
        return false;

    NppiSize roi = { roiW, roiH };
    const bool direct = crop_enabled_ && roiW == out_side_ && roiH == out_height_;
    GpuImage& dst = direct ? nextOutSlot() : scratch_full_;
    if (!dst.create(roiH, roiW, 3))
        return false;
    if (nppiYCbCr422ToBGR_8u_C2C3R_Ctx(scratch_a_.data(), static_cast<int>(scratch_a_.step()),
                                       dst.data(), static_cast<int>(dst.step()),
                                       roi, npp_ctx_) != NPP_SUCCESS)
        return false;

    GpuImage out = direct ? dst : ResizeToOut(scratch_full_);
    if (out.empty())
        return false;
    auto event = out_events_.record(gpu_stream_);
    if (!event && cudaStreamSynchronize(gpu_stream_) != cudaSuccess) return false;
    out.setReadyEvent(std::move(event));
    EnqueueGpu(std::move(out));
    return true;
}

bool MFCapture::PushRgb32Gpu(const uint8_t* data, int width, int height, int stride)
{
    if (!gpu_stream_ || !data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width * 4;

    int left, top, roiW, roiH;
    ResolveRoi(width, height, left, top, roiW, roiH);

    if (!scratch_a_.upload(data + static_cast<size_t>(top) * stride + static_cast<size_t>(left) * 4,
                           roiH, roiW, 4, stride, gpu_stream_))
        return false;

    const bool direct = crop_enabled_ && roiW == out_side_ && roiH == out_height_;
    GpuImage& dst = direct ? nextOutSlot() : scratch_full_;
    if (!dst.create(roiH, roiW, 3))
        return false;
    launch_bgra_to_bgr_u8(scratch_a_.data(), scratch_a_.step(), dst.data(), dst.step(),
                          roiW, roiH, gpu_stream_);

    GpuImage out = direct ? dst : ResizeToOut(scratch_full_);
    if (out.empty())
        return false;
    auto event = out_events_.record(gpu_stream_);
    if (!event && cudaStreamSynchronize(gpu_stream_) != cudaSuccess) return false;
    out.setReadyEvent(std::move(event));
    EnqueueGpu(std::move(out));
    return true;
}

bool MFCapture::PushMjpgGpu(const uint8_t* data, size_t size)
{
    if (!gpu_decoder_ || !gpu_stream_ || !data || size == 0)
        return false;

    if (pinned_jpeg_capacity_ < size)
    {
        if (pinned_jpeg_buffer_)
            cudaFreeHost(pinned_jpeg_buffer_);
        pinned_jpeg_buffer_ = nullptr;
        pinned_jpeg_capacity_ = 0;

        const size_t want = std::max<size_t>(size, 256 * 1024);
        if (cudaHostAlloc(reinterpret_cast<void**>(&pinned_jpeg_buffer_), want, cudaHostAllocDefault) == cudaSuccess)
            pinned_jpeg_capacity_ = want;
    }

    const uint8_t* decodeSrc = data;
    if (pinned_jpeg_buffer_ && pinned_jpeg_capacity_ >= size)
    {
        std::memcpy(pinned_jpeg_buffer_, data, size);
        decodeSrc = pinned_jpeg_buffer_;
    }

    GpuImage out;
    if (crop_enabled_)
    {
        GpuImage& slot = nextOutSlot();
        if (gpu_decoder_->decodeCropped(decodeSrc, size, out_side_, out_height_, slot, gpu_stream_))
            out = slot;
    }

    if (out.empty())
    {
        if (!gpu_decoder_->decode(decodeSrc, size, scratch_full_, gpu_stream_))
            return false;
        if (crop_enabled_ && scratch_full_.cols() >= out_side_ && scratch_full_.rows() >= out_height_)
        {
            const int left = (scratch_full_.cols() - out_side_) / 2;
            const int top = (scratch_full_.rows() - out_height_) / 2;
            out = ResizeToOut(scratch_full_.subRect(left, top, out_side_, out_height_));
        }
        else
        {
            out = ResizeToOut(scratch_full_);
        }
    }

    if (out.empty())
        return false;

    auto event = out_events_.record(gpu_stream_);
    if (!event && cudaStreamSynchronize(gpu_stream_) != cudaSuccess) return false;
    out.setReadyEvent(std::move(event));
    EnqueueGpu(std::move(out));
    return true;
}

bool MFCapture::PushNv12Cpu(const uint8_t* data, int width, int height, int stride, capture::Nv12ColorSpec color)
{
    if (!data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width;

    cv::Mat nv12(height + height / 2, width, CV_8UC1, const_cast<uint8_t*>(data), static_cast<size_t>(stride));
    cv::Mat bgr;
    if (color.matrix == capture::Nv12ColorMatrix::Legacy)
        cv::cvtColor(nv12, bgr, cv::COLOR_YUV2BGR_NV12);
    else {
        bgr.create(height, width, CV_8UC3);
        for (int y=0; y<height; ++y) {
            const auto* yy = data+size_t(y)*stride;
            const auto* uv = data+size_t(height+y/2)*stride;
            auto* dst = bgr.ptr<uint8_t>(y);
            for (int x=0; x<width; ++x) {
                const auto pixel = capture::nv12ToBgr(yy[x],uv[x&~1],uv[(x&~1)+1],color);
                dst[x*3]=pixel.b; dst[x*3+1]=pixel.g; dst[x*3+2]=pixel.r;
            }
        }
    }
    cv::Mat out = FinalizeCpu(bgr);
    if (out.empty())
        return false;
    EnqueueCpu(std::move(out));
    return true;
}

bool MFCapture::PushYuy2Cpu(const uint8_t* data, int width, int height, int stride)
{
    if (!data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width * 2;

    cv::Mat yuy2(height, width, CV_8UC2, const_cast<uint8_t*>(data), static_cast<size_t>(stride));
    cv::Mat bgr;
    cv::cvtColor(yuy2, bgr, cv::COLOR_YUV2BGR_YUY2);
    cv::Mat out = FinalizeCpu(bgr);
    if (out.empty())
        return false;
    EnqueueCpu(std::move(out));
    return true;
}

bool MFCapture::PushRgb32Cpu(const uint8_t* data, int width, int height, int stride)
{
    if (!data || width <= 0 || height <= 0)
        return false;
    if (stride <= 0)
        stride = width * 4;

    cv::Mat bgra(height, width, CV_8UC4, const_cast<uint8_t*>(data), static_cast<size_t>(stride));
    cv::Mat bgr;
    cv::cvtColor(bgra, bgr, cv::COLOR_BGRA2BGR);
    cv::Mat out = FinalizeCpu(bgr);
    if (out.empty())
        return false;
    EnqueueCpu(std::move(out));
    return true;
}

bool MFCapture::PushMjpgCpu(const uint8_t* data, size_t size)
{
    if (!data || size == 0)
        return false;

    cv::Mat raw(1, static_cast<int>(size), CV_8UC1, const_cast<uint8_t*>(data));
    cv::Mat bgr = cv::imdecode(raw, cv::IMREAD_COLOR);
    if (bgr.empty())
        return false;
    optic_luma_.offer(bgr,process_capture_ns_);
    cv::Mat out = FinalizeCpu(bgr);
    if (out.empty())
        return false;
    EnqueueCpu(std::move(out));
    return true;
}
