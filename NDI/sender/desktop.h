#pragma once
#include "sender.h"
#include "diagnostics.h"
#include "cpu_uyvy.h"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <ShellScalingApi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <sstream>

namespace sender {
using Microsoft::WRL::ComPtr;
struct Monitor {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    DXGI_OUTPUT_DESC desc{};
    DXGI_ADAPTER_DESC1 gpu{};
};
inline std::vector<Monitor> monitors() {
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    std::vector<Monitor> result;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        auto hr = factory->EnumAdapters1(a, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check(hr, "EnumAdapters1");
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            hr = adapter->EnumOutputs(o, &output);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            check(hr, "EnumOutputs");
            Monitor monitor; monitor.adapter = adapter;
            check(adapter->GetDesc1(&monitor.gpu), "Adapter description");
            check(output->GetDesc(&monitor.desc), "Output description");
            if (!monitor.desc.AttachedToDesktop) continue;
            check(output.As(&monitor.output), "IDXGIOutput1");
            result.push_back(std::move(monitor));
        }
    }
    return result;
}
// NDI chooses its YUV matrix from the transmitted dimensions, including ROI.
// https://docs.ndi.video/all/developing-with-ndi/sdk/frame-types
inline std::array<float, 3> luma(int width, int height) {
    if (width > 1920 || height > 1080) return {0.2627f, 0.6780f, 0.0593f};
    if (width > 720 || height > 576) return {0.2126f, 0.7152f, 0.0722f};
    return {0.2990f, 0.5870f, 0.1140f};
}
class GpuUyvy {
public:
    GpuUyvy(ID3D11Device* device, int width, int height, DXGI_FORMAT sourceFormat) : width_(width), height_(height) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width; desc.Height = height; desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = 1; desc.Format = sourceFormat;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check(device->CreateTexture2D(&desc, nullptr, &roi_), "Create RGB ROI");
        check(device->CreateShaderResourceView(roi_.Get(), nullptr, &source_), "Create RGB view");
        desc.Width = width / 2; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        check(device->CreateTexture2D(&desc, nullptr, &packed_), "Create GPU UYVY");
        check(device->CreateUnorderedAccessView(packed_.Get(), nullptr, &destination_), "Create UYVY view");
        constexpr char shader[] = R"(
Texture2D<float4> source : register(t0);
RWTexture2D<float4> destination : register(u0);
cbuffer Matrix : register(b0) { float4 coefficients; };
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h; destination.GetDimensions(w,h); if(id.x>=w || id.y>=h) return;
    float3 a=source.Load(int3(id.x*2,id.y,0)).rgb;
    float3 b=source.Load(int3(id.x*2+1,id.y,0)).rgb;
    float ya=dot(a,coefficients.rgb), yb=dot(b,coefficients.rgb);
    float3 average=(a+b)*0.5; float y=(ya+yb)*0.5;
    float u=128.0+112.0*(average.b-y)/(1.0-coefficients.b);
    float v=128.0+112.0*(average.r-y)/(1.0-coefficients.r);
    destination[id.xy]=float4(u,16.0+219.0*ya,v,16.0+219.0*yb)/255.0;
})";
        ComPtr<ID3DBlob> code, errors;
        check(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors), "Compile UYVY shader");
        check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader_), "Create UYVY shader");
        const auto rgb = luma(width, height);
        const float matrix[]{rgb[0], rgb[1], rgb[2], 0};
        D3D11_BUFFER_DESC constants{};
        constants.ByteWidth = sizeof(matrix); constants.Usage = D3D11_USAGE_IMMUTABLE; constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA data{matrix, 0, 0};
        check(device->CreateBuffer(&constants, &data, &matrix_), "Create YUV matrix");
    }
    void copy(ID3D11DeviceContext* context, ID3D11Texture2D* desktop, const D3D11_BOX& roi, ID3D11Texture2D* staging) {
        context->CopySubresourceRegion(roi_.Get(), 0, 0, 0, 0, desktop, 0, &roi);
        convert(context,source_.Get(),staging);
    }
    // The acquisition device already cropped the shared image. Avoid a second
    // ROI copy when converting it on the independent readback device.
    void convert(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11Texture2D* staging) {
        auto* dest = destination_.Get(); auto* matrix = matrix_.Get();
        context->CSSetShader(shader_.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, &matrix);
        context->CSSetShaderResources(0, 1, &source);
        context->CSSetUnorderedAccessViews(0, 1, &dest, nullptr);
        context->Dispatch((width_/2+15)/16, (height_+15)/16, 1);
        ID3D11ShaderResourceView* emptySource = nullptr; ID3D11UnorderedAccessView* emptyDest = nullptr;
        context->CSSetShaderResources(0, 1, &emptySource);
        context->CSSetUnorderedAccessViews(0, 1, &emptyDest, nullptr);
        context->CopyResource(staging, packed_.Get());
    }
private:
    int width_, height_;
    ComPtr<ID3D11Texture2D> roi_, packed_;
    ComPtr<ID3D11ShaderResourceView> source_;
    ComPtr<ID3D11UnorderedAccessView> destination_;
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11Buffer> matrix_;
};
// Small, unnamed shared ROI; no full-display sharing or CPU-side pixel copy.
// Key 0 belongs to acquisition, key 1 to readback. Each context remains owned
// by one worker, and keyed mutexes order cross-device GPU access.
class SharedRoi {
public:
    SharedRoi(ID3D11Device* producer,ID3D11Device* consumer,int width,int height,DXGI_FORMAT format,bool shaderView) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=width; desc.Height=height; desc.MipLevels=desc.ArraySize=1;
        desc.Format=format; desc.SampleDesc.Count=1;
        desc.BindFlags=shaderView?D3D11_BIND_SHADER_RESOURCE:0;
        desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        check(producer->CreateTexture2D(&desc,nullptr,&writeTexture),"Create shared ROI");
        ComPtr<IDXGIResource1> resource; check(writeTexture.As(&resource),"Shared ROI resource");
        HANDLE handle=nullptr;
        check(resource->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,nullptr,&handle),"Create ROI handle");
        struct Close { HANDLE value; ~Close() { CloseHandle(value); } } close{handle};
        ComPtr<ID3D11Device1> newer; check(consumer->QueryInterface(IID_PPV_ARGS(&newer)),"Readback device1");
        check(newer->OpenSharedResource1(handle,IID_PPV_ARGS(&readTexture)),"Open shared ROI");
        check(writeTexture.As(&writeMutex),"Acquisition ROI mutex");
        check(readTexture.As(&readMutex),"Readback ROI mutex");
        if(shaderView) check(consumer->CreateShaderResourceView(readTexture.Get(),nullptr,&view),"Shared ROI view");
    }
    static bool acquire(IDXGIKeyedMutex* mutex,UINT64 key,DWORD timeout) {
        const auto result=mutex->AcquireSync(key,timeout);
        if(result==WAIT_TIMEOUT) return false;
        if(result==WAIT_ABANDONED) throw std::runtime_error("Shared ROI mutex abandoned; recreate capture");
        check(result,"Acquire shared ROI"); return true;
    }
    ComPtr<ID3D11Texture2D> writeTexture,readTexture;
    ComPtr<IDXGIKeyedMutex> writeMutex,readMutex;
    ComPtr<ID3D11ShaderResourceView> view;
};
struct CaptureStats {
    std::atomic<uint64_t> frames{0}, acquired{0}, skipped{0}, updates{0}, merged{0}, timeouts{0}, busy{0}, gpuSamples{0}, capacityWaits{0}, roiGpuSamples{0};
    std::atomic<double> readbackMs{0}, readbackMax{0}, gpuMs{0}, mapMs{0}, copyMs{0}, convertMs{0}, releaseMs{0}, acquireMs{0}, enqueueMs{0}, sourceAgeMs{0}, sourceGapMs{0};
    std::atomic<double> roiGpuMs{0};
};
class Desktop {
    friend class ReadbackWakeVerifier;
public:
    Desktop(const Options& opts, CaptureStats& stats, const Report& report, Diagnostics& diagnostic, uint64_t epoch)
        : stats_(stats), diagnostic_(diagnostic), epoch_(epoch), pollingReadback_(opts.pollingReadback),
          splitDevices_(opts.splitCapture&&!opts.legacyCapture&&!opts.serialCapture),
           directReadback_(!opts.splitCapture&&!opts.legacyCapture&&!opts.serialCapture), cpuUyvy_(opts.uyvy&&!opts.gpuUyvy),
           traceStages_(opts.traceStages), traceGpuAll_(opts.traceGpuAll), acquireOnly_(opts.acquireOnly) {
        PROCESS_DPI_AWARENESS processDpi=PROCESS_DPI_UNAWARE;
        const auto dpiResult=GetProcessDpiAwareness(nullptr,&processDpi);
        const auto threadDpi=GetThreadDpiAwarenessContext();
        report("DPI: process="+std::to_string(SUCCEEDED(dpiResult)?int(processDpi):-1)+
            " thread="+std::to_string(int(GetAwarenessFromDpiAwarenessContext(threadDpi)))+
            " per_monitor_v2="+std::to_string(bool(AreDpiAwarenessContextsEqual(threadDpi,DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))));
        if(SUCCEEDED(dpiResult)&&processDpi!=PROCESS_PER_MONITOR_DPI_AWARE)
            report("WARNING: process DPI is not per-monitor aware; DuplicateOutput1 can fail. Check the EXE manifest and Windows compatibility DPI overrides.");
        auto displays = monitors();
        for(size_t i=0;i<displays.size();++i) {
            DEVMODEW mode{}; mode.dmSize=sizeof(mode);
            if(EnumDisplaySettingsW(displays[i].desc.DeviceName,ENUM_CURRENT_SETTINGS,&mode))
                report("Display "+std::to_string(i)+": "+std::to_string(mode.dmPelsWidth)+"x"+std::to_string(mode.dmPelsHeight)+
                    " refresh_hz="+std::to_string(mode.dmDisplayFrequency)+" adapter_luid="+
                    std::to_string(displays[i].gpu.AdapterLuid.HighPart)+":"+std::to_string(displays[i].gpu.AdapterLuid.LowPart));
        }
        if (opts.monitor >= int(displays.size())) throw std::runtime_error("Monitor unavailable; use --list");
        const auto& monitor = displays[opts.monitor];
        if (monitor.desc.Rotation != DXGI_MODE_ROTATION_IDENTITY && monitor.desc.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
            throw std::runtime_error("Rotated monitors are unsupported");
        D3D_FEATURE_LEVEL level{};
        check(D3D11CreateDevice(monitor.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device_, &level, &context_), "D3D11CreateDevice");
        captureDevice_=device_; captureContext_=context_;
        // Preserve an SDR game's native RGBA back buffer rather than ask DXGI
        // to convert the whole monitor to BGRA before cropping a small ROI.
        ComPtr<IDXGIOutput5> output5;
        constexpr DXGI_FORMAT formats[]{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};
        auto nativeResult = monitor.output.As(&output5);
        const auto interfaceReport=[&](const char* stage,HRESULT result) {
            std::ostringstream line; line<<"DXGI interface: "<<stage<<" hr=0x"<<std::hex<<static_cast<unsigned long>(result);
            report(line.str());
        };
        interfaceReport("QueryInterface IDXGIOutput5",nativeResult);
        if (SUCCEEDED(nativeResult)) {
            nativeResult = output5->DuplicateOutput1(device_.Get(), 0, UINT(std::size(formats)), formats, &duplication_);
            interfaceReport("DuplicateOutput1 BGRA8/RGBA8",nativeResult);
        }
        if (nativeResult == DXGI_ERROR_UNSUPPORTED && output5) {
            duplication_.Reset(); nativeResult = output5->DuplicateOutput1(device_.Get(), 0, 1, formats, &duplication_);
            interfaceReport("DuplicateOutput1 BGRA8",nativeResult);
        }
        if (SUCCEEDED(nativeResult)) {
            DXGI_OUTDUPL_DESC nativeDesc{}; duplication_->GetDesc(&nativeDesc);
            if (nativeDesc.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && nativeDesc.ModeDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) {
                report("DXGI interface: native creation succeeded but returned unsupported format="+std::to_string(nativeDesc.ModeDesc.Format));
                nativeResult = DXGI_ERROR_UNSUPPORTED;
            }
        }
        const bool native = SUCCEEDED(nativeResult);
        if (!native) {
            duplication_.Reset(); const auto legacyResult=monitor.output->DuplicateOutput(device_.Get(), &duplication_);
            interfaceReport("DuplicateOutput fallback",legacyResult); check(legacyResult, "DuplicateOutput");
        }
        DXGI_OUTDUPL_DESC desc{}; duplication_->GetDesc(&desc);
        const auto format = desc.ModeDesc.Format;
        sourceFormat_=format;
        if (format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM) throw std::runtime_error("Select an SDR BGRA8/RGBA8 display");
        width_ = opts.side ? std::min<int>(opts.side, std::min(desc.ModeDesc.Width, desc.ModeDesc.Height)) : desc.ModeDesc.Width;
        height_ = opts.side ? width_ : desc.ModeDesc.Height; width_ &= ~1;
        stride_ = width_ * (opts.uyvy ? 2 : 4);
        if (width_ < 2 || height_ < 2) throw std::runtime_error("Invalid capture size");
        x_ = (desc.ModeDesc.Width-width_)/2; y_ = (desc.ModeDesc.Height-height_)/2;
        if(splitDevices_) {
            device_.Reset(); context_.Reset();
            check(D3D11CreateDevice(monitor.adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device_,&level,&context_),"Create independent readback device");
        }
        if (opts.uyvy&&opts.gpuUyvy) {
            if (level < D3D_FEATURE_LEVEL_11_0) throw std::runtime_error("UYVY requires feature level 11; choose DXGI RGB");
            converter_ = std::make_unique<GpuUyvy>(splitDevices_?captureDevice_.Get():device_.Get(), width_, height_, format);
        }
        if(cpuUyvy_) cpuConverter_=std::make_unique<CpuUyvy>(width_,height_,format==DXGI_FORMAT_R8G8B8A8_UNORM,luma(width_,height_));
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = converter_ ? width_/2 : width_; texture.Height = height_;
        texture.MipLevels = texture.ArraySize = 1; texture.SampleDesc.Count = 1;
        texture.Format = converter_ ? DXGI_FORMAT_R8G8B8A8_UNORM : format;
        texture.Usage = D3D11_USAGE_STAGING; texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& slot : staging_) {
            if(splitDevices_) slot.shared=std::make_unique<SharedRoi>(captureDevice_.Get(),device_.Get(),
                converter_?width_/2:width_,height_,converter_?DXGI_FORMAT_R8G8B8A8_UNORM:format,false);
            check(device_->CreateTexture2D(&texture, nullptr, &slot.texture), "Create staging ROI");
            D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP, 0};
            if (SUCCEEDED(device_->CreateQuery(&query, &slot.gpuBegin)) && SUCCEEDED(device_->CreateQuery(&query, &slot.gpuEnd))) {
                query.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
                device_->CreateQuery(&query, &slot.gpuInterval);
            }
            if (!slot.gpuInterval) { slot.gpuBegin.Reset(); slot.gpuEnd.Reset(); }
            if(splitDevices_) {
                query.Query=D3D11_QUERY_TIMESTAMP;
                if(SUCCEEDED(captureDevice_->CreateQuery(&query,&slot.roiBegin))&&SUCCEEDED(captureDevice_->CreateQuery(&query,&slot.roiEnd))) {
                    query.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;
                    captureDevice_->CreateQuery(&query,&slot.roiInterval);
                }
                if(!slot.roiInterval) {slot.roiBegin.Reset(); slot.roiEnd.Reset();}
            }
        }
        for (auto& buffer : pool_) {
            buffer = std::make_shared<Pixels>(); buffer->width = width_; buffer->height = height_; buffer->stride = stride_;
            buffer->format = opts.uyvy ? NDIlib_FourCC_video_type_UYVY : (format == DXGI_FORMAT_R8G8B8A8_UNORM ? NDIlib_FourCC_video_type_RGBX : NDIlib_FourCC_video_type_BGRX);
            buffer->bytes.resize(size_t(stride_)*height_);
        }
        submitted_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        available_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!submitted_ || !available_) {
            if (submitted_) CloseHandle(submitted_);
            if (available_) CloseHandle(available_);
            throw std::runtime_error("Cannot create readback events");
        }
        ComPtr<ID3D11Device5> newer;
        if (SUCCEEDED(device_.As(&newer)) && SUCCEEDED(context_.As(&context4_)) &&
            SUCCEEDED(newer->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
            completion_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!completion_) {
                CloseHandle(submitted_); CloseHandle(available_);
                throw std::runtime_error("Cannot create GPU completion event");
            }
        } else { fence_.Reset(); context4_.Reset(); }
        DEVMODEW mode{}; mode.dmSize = sizeof(mode); EnumDisplaySettingsW(monitor.desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode);
        const int length = int(wcslen(monitor.gpu.Description));
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, monitor.gpu.Description, length, nullptr, 0, nullptr, nullptr);
        std::string gpuName(bytes, '\0');
        WideCharToMultiByte(CP_UTF8, 0, monitor.gpu.Description, length, gpuName.data(), bytes, nullptr, nullptr);
        std::ostringstream hardware;
        hardware << " vendor=0x" << std::hex << monitor.gpu.VendorId << " device=0x" << monitor.gpu.DeviceId
            << " native_hr=0x" << static_cast<unsigned long>(nativeResult);
        report("DXGI " + std::string(opts.uyvy ? (cpuUyvy_?"CPU SSE2 UYVY":"GPU UYVY") : "RGB") + " ROI=" + std::to_string(width_) + "x" + std::to_string(height_) +
            " display=" + std::to_string(mode.dmDisplayFrequency) + "Hz GPU=" + gpuName + " readback=" +
            (fence_ ? (pollingReadback_ ? "legacy fence + polling Map" : "fence then finalize Map") : "nonblocking Map + high resolution timer")+
            " API="+(native ? "DuplicateOutput1" : "DuplicateOutput")+" source="+(format == DXGI_FORMAT_R8G8B8A8_UNORM ? "RGBA8" : "BGRA8")+hardware.str()+
            " output="+std::to_string(desc.ModeDesc.Width)+"x"+std::to_string(desc.ModeDesc.Height)+
            " refresh="+std::to_string(desc.ModeDesc.RefreshRate.Numerator)+"/"+std::to_string(desc.ModeDesc.RefreshRate.Denominator)+
            " pipeline="+(splitDevices_?"independent devices; DXGI wait=4ms; shared ROI; GPU timing=readback copy":
                directReadback_?"single device; direct staging ROI; adaptive DXGI wait; CPU conversion outside API lock":"legacy shared context; DXGI polling")+
            " epoch="+std::to_string(epoch_));
        diagnostic_.record("capture_setup",epoch_,0,Clock::now(),{{"source_format",double(format)},
            {"ndi_fourcc",double(pool_[0]->format)},{"display_width",double(desc.ModeDesc.Width)},{"display_height",double(desc.ModeDesc.Height)},
            {"roi_width",double(width_)},{"roi_height",double(height_)},{"roi_x",double(x_)},{"roi_y",double(y_)},
            {"transfer_bytes",acquireOnly_?0:double(width_*height_*(converter_?2:4))},{"output_bytes",acquireOnly_?0:double(stride_*height_)},
            {"duplicate_output1",double(native)},{"refresh_n",double(desc.ModeDesc.RefreshRate.Numerator)},
            {"refresh_d",double(desc.ModeDesc.RefreshRate.Denominator)},{"gpu_conversion",double(bool(converter_))},
            {"cpu_conversion",double(cpuUyvy_&&!acquireOnly_)},{"roi_gpu_timing",double(bool(staging_[0].roiInterval))},
            {"split_devices",double(splitDevices_)},{"direct_readback",double(directReadback_)}});
    }
    ~Desktop() {
        for(auto& slot:staging_) collectRoiTiming(slot);
        for (const auto& slot : staging_) if (slot.pending)
            diagnostic_.record("discard_staging", epoch_, slot.sequence, Clock::now());
        if (held_) duplication_->ReleaseFrame();
        if (completion_) CloseHandle(completion_);
        if (submitted_) CloseHandle(submitted_);
        if (available_) CloseHandle(available_);
    }
    bool capture(UINT timeout = 4) {
        // The direct path keeps all DXGI/immediate-context calls synchronized,
        // while the reader's CPU work releases this lock. Two-device capture
        // retains its independent DXGI wait for diagnostic comparison.
        const auto entry = Clock::now();
        std::unique_lock lock(pipelineMutex_);
        Slot* free = nullptr;
        for (auto& slot : staging_) if (!slot.pending) {
            free = &slot; break;
        }
        const double lockMs = std::chrono::duration<double,std::milli>(Clock::now()-entry).count();
        if (!free) { ++stats_.busy; diagnostic_.record("staging_full",epoch_,0,entry); return false; }
        collectRoiTiming(*free);
        if(splitDevices_) lock.unlock();
        // Release immediately before Acquire: avoid desktop copies while idle.
        // https://learn.microsoft.com/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-releaseframe
        const auto begin = Clock::now();
        double releaseMs = 0;
        if (held_) {
            const auto releaseStart = Clock::now();
            held_ = false; check(duplication_->ReleaseFrame(), "ReleaseFrame");
            releaseMs = std::chrono::duration<double,std::milli>(Clock::now()-releaseStart).count();
            stats_.releaseMs.fetch_add(releaseMs);
            if(traceStages_) diagnostic_.record("dxgi_release",epoch_,sequence_,releaseStart,{{"call_ms",releaseMs}});
        }
        DXGI_OUTDUPL_FRAME_INFO info{}; ComPtr<IDXGIResource> resource;
        const auto acquireStart = Clock::now();
        const auto acquireQpc=traceStages_?qpcNow():0;
        const auto cyclesBefore=traceStages_?threadCycles():0;
        const auto hr = duplication_->AcquireNextFrame(timeout, &info, &resource);
        const auto acquireEnd=Clock::now();
        const auto acquireEndQpc=traceStages_?qpcNow():0;
        const auto cyclesAfter=traceStages_?threadCycles():0;
        const double callMs = std::chrono::duration<double,std::milli>(acquireEnd-acquireStart).count();
        if(traceStages_) diagnostic_.record("dxgi_acquire",epoch_,sequence_+1,acquireStart,
            {{"timeout_ms",double(timeout)},{"hresult",double(static_cast<unsigned long>(hr))},{"call_ms",callMs},
             {"enter_qpc",double(acquireQpc)},{"exit_qpc",double(acquireEndQpc)},
             {"last_present_qpc",double(info.LastPresentTime.QuadPart)},{"last_mouse_qpc",double(info.LastMouseUpdateTime.QuadPart)},
             {"accumulated",double(info.AccumulatedFrames)},{"lock_ms",lockMs},
             {"cpu_cycles",cyclesBefore&&cyclesAfter>=cyclesBefore?double(cyclesAfter-cyclesBefore):-1}});
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { ++stats_.timeouts;
            diagnostic_.record("acquire_timeout",epoch_,0,entry,{{"lock_ms",lockMs},{"call_ms",callMs},{"release_ms",releaseMs}}); return false; }
        if (FAILED(hr)) diagnostic_.record("acquire_error",epoch_,0,entry,{{"hresult",double(static_cast<unsigned long>(hr))}});
        check(hr, "AcquireNextFrame"); held_ = true;
        if (!info.LastPresentTime.QuadPart && sequence_) { diagnostic_.record("cursor_only",epoch_,0,entry); return false; }
        free->captured = Clock::now();
        stats_.acquireMs.fetch_add(std::chrono::duration<double,std::milli>(free->captured-begin).count());
        stats_.updates.fetch_add(info.AccumulatedFrames);
        if (info.AccumulatedFrames > 1) stats_.merged.fetch_add(info.AccumulatedFrames-1);
        LARGE_INTEGER qpc, frequency; QueryPerformanceCounter(&qpc); QueryPerformanceFrequency(&frequency);
        double sourceAge = -1, sourceGap = -1;
        if (info.LastPresentTime.QuadPart) {
            sourceAge = std::max(0.0,1000.0*(qpc.QuadPart-info.LastPresentTime.QuadPart)/frequency.QuadPart);
            stats_.sourceAgeMs.fetch_add(sourceAge);
            if (lastPresent_) { sourceGap = 1000.0*(info.LastPresentTime.QuadPart-lastPresent_)/frequency.QuadPart; stats_.sourceGapMs.fetch_add(sourceGap); }
            lastPresent_ = info.LastPresentTime.QuadPart;
        }
        if(acquireOnly_) {
            ++sequence_; ++stats_.acquired;
            diagnostic_.record("acquire",epoch_,sequence_,entry,{{"lock_ms",lockMs},{"release_ms",releaseMs},{"call_ms",callMs},
                {"capture_ms",diagnostic_.ms(free->captured)},{"enqueue_ms",0},{"source_age_ms",sourceAge},
                {"source_gap_ms",sourceGap},{"accumulated",double(info.AccumulatedFrames)},{"pending",0}});
            return true;
        }
        ComPtr<ID3D11Texture2D> desktop; check(resource.As(&desktop), "Desktop texture");
        D3D11_TEXTURE2D_DESC actual{}; desktop->GetDesc(&actual);
        if(actual.Format!=sourceFormat_) throw std::runtime_error("Desktop source format changed; recreate capture");
        const D3D11_BOX roi{UINT(x_), UINT(y_), 0, UINT(x_+width_), UINT(y_+height_), 1};
        // GPU completion waits remain outside the shared API lock.
        free->timed = free->gpuInterval && (traceGpuAll_ || sequence_%16 == 0);
        const auto copyStart=Clock::now();
        Clock::time_point copyEnd{}, signalEnd{};
        if(splitDevices_) {
            const auto handoff=Clock::now();
            if(!SharedRoi::acquire(free->shared->writeMutex.Get(),0,5)) throw std::runtime_error("Free shared ROI still owned by readback");
            const auto owned=Clock::now();
            free->roiTimed=free->roiInterval&&sequence_%16==0;
            if(free->roiTimed) {captureContext_->Begin(free->roiInterval.Get()); captureContext_->End(free->roiBegin.Get());}
            // The default CPU conversion leaves acquisition with copies only;
            // the optional GPU path hands off already-packed UYVY pixels.
            if(converter_) converter_->copy(captureContext_.Get(),desktop.Get(),roi,free->shared->writeTexture.Get());
            else captureContext_->CopySubresourceRegion(free->shared->writeTexture.Get(),0,0,0,0,desktop.Get(),0,&roi);
            if(free->roiTimed) {captureContext_->End(free->roiEnd.Get()); captureContext_->End(free->roiInterval.Get());}
            check(free->shared->writeMutex->ReleaseSync(1),"Release ROI to readback");
            const auto flush=Clock::now();
            captureContext_->Flush();
            const auto flushed=Clock::now();
            diagnostic_.record("roi_handoff",epoch_,sequence_+1,handoff,{{"owner_wait_ms",std::chrono::duration<double,std::milli>(owned-handoff).count()},
                {"copy_submit_ms",std::chrono::duration<double,std::milli>(flush-owned).count()},
                {"flush_ms",std::chrono::duration<double,std::milli>(flushed-flush).count()},{"gpu_sampled",double(free->roiTimed)}});
            lock.lock();
        } else {
            if (free->timed) { context_->Begin(free->gpuInterval.Get()); context_->End(free->gpuBegin.Get()); }
            if (converter_) converter_->copy(context_.Get(), desktop.Get(), roi, free->texture.Get());
            else context_->CopySubresourceRegion(free->texture.Get(), 0, 0, 0, 0, desktop.Get(), 0, &roi);
            if (free->timed) { context_->End(free->gpuEnd.Get()); context_->End(free->gpuInterval.Get()); }
            copyEnd=Clock::now();
        }
        free->sequence = ++sequence_;
        free->copyQueued=!splitDevices_;
        if (!splitDevices_) {
            if(fence_) check(context4_->Signal(fence_.Get(),sequence_),"Signal GPU fence");
            signalEnd=Clock::now();
            context_->Flush();
            free->readbackSubmitted=Clock::now();
            if(traceStages_) diagnostic_.record("gpu_submit",epoch_,sequence_,copyStart,
                {{"copy_submit_ms",std::chrono::duration<double,std::milli>(copyEnd-copyStart).count()},
                 {"signal_ms",std::chrono::duration<double,std::milli>(signalEnd-copyEnd).count()},
                 {"flush_ms",std::chrono::duration<double,std::milli>(free->readbackSubmitted-signalEnd).count()},
                 {"submitted_qpc",double(qpcNow())},{"gpu_sampled",double(free->timed)}});
        }
        free->pending = true; ++stats_.acquired;
        SetEvent(submitted_);
        stats_.enqueueMs.fetch_add(std::chrono::duration<double,std::milli>(Clock::now()-free->captured).count());
        diagnostic_.record("acquire",epoch_,free->sequence,entry,{{"lock_ms",lockMs},{"release_ms",releaseMs},{"call_ms",callMs},
            {"capture_ms",diagnostic_.ms(free->captured)},{"enqueue_ms",std::chrono::duration<double,std::milli>(Clock::now()-free->captured).count()},
            {"source_age_ms",sourceAge},{"source_gap_ms",sourceGap},{"accumulated",double(info.AccumulatedFrames)},
            {"pending",double(std::count_if(staging_.begin(),staging_.end(),[](const auto& s){return s.pending;}))},{"source_format",double(actual.Format)},
            {"metadata_bytes",double(info.TotalMetadataBufferSize)},{"rects_coalesced",double(info.RectsCoalesced)},
            {"protected_masked",double(info.ProtectedContentMaskedOut)}});
        return true;
    }
    UINT acquisitionTimeout() const {
        if(splitDevices_) return 4;
        if(!directReadback_) return 0;
        std::lock_guard lock(pipelineMutex_);
        // Waiting under the API lock is safe only when no staging frame needs
        // Map/Unmap. Otherwise poll briefly so the reader can make progress.
        return std::any_of(staging_.begin(),staging_.end(),[](const auto& slot){return slot.pending;})?0:4;
    }
    bool hasPending() const {
        std::lock_guard lock(pipelineMutex_);
        for (const auto& slot : staging_) if (slot.pending) return true;
        return false;
    }
    size_t pendingLimit() const { return (splitDevices_||directReadback_)?staging_.size():2; }
    bool hasCapacity() const {
        std::lock_guard lock(pipelineMutex_);
        return size_t(std::count_if(staging_.begin(), staging_.end(), [](const auto& slot) {
            return slot.pending;
        })) < pendingLimit();
    }
    void waitForSlot(HANDLE stop) {
        if (hasCapacity()) return;
        ++stats_.capacityWaits;
        HANDLE events[]{stop, available_};
        const auto begin=Clock::now(); const auto result=WaitForMultipleObjects(2, events, FALSE, 5);
        diagnostic_.record("wait_capacity",epoch_,0,begin,{{"wake",double(result)}});
        if (result == WAIT_FAILED) throw std::runtime_error("Readback slot wait failed");
    }
    void waitForGpu(HANDLE stop) {
        uint64_t oldest = UINT64_MAX;
        {
            std::lock_guard lock(pipelineMutex_);
            for (const auto& slot : staging_) if (slot.pending) {
                // readLatest retries this bounded keyed-mutex handoff itself.
                if(!slot.copyQueued) return;
                oldest = std::min(oldest, slot.sequence);
            }
        }
        if (oldest == UINT64_MAX) {
            HANDLE events[]{stop, submitted_};
            const auto begin=Clock::now(); const auto result=WaitForMultipleObjects(2, events, FALSE, 5);
            diagnostic_.record("wait_submission",epoch_,0,begin,{{"wake",double(result)}});
            if (result == WAIT_FAILED) throw std::runtime_error("Capture submission wait failed");
            return;
        }
        if (fence_) {
            const auto completedBefore=fence_->GetCompletedValue();
            if (completedBefore >= oldest) {
                // Completion can race readLatest(). Retry immediately when
                // there is work ready, instead of adding a timer quantum.
                // A retained CPU buffer still needs a bounded wait.
                if (!pollingReadback_ && !poolBlocked_) {
                    diagnostic_.record("gpu_ready_race",epoch_,oldest,Clock::now());
                    return;
                }
                const auto begin=Clock::now();
                timer_.wait(Clock::now()+std::chrono::microseconds(200), stop);
                diagnostic_.record(poolBlocked_?"wait_cpu_buffer":"wait_ready_retry",epoch_,oldest,begin);
                return;
            }
            // A new ROI must wake this worker even while an earlier staging
            // copy is incomplete. Otherwise its copy is not queued until the
            // previous GPU wait ends, which fills the acquisition ring.
            // Keep a single outstanding notification per target: submission
            // wakes and timeouts must not register duplicate GPU callbacks.
            if(completionTarget_!=oldest) {
                check(fence_->SetEventOnCompletion(oldest, completion_), "Wait for GPU fence");
                completionTarget_=oldest;
            }
            HANDLE events[]{stop, completion_, submitted_};
            const auto begin=Clock::now(); const auto result=WaitForMultipleObjects((splitDevices_||directReadback_)?3:2, events, FALSE, 5);
            const auto completed=fence_->GetCompletedValue();
            // The auto-reset event can retain an older target's notification.
            // Consuming it must not re-arm the current, incomplete target.
            if(result==WAIT_OBJECT_0+1&&completed>=completionTarget_) completionTarget_=0;
            diagnostic_.record("wait_gpu",epoch_,oldest,begin,{{"wake",double(result)},{"completed",double(completed)},{"target",double(oldest)}});
            if(traceStages_) diagnostic_.record("gpu_wake_detail",epoch_,oldest,begin,
                {{"wake",double(result)},{"completed_before",double(completedBefore)},{"completed_after",double(completed)},
                 {"wake_qpc",double(qpcNow())},{"pending_target",double(completionTarget_)}});
            if (result == WAIT_FAILED) throw std::runtime_error("GPU event wait failed");
        } else { const auto begin=Clock::now(); timer_.wait(Clock::now()+std::chrono::microseconds(200), stop); diagnostic_.record("wait_map_poll",epoch_,oldest,begin); }
    }
    Buffer readLatest() {
        if(splitDevices_) submitReadback();
        Buffer buffer;
        for (auto& candidate : pool_) if (candidate.use_count() == 1) { buffer = candidate; break; }
        poolBlocked_ = !buffer;
        if (!buffer) { diagnostic_.record("pool_busy",epoch_,0,Clock::now()); return {}; }
        const auto entry=Clock::now();
        std::unique_lock lock(pipelineMutex_);
        const double lockMs=std::chrono::duration<double,std::milli>(Clock::now()-entry).count();
        std::array<Slot*,4> order{};
        for(size_t i=0;i<staging_.size();++i) order[i]=&staging_[i];
        std::sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->sequence > b->sequence; });
        for (auto* slot : order) {
            if (!slot->pending || !slot->copyQueued || (fence_ && fence_->GetCompletedValue() < slot->sequence)) continue;
            // The pending slot cannot be reused by acquisition. The two-device
            // control releases the state lock across all its reader operations.
            // Direct capture only releases it for CPU work after Map, keeping
            // every DXGI/immediate-context call synchronized.
            if(splitDevices_) lock.unlock();
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const auto mapStart = Clock::now();
            if(traceStages_) diagnostic_.record("readback_map_enter",epoch_,slot->sequence,mapStart,
                {{"enter_qpc",double(qpcNow())},{"completed",fence_?double(fence_->GetCompletedValue()):-1},
                 {"lock_ms",lockMs},{"capture_ms",diagnostic_.ms(slot->captured)},
                 {"submit_ms",diagnostic_.ms(slot->readbackSubmitted)}});
            // Wait for submitted GPU work outside the context lock first.
            // Some drivers still require a staging transfer/finalization at
            // Map after the fence completes. Let Map finish that work rather
            // than returning STILL_DRAWING and sleeping ~0.5 ms on every frame.
            // Without a fence, retain nonblocking Map so GPU rendering cannot
            // hold the shared context lock for the whole frame.
            const UINT mapFlags = fence_ && !pollingReadback_ ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT;
            const auto hr = context_->Map(slot->texture.Get(), 0, D3D11_MAP_READ, mapFlags, &mapped);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
                diagnostic_.record("map_busy",epoch_,slot->sequence,mapStart);
                if(splitDevices_) lock.lock();
                continue;
            }
            check(hr, "Map staging ROI");
            const auto copyStart = Clock::now();
            // The pending slot stays reserved while mapped. Only the CPU reads
            // its memory here; every DXGI/D3D API call still holds the lock.
            if(directReadback_) lock.unlock();
            stats_.mapMs.fetch_add(std::chrono::duration<double,std::milli>(copyStart-mapStart).count());
            ULONG64 cycleBegin=0,cycleEnd=0;
            const bool cycleStarted=bool(QueryThreadCycleTime(GetCurrentThread(),&cycleBegin));
            double convertMs=0;
            if(cpuConverter_) {
                cpuConverter_->convert(mapped.pData,mapped.RowPitch,buffer->bytes.data(),stride_);
                convertMs=std::chrono::duration<double,std::milli>(Clock::now()-copyStart).count();
                stats_.convertMs.fetch_add(convertMs);
            }
            else if (mapped.RowPitch == UINT(stride_)) std::memcpy(buffer->bytes.data(), mapped.pData, size_t(stride_)*height_);
            else for (int y = 0; y < height_; ++y)
                std::memcpy(buffer->bytes.data()+size_t(y)*stride_, static_cast<const unsigned char*>(mapped.pData)+size_t(y)*mapped.RowPitch, stride_);
            const bool cyclesValid=cycleStarted&&QueryThreadCycleTime(GetCurrentThread(),&cycleEnd)&&cycleEnd>=cycleBegin;
            const auto unmapStart=Clock::now();
            if(directReadback_) lock.lock();
            const auto finalizeStart=Clock::now();
            context_->Unmap(slot->texture.Get(), 0);
            const auto unmapEnd=Clock::now();
            const double copyMs=std::chrono::duration<double,std::milli>(Clock::now()-copyStart).count();
            stats_.copyMs.fetch_add(copyMs);
            double gpuMs=-1;
            if (slot->timed) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT interval{}; UINT64 begin = 0, end = 0;
                if (context_->GetData(slot->gpuInterval.Get(), &interval, sizeof(interval), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    !interval.Disjoint && interval.Frequency &&
                    context_->GetData(slot->gpuBegin.Get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    context_->GetData(slot->gpuEnd.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && end >= begin) {
                    gpuMs=1000.0*(end-begin)/interval.Frequency;
                    stats_.gpuMs.fetch_add(gpuMs); ++stats_.gpuSamples;
                }
            }
            buffer->captured = slot->captured; buffer->sequence = slot->sequence;
            buffer->ready=Clock::now();
            const double ms = std::chrono::duration<double,std::milli>(Clock::now()-slot->captured).count();
            stats_.readbackMs.fetch_add(ms);
            if (ms > stats_.readbackMax.load()) stats_.readbackMax = ms;
            if(splitDevices_) lock.lock();
            for (auto& old : staging_) if (old.pending && old.sequence <= slot->sequence) {
                if (&old != slot) { ++stats_.skipped; diagnostic_.record("drop_readback",epoch_,old.sequence,Clock::now(),{{"replaced_by",double(slot->sequence)}}); }
                old.pending = false; old.copyQueued=false;
            }
            SetEvent(available_);
            diagnostic_.record("readback",epoch_,slot->sequence,entry,{{"lock_ms",lockMs},{"map_ms",std::chrono::duration<double,std::milli>(copyStart-mapStart).count()},
                {"copy_ms",copyMs},{"gpu_work_ms",gpuMs},{"readback_ms",ms},{"capture_ms",diagnostic_.ms(buffer->captured)},{"ready_ms",diagnostic_.ms(buffer->ready)},
                {"map_flags",double(mapFlags)},{"row_pitch",double(mapped.RowPitch)},{"pixel_bytes",double(buffer->bytes.size())},
                {"convert_ms",convertMs},{"transfer_bytes",double(width_*height_*(converter_?2:4))},
                {"before_map_ms",std::chrono::duration<double,std::milli>(mapStart-slot->captured).count()},
                {"since_staging_submit_ms",std::chrono::duration<double,std::milli>(mapStart-slot->readbackSubmitted).count()},
                {"copy_only_ms",std::chrono::duration<double,std::milli>(unmapStart-copyStart).count()},
                {"unmap_ms",std::chrono::duration<double,std::milli>(unmapEnd-finalizeStart).count()},
                {"finalize_lock_ms",std::chrono::duration<double,std::milli>(finalizeStart-unmapStart).count()},
                {"copy_cpu_cycles",cyclesValid?double(cycleEnd-cycleBegin):-1},{"cycles_valid",double(cyclesValid)}});
            return buffer;
        }
        if (lockMs > 0.1) diagnostic_.record("readback_lock",epoch_,0,entry,{{"lock_ms",lockMs},
            {"pending",double(std::count_if(staging_.begin(),staging_.end(),[](const auto& s){return s.pending;}))},
            {"completed",fence_?double(fence_->GetCompletedValue()):-1}});
        return {};
    }
private:
    struct Slot {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11Query> gpuBegin, gpuEnd, gpuInterval;
        ComPtr<ID3D11Query> roiBegin, roiEnd, roiInterval;
        std::unique_ptr<SharedRoi> shared;
        bool pending = false, timed = false, copyQueued=false; uint64_t sequence = 0; Clock::time_point captured;
        bool roiTimed=false; Clock::time_point readbackSubmitted;
    };
    void collectRoiTiming(Slot& slot) {
        if(!slot.roiTimed) return;
        slot.roiTimed=false;
        // Called only by the acquisition owner (or after its reader joined),
        // never from the reader using another device's immediate context.
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT interval{}; UINT64 begin=0,end=0;
        const auto at=Clock::now();
        const auto status=captureContext_->GetData(slot.roiInterval.Get(),&interval,sizeof(interval),D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const bool valid=status==S_OK&&!interval.Disjoint&&interval.Frequency&&
            captureContext_->GetData(slot.roiBegin.Get(),&begin,sizeof(begin),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&
            captureContext_->GetData(slot.roiEnd.Get(),&end,sizeof(end),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&end>=begin;
        const double ms=valid?1000.0*(end-begin)/interval.Frequency:-1;
        if(valid) {stats_.roiGpuMs.fetch_add(ms); ++stats_.roiGpuSamples;}
        diagnostic_.record("gpu_capture_sample",epoch_,slot.sequence,at,{{"roi_gpu_ms",ms},{"valid",double(valid)},{"query_status",double(static_cast<unsigned long>(status))}});
    }
    void submitReadback() {
        // Submit in sequence order so the readback fence stays monotonic.
        // AcquireSync can wait for the producer GPU; keep that wait outside
        // pipelineMutex_ so acquisition can continue with the other slots.
        for(size_t n=0;n<staging_.size();++n) {
            Slot* next=nullptr;
            {
                std::lock_guard lock(pipelineMutex_);
                for(auto& slot:staging_) if(slot.pending&&!slot.copyQueued&&(!next||slot.sequence<next->sequence)) next=&slot;
            }
            if(!next) return;
            const auto begin=Clock::now();
            const bool acquired=SharedRoi::acquire(next->shared->readMutex.Get(),1,5);
            diagnostic_.record("wait_roi",epoch_,next->sequence,begin,{{"acquired",double(acquired)}});
            if(!acquired) return;
            const auto submit=Clock::now();
            if(next->timed) { context_->Begin(next->gpuInterval.Get()); context_->End(next->gpuBegin.Get()); }
            context_->CopyResource(next->texture.Get(),next->shared->readTexture.Get());
            if(next->timed) { context_->End(next->gpuEnd.Get()); context_->End(next->gpuInterval.Get()); }
            check(next->shared->readMutex->ReleaseSync(0),"Release ROI to acquisition");
            if(fence_) check(context4_->Signal(fence_.Get(),next->sequence),"Signal readback fence");
            const auto flush=Clock::now();
            context_->Flush();
            next->readbackSubmitted=Clock::now();
            { std::lock_guard lock(pipelineMutex_); next->copyQueued=true; }
            diagnostic_.record("readback_submit",epoch_,next->sequence,submit,
                {{"queue_delay_ms",std::chrono::duration<double,std::milli>(begin-next->captured).count()},
                {"flush_ms",std::chrono::duration<double,std::milli>(next->readbackSubmitted-flush).count()}});
        }
    }
    CaptureStats& stats_;
    Diagnostics& diagnostic_;
    uint64_t epoch_;
    bool pollingReadback_ = false, poolBlocked_ = false, splitDevices_=false, directReadback_=false, cpuUyvy_=false;
    bool traceStages_=true, traceGpuAll_=false, acquireOnly_=false;
    DXGI_FORMAT sourceFormat_=DXGI_FORMAT_UNKNOWN;
    mutable std::mutex pipelineMutex_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Device> captureDevice_;
    ComPtr<ID3D11DeviceContext> captureContext_;
    ComPtr<ID3D11DeviceContext4> context4_;
    ComPtr<ID3D11Fence> fence_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    std::unique_ptr<GpuUyvy> converter_;
    std::unique_ptr<CpuUyvy> cpuConverter_;
    // Four slots absorb the measured 6.9 ms p99 and short GPU stalls. Readback
    // still chooses the newest completed frame, never a FIFO of old images.
    std::array<Slot,4> staging_;
    // Three queued, one last/in-flight image, and reader/acquisition overlap.
    std::array<Buffer,6> pool_;
    Timer timer_;
    HANDLE completion_ = nullptr, submitted_ = nullptr, available_ = nullptr;
    int width_ = 0, height_ = 0, stride_ = 0, x_ = 0, y_ = 0;
    int64_t lastPresent_ = 0;
    uint64_t sequence_ = 0;
    uint64_t completionTarget_ = 0;
    bool held_ = false;
};
}
