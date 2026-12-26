#include "capture/dshow_capture.h"
#include "runtime/kx_diagnostics.h"
#include "runtime/pipeline_timings.h"
#include <cstdio>
#include <numeric>
#include <stdexcept>

static uint64_t checksum(const capture::RawNv12Frame& frame){
    return std::accumulate(frame.storage->begin(),frame.storage->end(),uint64_t{});
}
int main(){try{
    const auto devices=dshow::EnumerateDevices();
    const dshow::Device* selected=nullptr;
    for(const auto& device:devices)for(const auto& mode:device.caps)
        if(mode.format=="NV12"&&mode.width==640&&mode.height==480&&
            std::find(mode.fps.begin(),mode.fps.end(),240)!=mode.fps.end())selected=&device;
    if(!selected){puts("SKIP: no 640x480 NV12 240fps capture device");return 77;}
    runtime::kx::start("kx-live-dshow");
    auto source=dshow::Create(selected->index,640,480,240,"NV12",320);
    if(!source)throw std::runtime_error("capture open failed");
    source->EnableRawNv12(true);
    if(!source->RawNv12Enabled())throw std::runtime_error("raw mode unavailable");
    const auto allocations=GpuImage::allocationCount();
    capture::RawNv12Frame retained;uint64_t sum=0;
    int frames=0;int64_t previous=0;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(frames<32&&std::chrono::steady_clock::now()<deadline){
        auto raw=source->GetNextFrameNv12();if(raw.empty())continue;
        if(raw.captureNs<=previous||!raw.limitedRange||raw.viewWidth!=320||raw.viewHeight!=320)
            throw std::runtime_error("invalid raw geometry/timestamp/color rule");
        previous=raw.captureNs;
        if(!frames){retained=raw;sum=checksum(raw);}++frames;
    }
    if(frames!=32||checksum(retained)!=sum||GpuImage::allocationCount()!=allocations)
        throw std::runtime_error("raw frame lifetime or producer GPU allocation check failed");
    source->EnableRawNv12(false);int legacy=0;
    const auto legacyDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(legacy<16&&std::chrono::steady_clock::now()<legacyDeadline){
        auto gpu=source->GetNextFrameGpu();if(gpu.empty())continue;
        if(gpu.cols()!=320||gpu.rows()!=320||gpu.channels()!=3)throw std::runtime_error("legacy fallback geometry failed");
        if(gpu.readyEvent()&&cudaEventSynchronize(gpu.readyEvent())!=cudaSuccess)
            throw std::runtime_error("legacy fallback completion failed");
        ++legacy;
    }
    if(legacy!=16)throw std::runtime_error("legacy fallback frame count failed");
    puts("Live DirectShow: 32 owned raw frames, zero producer GPU allocations, retained pixels stable; 16 legacy frames after switch passed");
    source.reset();
    for(int cycle=0;cycle<3;cycle++) {
        auto reopened=dshow::Create(selected->index,640,480,240,"NV12",320);
        if(!reopened)throw std::runtime_error("DirectShow reopen failed");
        reopened->EnableRawNv12(true);int frames=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(frames<8 && std::chrono::steady_clock::now()<deadline)
            if(!reopened->GetNextFrameNv12().empty())++frames;
        if(frames!=8)throw std::runtime_error("DirectShow reopen did not resume delivery");
    }
    puts("Live DirectShow reopen: 3 release/open cycles, 8 raw frames each passed");
    runtime::kx::stop();runtime::kx::shutdown();
    const auto diag=runtime::kx::status();
    if(diag.images<32||!diag.error.empty()||diag.report.empty())throw std::runtime_error("DirectShow diagnostic callback images/export failed");
    printf("DirectShow callback diagnostics: received=%llu images=%llu dropped=%llu; report exported\n",
        (unsigned long long)diag.received,(unsigned long long)diag.images,(unsigned long long)diag.dropped);
    return 0;
}catch(const std::exception& e){fprintf(stderr,"FAIL: %s\n",e.what());return 1;}}
