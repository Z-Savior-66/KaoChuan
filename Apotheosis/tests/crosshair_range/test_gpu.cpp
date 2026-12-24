#include "capture/gpu_color_ops.h"
#include "crosshair/am_centroid.h"
#include "crosshair/centroid_cluster.h"
#include "crosshair/compact_reticle_cpu.h"
#include "crosshair/color_picker.h"
#include "crosshair/crosshair_detector.h"

#include <cuda_runtime.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

void check(cudaError_t err)
{
    if (err != cudaSuccess) {
        std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(err));
        std::exit(1);
    }
}

struct Result { int count, x, y; };

Result detect(const std::vector<unsigned char>& image, int side,
              int roi_x, int roi_y, int roi_w, int roi_h, int close_radius,
              int reference_x = 160, int reference_y = 160,
              int min_pixels = 4, int algorithm = 0,
              GpuHsvBand band = {0, 10, 80, 255, 80, 255})
{
    unsigned char *device_image = nullptr, *mask = nullptr, *scratch = nullptr;
    GpuHsvBand* bands = nullptr;
    int* result = nullptr;
    unsigned long long* key = nullptr;
    int* labels = nullptr;
    crosshair::CentroidComponent* components = nullptr;
    check(cudaMalloc(reinterpret_cast<void**>(&device_image), image.size()));
    check(cudaMalloc(reinterpret_cast<void**>(&mask), 512 * 512));
    check(cudaMalloc(reinterpret_cast<void**>(&scratch), 512 * 512));
    check(cudaMalloc(reinterpret_cast<void**>(&bands), sizeof(GpuHsvBand)));
    check(cudaMalloc(reinterpret_cast<void**>(&result), 4 * sizeof(int)));
    check(cudaMalloc(reinterpret_cast<void**>(&key), sizeof(unsigned long long)));
    check(cudaMalloc(reinterpret_cast<void**>(&labels),512*512*sizeof(int)));
    check(cudaMalloc(reinterpret_cast<void**>(&components),512*512*sizeof(crosshair::CentroidComponent)));

    check(cudaMemcpy(device_image, image.data(), image.size(), cudaMemcpyHostToDevice));
    check(cudaMemcpy(bands, &band, sizeof(band), cudaMemcpyHostToDevice));
    check(cudaMemset(result, 0, 4 * sizeof(int)));
    check(cudaMemset(key, 0, sizeof(unsigned long long)));
    launch_crosshair_hsv_reduce_bgr_u8(
        device_image, static_cast<size_t>(side) * 3, side, side,
        roi_x, roi_y, roi_w, roi_h, {roi_x, roi_y, roi_w, roi_h}, bands, 1, result, key, mask, scratch,
        labels, components,
        close_radius, min_pixels, reference_x, reference_y, algorithm, nullptr);
    check(cudaGetLastError());
    int out[4]{};
    check(cudaMemcpy(out, result, sizeof(out), cudaMemcpyDeviceToHost));

    check(cudaFree(key));
    check(cudaFree(labels));
    check(cudaFree(components));
    check(cudaFree(result));
    check(cudaFree(bands));
    check(cudaFree(scratch));
    check(cudaFree(mask));
    check(cudaFree(device_image));
    return {out[1], out[2], out[3]};
}

void red_pixel(std::vector<unsigned char>& image, int side, int x, int y)
{
    const size_t p = (static_cast<size_t>(y) * side + x) * 3;
    image[p] = 0;
    image[p + 1] = 0;
    image[p + 2] = 255;
}

}

int main()
{
    constexpr int side = 320;
    std::vector<unsigned char> image(static_cast<size_t>(side) * side * 3, 0);
    for (int y = 148; y <= 152; ++y)
        for (int x = 148; x <= 152; ++x)
            red_pixel(image, side, x, y);
    Result hit = detect(image, side, 130, 130, 40, 40, 0);
    if (hit.count != 25 || hit.x / hit.count != 150 || hit.y / hit.count != 150)
        return 2;

    std::fill(image.begin(), image.end(), 0);
    for (int y = 148; y <= 150; ++y)
        for (int x = 148; x <= 150; ++x)
            if (x != 149 || y != 149) red_pixel(image, side, x, y);
    const Result open_hole = detect(image, side, 130, 130, 40, 40, 0);
    const Result closed_hole = detect(image, side, 130, 130, 40, 40, 1);
    if (open_hole.count != 8 || closed_hole.count != 8) // Close radius does not manufacture pixels.
        return 3;

    std::fill(image.begin(), image.end(), 0);
    for (int y = 249; y <= 251; ++y)
        for (int x = 249; x <= 251; ++x)
            red_pixel(image, side, x, y);
    hit = detect(image, side, 0, 0, 300, 300, 0);
    if(hit.count)return 4; // Current optic classifier rejects far-away scene dots.
    hit = detect(image, side, 0, 0, 300, 300, 0, 250, 250);
    if (hit.count != 9 || hit.x / hit.count != 250 || hit.y / hit.count != 250)
        return 4;

    std::fill(image.begin(), image.end(), 0);
    for (int y = 148; y <= 152; ++y)
        for (int x = 138; x <= 142; ++x)
            red_pixel(image, side, x, y);
    for (int y = 148; y <= 152; ++y)
        for (int x = 178; x <= 182; ++x)
            red_pixel(image, side, x, y);
    hit = detect(image, side, 120, 130, 80, 40, 0, 180, 150);
    if (hit.count != 25 || hit.x / hit.count != 180 || hit.y / hit.count != 150)
        return 5;

    std::fill(image.begin(), image.end(), 0);
    for (int y = 144; y <= 156; ++y)
        for (int x = 144; x <= 156; ++x)
            red_pixel(image, side, x, y);
    hit = detect(image, side, 130, 130, 40, 40, 0, 150, 150, 150);
    if (hit.count != 0) // A large block is not an optical dot, even with a high pixel threshold.
        return 6;

    std::fill(image.begin(), image.end(), 0);
    red_pixel(image, side, 140, 150);
    red_pixel(image, side, 160, 150);
    red_pixel(image, side, 150, 140);
    red_pixel(image, side, 150, 160);
    hit = detect(image, side, 130, 130, 40, 40, 7, 150, 150, 4, 1);
    if (hit.count != 0) return 7; // Four isolated pixels are not an optical shape.
    std::fill(image.begin(), image.end(), 0);
    hit = detect(image, side, 130, 130, 40, 40, 0, 150, 150, 4, 1);
    if (hit.count != 0) return 8;
    red_pixel(image, side, 140, 150);
    red_pixel(image, side, 141, 151);
    hit = detect(image, side, 130,130,40,40,7,150,150,2,1,{170,10,80,255,80,255});
    if (hit.count != 0) return 9; // Two diagonal pixels are rejected by shape validation.
    std::fill(image.begin(),image.end(),0);
    for (int y=149;y<=151;++y) for (int x=149;x<=151;++x) {
        const size_t pixel = (y * side + x) * 3;
        image[pixel+1]=5; image[pixel+2]=255; // Integer HSV truncates H to 0.
    }
    hit = detect(image,side,130,130,40,40,7,150,150,2,1,{0,0,255,255,255,255});
    if(hit.count!=9 || hit.x!=1350 || hit.y!=1350)return 10;
    for(int bg : {130,190}) {
        std::fill(image.begin(),image.end(),0);
        for(int y=159;y<=161;++y) for(int x=159;x<=161;++x)red_pixel(image,side,x,y);
        for(int y=156;y<=164;++y) for(int x=bg-4;x<=bg+4;++x)red_pixel(image,side,x,y);
        hit=detect(image,side,110,110,100,100,0,160,160,4,1);
        if(hit.count!=9 || hit.x!=1440 || hit.y!=1440)return 11;
    }
    std::fill(image.begin(),image.end(),0);
    for(int y=159;y<=161;++y) for(int x : {159,160,161,178,179,180})red_pixel(image,side,x,y);
    hit=detect(image,side,110,110,100,100,0,160,160,4,1);
    if(hit.count!=9 || hit.x!=1440 || hit.y!=1440)return 12;
    std::fill(image.begin(),image.end(),0);
    red_pixel(image,side,160,160);
    hit=detect(image,side,110,110,100,100,0,160,160,1,1);
    if(hit.count)return 13;
    for(int y=0;y<side;++y)for(int x=0;x<side;++x)red_pixel(image,side,x,y);
    hit=detect(image,side,0,0,side,side,0,160,160,4,1);
    if(hit.count)return 14;
    std::fill(image.begin(),image.end(),0);
    for(int y=159;y<=161;++y)for(int x=110;x<=115;++x)red_pixel(image,side,x,y);
    hit=detect(image,side,110,110,100,100,0,160,160,4,1);
    if(hit.count)return 15;
    std::fill(image.begin(),image.end(),0);
    for(int y=169;y<=171;++y)for(int x=159;x<=161;++x)red_pixel(image,side,x,y);
    hit=detect(image,side,110,110,100,100,0,160,160,4,1);
    if(hit.count!=9 || hit.x!=1440 || hit.y!=1530)return 16;
    hit=detect(image,side,110,110,100,100,0,160,160,10,1);
    if(hit.count)return 17;
    // Actual CUDA/CPU parity on a compact dot with a matching thin tail.
    std::fill(image.begin(),image.end(),0);
    for(int y=159;y<=161;++y)for(int x=159;x<=161;++x)red_pixel(image,side,x,y);
    for(int x=162;x<188;++x)red_pixel(image,side,x,160);
    hit=detect(image,side,140,130,40,40,0,160,160,4,0);
    const crosshair::UnifiedBand red{0,10,80,255,80,255,0};
    const auto cpu=crosshair::compactReticleDetectCpu(image.data(),side*3,side,side,
        {140,130,40,40},&red,1,4);
    if(!cpu.found || hit.count!=cpu.count || hit.x!=cpu.sumX || hit.y!=cpu.sumY)return 18;
    std::fill(image.begin(),image.end(),0);
    for(int x=142;x<178;++x)red_pixel(image,side,x,160);
    hit=detect(image,side,140,130,40,40,0,160,160,4,0);
    if(hit.count)return 19; // Nonempty mask with no valid candidate must emit no GPU hit.
    // Use the actual picker-generated palette on both CUDA detection methods.
    const auto picked=crosshair::PickedColorBands(0,85,240).front();
    const GpuHsvBand pickedGpu{picked.h_low,picked.h_high,picked.s_min,picked.s_max,picked.v_min,picked.v_max,0};
    std::fill(image.begin(),image.end(),0);
    for(int y=159;y<=161;++y)for(int x=159;x<=161;++x)red_pixel(image,side,x,y);
    for(int algorithm : {0,1}) {
        hit=detect(image,side,140,130,40,40,0,160,160,4,algorithm,pickedGpu);
        if(hit.count!=9 || hit.x!=1440 || hit.y!=1440)return 20+algorithm;
    }
    for(bool dark : {false,true}) {
        const int size=dark ? 240 : 160, center=size/2;
        std::vector<unsigned char> neutral(size*size*3,dark ? 80 : 0);
        const auto paint=[&](int x,int y,unsigned char value) {
            auto* p=neutral.data()+(y*size+x)*3; p[0]=p[1]=p[2]=value;
        };
        for(int d=dark ? 45 : 25;d<=(dark ? 100 : 60);++d) {
            paint(center-d,center,dark ? 0 : 255);
            paint(center+d,center,dark ? 0 : 255);
            paint(center,center+(dark ? d : -d),dark ? 0 : 255);
        }
        if(!dark) for(int y=82;y<=94;++y)for(int x=75;x<=85;++x)paint(x,y,255);
        const auto b=crosshair::PickedColorBands(dark ? 100 : 75,dark ? 20 : 10,dark ? 10 : 230).front();
        const GpuHsvBand gpu{b.h_low,b.h_high,b.s_min,b.s_max,b.v_min,b.v_max,0};
        const crosshair::UnifiedBand cpuBand{b.h_low,b.h_high,b.s_min,b.s_max,b.v_min,b.v_max,0};
        hit=detect(neutral,size,0,0,size,size,0,center,center,4,0,gpu);
        const auto expected=crosshair::compactReticleDetectCpu(neutral.data(),size*3,size,size,
            {0,0,size,size},&cpuBand,1,4);
        if(!expected.found || hit.count!=expected.count || hit.x!=expected.sumX ||
            hit.y!=expected.sumY || hit.x!=center*hit.count || hit.y!=center*hit.count)return dark ? 23 : 22;
    }
    for (int algorithm : {0, 1}) for (bool broadSplash : {false, true}) {
        std::fill(image.begin(), image.end(), 0);
        for (int y=159;y<=161;++y) for (int x=159;x<=161;++x) red_pixel(image, side, x, y);
        for (int y=broadSplash ? 159 : 156;y<=(broadSplash ? 161 : 164);++y)
            for (int x=broadSplash ? 162 : 165;x<=176;++x)
                image[(y*side+x)*3+2]=120;
        const auto candidate = detect(image,side,140,130,40,40,0,160,160,4,algorithm);
        if (broadSplash ? candidate.count!=0 :
            candidate.count!=9 || candidate.x!=1440 || candidate.y!=1440) return 28+algorithm;
    }
    // The restored/OpenCV algorithms use a same-frame GPU ROI download. Verify
    // pitched copies and global coordinates against their full-frame CPU path.
    cv::Mat source(100, 120, CV_8UC3, cv::Scalar(0, 0, 0));
    cv::rectangle(source, {59, 49, 5, 5}, {0, 0, 255}, cv::FILLED);
    unsigned char* device = nullptr;
    size_t pitch = 0;
    check(cudaMallocPitch(reinterpret_cast<void**>(&device), &pitch, source.cols * 3, source.rows));
    check(cudaMemcpy2D(device, pitch, source.data, source.step, source.cols * 3,
                       source.rows, cudaMemcpyHostToDevice));
    crosshair::CrosshairDetector detector;
    crosshair::CrosshairDetectorSettings settings;
    settings.enabled = true; settings.rect_w = 40; settings.rect_h = 40;
    settings.colors = crosshair::default_red_bands();
    cudaStream_t stream = nullptr;
    check(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking));
    for (int algorithm : {2, 3}) {
        settings.algorithm = algorithm;
        const auto roi = crosshair::crosshair_search_roi(source.size(), settings);
        cv::Mat cropped(roi.size(), CV_8UC3);
        check(cudaMemcpy2DAsync(cropped.data, cropped.step, device + roi.y * pitch + roi.x * 3,
            pitch, roi.width * 3, roi.height, cudaMemcpyDeviceToHost, stream));
        check(cudaStreamSynchronize(stream));
        const auto cpu = detector.detect(source, settings);
        const auto gpu = detector.detect_region(cropped, source.size(), settings);
        if (!cpu || !gpu || cv::norm(*cpu - *gpu) > 0.001) return 24 + algorithm;
    }
    check(cudaStreamDestroy(stream));
    check(cudaFree(device));
    std::puts("crosshair GPU tests passed");
    return 0;
}
