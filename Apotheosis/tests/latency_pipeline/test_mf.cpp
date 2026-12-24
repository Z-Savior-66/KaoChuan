#include "capture/mf_capture.h"
#include "capture/mf_nv12_color.h"
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include "runtime/kx_diagnostics.h"
#include "runtime/config_snapshot.h"
#include "config/config.h"
#include <cstdio>
#include <numeric>
#include <stdexcept>

// The capture test has no application/authentication/input-device runtime.
namespace runtime_config {
std::shared_ptr<const Config> read(){static auto cfg=std::make_shared<const Config>();return cfg;}
void publish(){}
}
using Microsoft::WRL::ComPtr;
static void checkMetadata(){
    ComPtr<IMFMediaType> type;
    if(FAILED(MFCreateMediaType(&type)))throw std::runtime_error("create color metadata test type");
    if(capture::readMfNv12Color(type.Get()).matrix!=capture::Nv12ColorMatrix::Legacy)
        throw std::runtime_error("missing metadata fallback");
    type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,MFNominalRange_16_235);
    if(capture::readMfNv12Color(type.Get()).matrix!=capture::Nv12ColorMatrix::Legacy)
        throw std::runtime_error("incomplete metadata fallback");
    for(UINT32 range:{UINT32(MFNominalRange_0_255),UINT32(MFNominalRange_16_235)})
        for(UINT32 matrix:{UINT32(MFVideoTransferMatrix_BT709),UINT32(MFVideoTransferMatrix_BT601)}){
            type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,range);type->SetUINT32(MF_MT_YUV_MATRIX,matrix);
            const auto color=capture::readMfNv12Color(type.Get());
            if(color.limitedRange!=(range==MFNominalRange_16_235)||color.matrix!=
                (matrix==MFVideoTransferMatrix_BT709?capture::Nv12ColorMatrix::Bt709:capture::Nv12ColorMatrix::Bt601))
                throw std::runtime_error("MF color attribute decoding");
        }
    type->SetUINT32(MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT2020_10);
    if(capture::readMfNv12Color(type.Get()).matrix!=capture::Nv12ColorMatrix::Legacy)
        throw std::runtime_error("unsupported matrix fallback");
    type->SetGUID(MF_MT_YUV_MATRIX,MFVideoFormat_NV12);
    if(capture::readMfNv12Color(type.Get()).matrix!=capture::Nv12ColorMatrix::Legacy)
        throw std::runtime_error("malformed matrix fallback");
    puts("MF media-type color parsing: full/limited 601/709 and absent/incomplete/unsupported/malformed passed");
}
static capture::Nv12ColorSpec probeColor(int index){
    ComPtr<IMFAttributes> attrs;ComPtr<IMFMediaSource> source;ComPtr<IMFSourceReader> reader;
    IMFActivate** devices=nullptr;UINT32 count=0;
    if(FAILED(MFCreateAttributes(&attrs,1))||FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))||
        FAILED(MFEnumDeviceSources(attrs.Get(),&devices,&count)))throw std::runtime_error("MF color probe enumeration");
    HRESULT hr=index>=0&&UINT32(index)<count?devices[index]->ActivateObject(IID_PPV_ARGS(&source)):E_FAIL;
    for(UINT32 i=0;i<count;++i)devices[i]->Release();CoTaskMemFree(devices);
    if(FAILED(hr)||FAILED(MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader)))
        throw std::runtime_error("MF color probe source reader");
    capture::Nv12ColorSpec color;bool found=false;
    for(DWORD i=0;;++i){
        ComPtr<IMFMediaType> type;if(FAILED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,i,&type)))break;
        GUID subtype{};UINT32 w=0,h=0,n=0,d=0;
        type->GetGUID(MF_MT_SUBTYPE,&subtype);MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&w,&h);
        MFGetAttributeRatio(type.Get(),MF_MT_FRAME_RATE,&n,&d);
        if(subtype==MFVideoFormat_NV12&&w==640&&h==480&&d&&std::lround(double(n)/d)==240){
            if(FAILED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,type.Get())))continue;
            ComPtr<IMFMediaType> selected;
            if(FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,&selected)))continue;
            color=capture::readMfNv12Color(selected.Get());found=true;break;
        }
    }
    reader.Reset();source->Shutdown();source.Reset();
    if(!found)throw std::runtime_error("MF color probe native type not found");
    printf("Independent negotiated MF color: %s\n",capture::nv12ColorName(color));
    return color;
}
int main(){try{
    const HRESULT comHr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(FAILED(comHr))throw std::runtime_error("MF test COM init");
    if(FAILED(MFStartup(MF_VERSION,MFSTARTUP_LITE)))throw std::runtime_error("MF test startup");
    checkMetadata();
    const auto devices=MFCapture::EnumerateDevices();
    if(devices.empty()){puts("SKIP: no MF capture device");return 77;}
    // Capability negotiation verifies the requested UVC mode before capture.
    const auto device=MFCapture::EnumerateDevicesWithCaps(0);
    if(device.empty()){puts("SKIP: no MF capability data");return 77;}
    bool supported=false;
    for(const auto& cap:device[0].caps)if(cap.format=="NV12"&&cap.width==640&&cap.height==480&&
        std::find(cap.fps.begin(),cap.fps.end(),240)!=cap.fps.end())supported=true;
    if(!supported){puts("SKIP: selected MF device lacks requested 640x480 NV12 240fps mode");return 77;}
    const auto expectedColor=probeColor(device[0].index);
    runtime::kx::start("kx-live-mf");
    {
    MFCapture source(640,480,320,true,240,"NV12",device[0].index,true,320);
    source.EnableRawNv12(true);
    capture::RawNv12Frame retained;uint64_t sum=0,allocations=0;
    int frames=0;int64_t previous=0;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(frames<32&&std::chrono::steady_clock::now()<deadline){
        auto raw=source.GetNextFrameNv12();
        if(raw.empty()){source.WaitFrame(20);continue;}
        if(raw.captureNs<=previous||raw.limitedRange!=expectedColor.limitedRange||raw.colorMatrix!=expectedColor.matrix||raw.viewWidth!=320||raw.viewHeight!=320)
            throw std::runtime_error("MF raw geometry/timestamp/color rule mismatch");
        previous=raw.captureNs;
        if(!frames){retained=raw;sum=std::accumulate(raw.storage->begin(),raw.storage->end(),uint64_t{});
            allocations=GpuImage::allocationCount();}
        ++frames;
    }
    if(frames!=32||std::accumulate(retained.storage->begin(),retained.storage->end(),uint64_t{})!=sum||
        GpuImage::allocationCount()!=allocations)throw std::runtime_error("MF raw lifetime/GPU allocation check failed");
    source.EnableRawNv12(false);int legacy=0;
    const auto secondDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(legacy<16&&std::chrono::steady_clock::now()<secondDeadline){
        auto gpu=source.GetNextFrameGpu();if(gpu.empty()){source.WaitFrame(20);continue;}
        if(gpu.cols()!=320||gpu.rows()!=320||gpu.channels()!=3)throw std::runtime_error("MF legacy geometry failed");
        if(gpu.readyEvent()&&cudaEventSynchronize(gpu.readyEvent())!=cudaSuccess)
            throw std::runtime_error("MF legacy completion failed");
        ++legacy;
    }
    if(legacy!=16)throw std::runtime_error("MF fallback frame count failed");
    source.EnableRawNv12(true);int resumed=0;
    const auto thirdDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(resumed<16&&std::chrono::steady_clock::now()<thirdDeadline){
        auto raw=source.GetNextFrameNv12();if(raw.empty()){source.WaitFrame(20);continue;}
        if(raw.colorMatrix!=expectedColor.matrix||raw.limitedRange!=expectedColor.limitedRange)
            throw std::runtime_error("MF color lost after preview path toggle");++resumed;
    }
    if(resumed!=16)throw std::runtime_error("MF raw restart after legacy capture failed");
    puts("MF legacy-to-raw restart: 16 frames passed");
    puts("Live MF: 32 owned raw frames, zero steady-state producer GPU allocations, retained pixels stable; 16 legacy frames after switch passed");
    }
    for(int cycle=0;cycle<3;cycle++) {
        MFCapture reopened(640,480,320,true,240,"NV12",device[0].index,true,320);
        reopened.EnableRawNv12(true);int frames=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(frames<8 && std::chrono::steady_clock::now()<deadline) {
            auto raw=reopened.GetNextFrameNv12();
            if(raw.empty()) { reopened.WaitFrame(20);continue; }
            if(raw.colorMatrix!=expectedColor.matrix||raw.limitedRange!=expectedColor.limitedRange)
                throw std::runtime_error("MF reopened color differs from negotiated metadata");
            ++frames;
        }
        if(frames!=8)throw std::runtime_error("MF reopen did not resume delivery");
    }
    puts("Live MF reopen: 3 release/open cycles, 8 raw frames each passed");
    {
        MFCapture cpu(640,480,320,true,240,"NV12",device[0].index,false,320);
        int frames=0;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(frames<8&&std::chrono::steady_clock::now()<deadline){
            auto frame=cpu.GetNextFrameCpu();if(frame.empty()){cpu.WaitFrame(20);continue;}
            if(frame.cols!=320||frame.rows!=320||frame.type()!=CV_8UC3)
                throw std::runtime_error("MF CPU color fallback frame layout");++frames;
        }
        if(frames!=8)throw std::runtime_error("MF CPU color fallback delivery");
        puts("Live MF CPU decoder: 8 frames passed");
    }
    runtime::kx::stop();runtime::kx::shutdown();
    const auto diag=runtime::kx::status();
    if(diag.images<32||!diag.error.empty()||diag.report.empty())throw std::runtime_error("MF diagnostic callback images/export failed");
    printf("MF callback diagnostics: received=%llu images=%llu dropped=%llu; report exported\n",
        (unsigned long long)diag.received,(unsigned long long)diag.images,(unsigned long long)diag.dropped);
    MFShutdown();CoUninitialize();
    return 0;
}catch(const std::exception& e){fprintf(stderr,"FAIL: %s\n",e.what());return 1;}}
