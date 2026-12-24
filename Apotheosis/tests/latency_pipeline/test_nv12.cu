#include "detector/cuda_preprocess.h"
#include "runtime/inference_geometry.h"
#include "capture/gpu_color_ops.h"
#include <npp.h>
#include <nppi_color_conversion.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

#define CHECK(x) do { if(!(x))throw std::runtime_error(#x); } while(0)
#include "finder_regions_check.h"
#include "nv12_color_check.h"
int main(int argc,char** argv){try{
    constexpr int w=256,h=256;
    std::vector<unsigned char> host(w*(h+h/2)),expected(w*h*3),actual(w*h*3);
    unsigned random=0x12345678;
    for(auto& p:host){random=1664525*random+1013904223;p=static_cast<unsigned char>(random>>24);}
    unsigned char *input=nullptr,*bgr=nullptr,*roi=nullptr;
    __half *fused=nullptr,*reference=nullptr;
    cudaStream_t stream=nullptr;CHECK(cudaStreamCreate(&stream)==cudaSuccess);
    CHECK(cudaMalloc(&input,host.size())==cudaSuccess);CHECK(cudaMalloc(&bgr,expected.size())==cudaSuccess);
    CHECK(cudaMalloc(&roi,actual.size())==cudaSuccess);
    CHECK(cudaMemcpy(input,host.data(),host.size(),cudaMemcpyHostToDevice)==cudaSuccess);
    NppStreamContext ctx{};ctx.hStream=stream;
    int dev=0;cudaGetDevice(&dev);cudaDeviceProp prop{};cudaGetDeviceProperties(&prop,dev);
    ctx.nCudaDeviceId=dev;ctx.nMultiProcessorCount=prop.multiProcessorCount;
    ctx.nMaxThreadsPerMultiProcessor=prop.maxThreadsPerMultiProcessor;
    ctx.nMaxThreadsPerBlock=prop.maxThreadsPerBlock;ctx.nSharedMemPerBlock=prop.sharedMemPerBlock;
    ctx.nCudaDevAttrComputeCapabilityMajor=prop.major;ctx.nCudaDevAttrComputeCapabilityMinor=prop.minor;
    cudaStreamGetFlags(stream,&ctx.nStreamFlags);
    const unsigned char* planes[]{input,input+w*h};
    CHECK(nppiNV12ToBGR_8u_P2C3R_Ctx(planes,w,bgr,w*3,{w,h},ctx)==NPP_SUCCESS);
    const GpuFrame packed{input,h+h/2,w,1,w},out{roi,h,w,3,w*3};
    launch_nv12_roi_to_bgr(packed,h,0,0,out,0,0,w,h,stream);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    CHECK(cudaMemcpy(expected.data(),bgr,expected.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
    CHECK(cudaMemcpy(actual.data(),roi,actual.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
    int maxDifference=0,changed=0;
    for(size_t i=0;i<actual.size();++i){int d=std::abs(int(actual[i])-expected[i]);maxDifference=std::max(d,maxDifference);changed+=d!=0;}
    printf("NPP BGR comparison: max_byte_difference=%d changed_channels=%d/%zu\n",maxDifference,changed,actual.size());
    if(maxDifference>1)for(int i=0;i<10;++i)printf("pixel%d YUV=%u,%u,%u NPP=%u,%u,%u new=%u,%u,%u\n",i,
        host[i],host[w*h+(i&~1)],host[w*h+(i&~1)+1],expected[i*3],expected[i*3+1],expected[i*3+2],
        actual[i*3],actual[i*3+1],actual[i*3+2]);
    CHECK(maxDifference<=1);
    CHECK(cudaMalloc(&fused,w*h*3*sizeof(__half))==cudaSuccess);
    CHECK(cudaMalloc(&reference,w*h*3*sizeof(__half))==cudaSuccess);
    float maxTensorDifference=0;
    for(const auto size: {runtime::ImageSize{256,256},runtime::ImageSize{224,192},runtime::ImageSize{128,160}}){
        for(bool letterbox:{false,true}){
            launch_nv12_to_chw_rgb_f16(packed,h,0,0,w,h,fused,size.width,size.height,stream,letterbox);
            launch_resize_bgr_u8_to_chw_rgb_f16({bgr,h,w,3,w*3},reference,size.width,size.height,stream,letterbox);
            CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
            std::vector<__half> a(size.width*size.height*3),b(a.size());
            cudaMemcpy(a.data(),fused,a.size()*2,cudaMemcpyDeviceToHost);
            cudaMemcpy(b.data(),reference,b.size()*2,cudaMemcpyDeviceToHost);
            for(size_t i=0;i<a.size();++i)maxTensorDifference=std::max(maxTensorDifference,std::abs(__half2float(a[i])-__half2float(b[i])));
        }
    }
    printf("Fused tensor comparison: max_abs_difference=%.8f\n",maxTensorDifference);
    CHECK(maxTensorDifference<=1.1f/255.f);
    // A nonzero, even crop must retain original chroma plane offsets.
    constexpr int cropX=12,cropY=18,cropW=128,cropH=160;
    launch_nv12_roi_to_bgr(packed,h,cropX,cropY,{roi,cropH,cropW,3,cropW*3},0,0,cropW,cropH,stream);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    cudaMemcpy(actual.data(),roi,cropW*cropH*3,cudaMemcpyDeviceToHost);
    for(int y=0;y<cropH;++y)for(int x=0;x<cropW;++x)for(int c=0;c<3;++c)
        CHECK(actual[(y*cropW+x)*3+c]==expected[((y+cropY)*w+x+cropX)*3+c]);
    // Sparse color conversion may not overwrite pixels outside its ROI.
    CHECK(cudaMemset(roi,0xA5,w*h*3)==cudaSuccess);
    launch_nv12_roi_to_bgr(packed,h,0,0,out,17,23,41,37,stream);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    cudaMemcpy(actual.data(),roi,actual.size(),cudaMemcpyDeviceToHost);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x)for(int c=0;c<3;++c)
        CHECK(actual[(y*w+x)*3+c]==((x>=17&&x<58&&y>=23&&y<60)?expected[(y*w+x)*3+c]:0xA5));
    // Event nodes must synchronize THIS graph launch, not a previous frame.
    cudaEvent_t begin,e1,e2,done;cudaEventCreate(&begin);cudaEventCreate(&e1);
    cudaEventCreate(&e2);cudaEventCreateWithFlags(&done,cudaEventBlockingSync);
    __half* downloaded=nullptr;CHECK(cudaHostAlloc(&downloaded,w*h*3*2,cudaHostAllocDefault)==cudaSuccess);
    cudaGraph_t graph=nullptr;cudaGraphExec_t executable=nullptr;
    CHECK(cudaStreamBeginCapture(stream,cudaStreamCaptureModeThreadLocal)==cudaSuccess);
    launch_nv12_to_chw_rgb_f16(packed,h,0,0,w,h,fused,w,h,stream,false);
    CHECK(cudaEventRecordWithFlags(e1,stream,cudaEventRecordExternal)==cudaSuccess);
    CHECK(cudaMemcpyAsync(reference,fused,w*h*3*2,cudaMemcpyDeviceToDevice,stream)==cudaSuccess);
    CHECK(cudaEventRecordWithFlags(e2,stream,cudaEventRecordExternal)==cudaSuccess);
    CHECK(cudaMemcpyAsync(downloaded,reference,w*h*3*2,cudaMemcpyDeviceToHost,stream)==cudaSuccess);
    CHECK(cudaEventRecordWithFlags(done,stream,cudaEventRecordExternal)==cudaSuccess);
    CHECK(cudaStreamEndCapture(stream,&graph)==cudaSuccess);
    CHECK(cudaGraphInstantiate(&executable,graph,0)==cudaSuccess);
    for(int i=0;i<5;++i){
        for(int j=0;j<w*h*3;++j)downloaded[j]=__float2half(-123.f);
        CHECK(cudaEventRecord(begin,stream)==cudaSuccess);
        CHECK(cudaGraphLaunch(executable,stream)==cudaSuccess);
        CHECK(cudaEventSynchronize(done)==cudaSuccess);
        CHECK(__half2float(downloaded[0])>=0.f);
        float a=-1,b=-1,c=-1;
        CHECK(cudaEventElapsedTime(&a,begin,e1)==cudaSuccess);
        CHECK(cudaEventElapsedTime(&b,e1,e2)==cudaSuccess);
        CHECK(cudaEventElapsedTime(&c,e2,done)==cudaSuccess);
        CHECK(a>=0&&b>=0&&c>=0);
    }
    cudaGraphExecDestroy(executable);cudaGraphDestroy(graph);cudaFreeHost(downloaded);
    cudaEventDestroy(begin);cudaEventDestroy(e1);cudaEventDestroy(e2);cudaEventDestroy(done);
    puts("Cropped chroma, sparse ROI and repeated CUDA Graph timing checks passed");
    launch_nv12_to_bgr_bt601_limited_u8(input,w,input+w*h,w,bgr,w*3,w,h,stream);
    launch_nv12_roi_to_bgr(packed,h,0,0,out,0,0,w,h,stream,true);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    cudaMemcpy(expected.data(),bgr,expected.size(),cudaMemcpyDeviceToHost);
    cudaMemcpy(actual.data(),roi,actual.size(),cudaMemcpyDeviceToHost);
    CHECK(actual==expected);
    launch_nv12_to_chw_rgb_f16(packed,h,0,0,w,h,fused,224,192,stream,true,true);
    launch_resize_bgr_u8_to_chw_rgb_f16({bgr,h,w,3,w*3},reference,224,192,stream,true);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    std::vector<__half> limitedA(224*192*3),limitedB(limitedA.size());
    cudaMemcpy(limitedA.data(),fused,limitedA.size()*2,cudaMemcpyDeviceToHost);
    cudaMemcpy(limitedB.data(),reference,limitedB.size()*2,cudaMemcpyDeviceToHost);
    for(size_t i=0;i<limitedA.size();++i)CHECK(__half2float(limitedA[i])==__half2float(limitedB[i]));
    puts("DirectShow limited-range BGR and fused tensor match the existing GPU path exactly");
    checkFinderRegions(input,bgr,roi,host,w,h,stream,ctx);
    checkNv12Colors(stream,argc>1?argv[1]:nullptr);
    cudaFree(reference);cudaFree(fused);cudaFree(roi);cudaFree(bgr);cudaFree(input);cudaStreamDestroy(stream);
    puts("NV12 GPU checks passed");return 0;
}catch(const std::exception& e){fprintf(stderr,"FAIL: %s\n",e.what());return 1;}}
