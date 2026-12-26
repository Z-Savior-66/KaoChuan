#pragma once
#include <fstream>
#include <string>
#include <array>

// Independent double-precision Y'CbCr reference, not the production integer helper.
static std::array<unsigned char,3> referenceColor(int y,int cb,int cr,bool limited,bool bt709){
    const double kr=bt709?.2126:.299, kb=bt709?.0722:.114, kg=1-kr-kb;
    const double luma=limited?std::max(0,y-16)*255./219.:y;
    const double u=(cb-128)*(limited?255./224.:1.),v=(cr-128)*(limited?255./224.:1.);
    auto byte=[](double value){return static_cast<unsigned char>(std::clamp(int(std::floor(value+.5)),0,255));};
    return {byte(luma+2*(1-kb)*u),byte(luma-2*kb*(1-kb)/kg*u-2*kr*(1-kr)/kg*v),byte(luma+2*(1-kr)*v)};
}

static void checkNv12Colors(cudaStream_t stream,const char* fixture){
    constexpr int w=128,h=96,stride=160,outStride=w*3+32;
    using Matrix=capture::Nv12ColorMatrix;
    std::vector<unsigned char> raw(stride*(h+h/2),0xDB),preview(outStride*h),finder(outStride*h);
    unsigned seed=0x369274U;
    for(auto& v:raw){seed=1664525*seed+1013904223;v=static_cast<unsigned char>(seed>>24);}
    unsigned char *gpuRaw=nullptr,*gpuPreview=nullptr,*gpuFinder=nullptr;
    __half *tensor=nullptr,*reference=nullptr;
    CHECK(cudaMalloc(&gpuRaw,raw.size())==cudaSuccess);
    CHECK(cudaMalloc(&gpuPreview,preview.size())==cudaSuccess);CHECK(cudaMalloc(&gpuFinder,finder.size())==cudaSuccess);
    CHECK(cudaMalloc(&tensor,w*h*3*sizeof(__half))==cudaSuccess);CHECK(cudaMalloc(&reference,w*h*3*sizeof(__half))==cudaSuccess);
    CHECK(cudaMemcpy(gpuRaw,raw.data(),raw.size(),cudaMemcpyHostToDevice)==cudaSuccess);
    int maxReferenceDifference=0;
    for(bool limited:{false,true})for(Matrix matrix:{Matrix::Bt601,Matrix::Bt709}){
        const capture::Nv12ColorSpec color{limited,matrix};
        launch_nv12_to_bgr_color_u8(gpuRaw,stride,gpuRaw+stride*h,stride,gpuPreview,outStride,w,h,color,stream);
        launch_nv12_roi_to_bgr({gpuRaw,h+h/2,w,1,stride},h,0,0,{gpuFinder,h,w,3,outStride},0,0,w,h,stream,limited,matrix);
        CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
        CHECK(cudaMemcpy(preview.data(),gpuPreview,preview.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
        CHECK(cudaMemcpy(finder.data(),gpuFinder,finder.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            const auto* uv=raw.data()+stride*(h+y/2)+(x&~1);
            const auto cpu=capture::nv12ToBgr(raw[y*stride+x],uv[0],uv[1],color);
            const auto expected=referenceColor(raw[y*stride+x],uv[0],uv[1],limited,matrix==Matrix::Bt709);
            const unsigned char channels[]{cpu.b,cpu.g,cpu.r};
            for(int c=0;c<3;++c){
                CHECK(preview[y*outStride+x*3+c]==channels[c]);CHECK(finder[y*outStride+x*3+c]==channels[c]);
                maxReferenceDifference=std::max(maxReferenceDifference,std::abs(int(channels[c])-expected[c]));
            }
        }
        // ROI offsets, padded source/destination and untouched pixels outside the search region.
        CHECK(cudaMemsetAsync(gpuFinder,0xA5,finder.size(),stream)==cudaSuccess);
        launch_nv12_roi_to_bgr({gpuRaw,h+h/2,w,1,stride},h,8,10,{gpuFinder,60,80,3,outStride},7,9,27,31,stream,limited,matrix);
        CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
        CHECK(cudaMemcpy(finder.data(),gpuFinder,finder.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
        for(int y=0;y<60;++y)for(int x=0;x<80;++x)for(int c=0;c<3;++c)
            CHECK(finder[y*outStride+x*3+c]==((x>=7&&x<34&&y>=9&&y<40)?preview[(y+10)*outStride+(x+8)*3+c]:0xA5));
        for(const auto size:{runtime::ImageSize{128,96},runtime::ImageSize{96,80}})for(bool letterbox:{false,true}){
            launch_nv12_to_chw_rgb_f16({gpuRaw,h+h/2,w,1,stride},h,0,0,w,h,tensor,size.width,size.height,stream,letterbox,limited,matrix);
            launch_resize_bgr_u8_to_chw_rgb_f16({gpuPreview,h,w,3,outStride},reference,size.width,size.height,stream,letterbox);
            CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
            std::vector<__half> a(size.width*size.height*3),b(a.size());
            CHECK(cudaMemcpy(a.data(),tensor,a.size()*2,cudaMemcpyDeviceToHost)==cudaSuccess);
            CHECK(cudaMemcpy(b.data(),reference,b.size()*2,cudaMemcpyDeviceToHost)==cudaSuccess);
            for(size_t i=0;i<a.size();++i)CHECK(__half2float(a[i])==__half2float(b[i]));
        }
        // Capture a fresh graph for each color policy and verify repeated launches.
        cudaGraph_t graph=nullptr;cudaGraphExec_t exec=nullptr;
        CHECK(cudaStreamBeginCapture(stream,cudaStreamCaptureModeThreadLocal)==cudaSuccess);
        launch_nv12_to_chw_rgb_f16({gpuRaw,h+h/2,w,1,stride},h,0,0,w,h,tensor,w,h,stream,false,limited,matrix);
        CHECK(cudaStreamEndCapture(stream,&graph)==cudaSuccess);CHECK(cudaGraphInstantiate(&exec,graph,0)==cudaSuccess);
        std::vector<__half> graphTensor(w*h*3);
        for(int repeat=0;repeat<3;++repeat){
            CHECK(cudaGraphLaunch(exec,stream)==cudaSuccess);CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
            CHECK(cudaMemcpy(graphTensor.data(),tensor,graphTensor.size()*2,cudaMemcpyDeviceToHost)==cudaSuccess);
            for(int y=0;y<h;++y)for(int x=0;x<w;++x)for(int c=0;c<3;++c)
                CHECK(__half2float(graphTensor[c*w*h+y*w+x])==__half2float(__float2half(preview[y*outStride+x*3+2-c]*(1.f/255.f))));
        }
        cudaGraphExecDestroy(exec);cudaGraphDestroy(graph);
    }
    CHECK(maxReferenceDifference<=1);
    printf("NV12 metadata colors: 4 range/matrix policies, padded strides, sparse crops, CPU/GPU byte equality, fused/graph tensor equality; max double-reference difference=%d\n",maxReferenceDifference);
    cudaFree(reference);cudaFree(tensor);cudaFree(gpuFinder);cudaFree(gpuPreview);cudaFree(gpuRaw);

    if(!fixture)return;
    // Saved chart fixture before modification: run actual production GPU code.
    std::ifstream file(fixture,std::ios::binary);
    std::vector<unsigned char> pixels((std::istreambuf_iterator<char>(file)),{});
    constexpr int fw=640,fh=480;
    CHECK(pixels.size()==fw*fh*3/2);
    std::vector<unsigned char> output(fw*fh*3);
    CHECK(cudaMalloc(&gpuRaw,pixels.size())==cudaSuccess);CHECK(cudaMalloc(&gpuPreview,output.size())==cudaSuccess);
    CHECK(cudaMemcpy(gpuRaw,pixels.data(),pixels.size(),cudaMemcpyHostToDevice)==cudaSuccess);
    launch_nv12_to_bgr_color_u8(gpuRaw,fw,gpuRaw+fw*fh,fw,gpuPreview,fw*3,fw,fh,{true,Matrix::Bt709},stream);
    CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
    CHECK(cudaMemcpy(output.data(),gpuPreview,output.size(),cudaMemcpyDeviceToHost)==cudaSuccess);
    std::ofstream("color-fixture-fixed.bgr",std::ios::binary).write(reinterpret_cast<const char*>(output.data()),output.size());
    const int samples[][6]={{16,128,128,0,0,0},{235,128,128,255,255,255},{63,102,240,0,1,255}};
    for(const auto& s:samples){const auto p=capture::nv12ToBgr(s[0],s[1],s[2],{true,Matrix::Bt709});
        CHECK(p.b==s[3]&&p.g==s[4]&&p.r==s[5]);}
    cudaFree(gpuPreview);cudaFree(gpuRaw);
    puts("Saved NV12 fixture converted with production GPU decoder to color-fixture-fixed.bgr");
}
