#pragma once
#include "crosshair/nv12_search_regions.h"
#include <array>

static void checkFinderRegions(unsigned char* input,unsigned char* full,unsigned char* partial,
    std::vector<unsigned char>& bytes,int w,int h,cudaStream_t stream,NppStreamContext ctx){
    GpuHsvBand* bandDevice=nullptr;int* result=nullptr;unsigned long long* key=nullptr;
    unsigned char *mask=nullptr,*scratch=nullptr;
    CHECK(cudaMalloc(&bandDevice,sizeof(GpuHsvBand))==cudaSuccess);
    CHECK(cudaMalloc(&result,4*sizeof(int))==cudaSuccess);CHECK(cudaMalloc(&key,8)==cudaSuccess);
    CHECK(cudaMalloc(&mask,512*512)==cudaSuccess);CHECK(cudaMalloc(&scratch,512*512)==cudaSuccess);
    int cases=0;
    using Matrix=capture::Nv12ColorMatrix;
    for(const auto color:{capture::Nv12ColorSpec{false,Matrix::Legacy},capture::Nv12ColorSpec{true,Matrix::Legacy},
        capture::Nv12ColorSpec{false,Matrix::Bt601},capture::Nv12ColorSpec{true,Matrix::Bt601},
        capture::Nv12ColorSpec{false,Matrix::Bt709},capture::Nv12ColorSpec{true,Matrix::Bt709}})for(int scene=0;scene<4;++scene){
        const bool limited=color.limitedRange;
        std::fill(bytes.begin(),bytes.begin()+w*h,scene==2?200:40);
        std::fill(bytes.begin()+w*h,bytes.end(),128);
        const int cx=w/2,cy=h/2;
        auto pixel=[&](int x,int y,int value){bytes[y*w+x]=static_cast<unsigned char>(value);};
        if(scene==0||scene==3){
            const int yy=cy+(scene==3?60:0);
            for(int y=yy-2;y<yy+2;++y)for(int x=cx-2;x<cx+2;++x){
                pixel(x,y,180);bytes[w*h+(y/2)*w+(x&~1)]=84;bytes[w*h+(y/2)*w+(x&~1)+1]=255;
            }
        }
        if(scene==1)for(int d=25;d<=60;++d){pixel(cx-d,cy,235);pixel(cx+d,cy,235);pixel(cx,cy-d,235);}
        if(scene==2)for(int d=45;d<=100;++d){pixel(cx-d,cy,25);pixel(cx+d,cy,25);pixel(cx,cy+d,25);}
        if(scene==3)for(int d=3;d<=5;++d)for(int t=-1;t<=1;++t){
            pixel(cx-d,cy+t,235);pixel(cx+d,cy+t,235);pixel(cx+t,cy-d,235);pixel(cx+t,cy+d,235);
        }
        const GpuHsvBand band=scene==1?GpuHsvBand{0,179,0,45,180,255,0}:
            scene==2?GpuHsvBand{0,179,0,255,0,60,0}:GpuHsvBand{0,10,120,255,120,255,0};
        CHECK(cudaMemcpy(input,bytes.data(),bytes.size(),cudaMemcpyHostToDevice)==cudaSuccess);
        CHECK(cudaMemcpy(bandDevice,&band,sizeof(band),cudaMemcpyHostToDevice)==cudaSuccess);
        if(color.matrix!=Matrix::Legacy)launch_nv12_to_bgr_color_u8(input,w,input+w*h,w,full,w*3,w,h,color,stream);
        else if(limited)launch_nv12_to_bgr_bt601_limited_u8(input,w,input+w*h,w,full,w*3,w,h,stream);
        else {const unsigned char* planes[]{input,input+w*h};
            CHECK(nppiNV12ToBGR_8u_P2C3R_Ctx(planes,w,full,w*3,{w,h},ctx)==NPP_SUCCESS);}
        for(bool fullRange:{false,true}){
            const int offset=scene==3?60:0;
            const auto seed=crosshair::unifiedRoi(w,h,40,40,offset);
            const auto roi=crosshair::reticleRoi(w,h,40,40,offset,fullRange);
            const auto regions=crosshair::nv12SearchRegions(w,h,roi,true,&band,1);
            CHECK(cudaMemsetAsync(partial,0xE3,w*h*3,stream)==cudaSuccess);
            for(const auto& r:regions)if(r.w&&r.h)launch_nv12_roi_to_bgr({input,h+h/2,w,1,size_t(w)},h,0,0,
                {partial,h,w,3,size_t(w*3)},r.x,r.y,r.w,r.h,stream,limited,color.matrix);
            auto run=[&](unsigned char* image){
                CHECK(cudaMemsetAsync(result,0,16,stream)==cudaSuccess);CHECK(cudaMemsetAsync(key,0,8,stream)==cudaSuccess);
                launch_crosshair_hsv_reduce_bgr_u8(image,w*3,w,h,roi.x,roi.y,roi.w,roi.h,seed,
                    bandDevice,1,result,key,mask,scratch,nullptr,nullptr,1,4,cx,cy,0,stream,fullRange);
                CHECK(cudaStreamSynchronize(stream)==cudaSuccess);
                std::array<int,4> out{};CHECK(cudaMemcpy(out.data(),result,16,cudaMemcpyDeviceToHost)==cudaSuccess);return out;
            };
            const auto baseline=run(full),optimized=run(partial);CHECK(baseline==optimized);
            if(scene<3)CHECK(baseline[0]==1);else CHECK(baseline[0]==0);
            ++cases;
        }
    }
    cudaFree(scratch);cudaFree(mask);cudaFree(key);cudaFree(result);cudaFree(bandDevice);
    printf("Optical finder parity: %d full-image/partial-region comparisons passed (dot, white/black guides, off-centre veto, legacy + full/limited 601/709)\n",cases);
}
