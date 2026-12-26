#pragma once
#include "crosshair/fast_component_crosshair.h"
#include <fstream>
#include <filesystem>
#include <chrono>
#include <thread>

inline void runFastCases(){
    runtime::g_active_hotkey_index=0;
    crosshair::CrosshairDetector detector;
    crosshair::CrosshairDetectorSettings s;s.enabled=true;s.algorithm=4;s.rect_w=100;s.rect_h=256;s.offset_y=20;
    s.colors=crosshair::default_red_bands();s.min_pixel_count=4;s.close_radius=1;
    auto blank=[](int v=35){return cv::Mat(320,320,CV_8UC3,cv::Scalar::all(v));};
    auto configFor=[](const crosshair::CrosshairDetectorSettings& s){
        Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;cfg.crosshair_algorithm=4;
        cfg.crosshair_rect_w=s.rect_w;cfg.crosshair_rect_h=s.rect_h;cfg.crosshair_offset_y=s.offset_y;
        cfg.crosshair_min_pixel_count=s.min_pixel_count;cfg.crosshair_close_radius=s.close_radius;
        for(const auto& b:s.colors){CrosshairColorProfileConfig c;c.enabled=b.enabled;c.h_low=b.h_low;c.h_high=b.h_high;
            c.s_min=b.s_min;c.s_max=b.s_max;c.v_min=b.v_min;c.v_max=b.v_max;c.exact_hsv=b.exact_hsv;cfg.crosshair_colors.push_back(c);}
        return cfg;
    };
    GpuImage gpu;
    const auto check=[&](const cv::Mat& f,std::optional<cv::Point2f> expected,const char* why){
        const auto hit=detector.detect(f,s);runtime_config::set(configFor(s));
        const auto region=crosshair::crosshair_search_roi(f.size(),s);
        const auto cropped=detector.detect_region(f(region),f.size(),s);
        require(bool(cropped)==bool(hit)&&(!hit||cv::norm(*cropped-*hit)<.001),"cropped input keeps global coordinates");
        require(gpu.upload(f.data,f.rows,f.cols,3,f.step),"fifth GPU fixture upload");
        const auto device=crosshair_runtime::process_gpu_frame(gpu);
        if(bool(hit)!=bool(expected)||(hit&&cv::norm(*hit-*expected)>2.1)){
            std::cerr<<"fifth fixture "<<why<<" hit="<<bool(hit);if(hit)std::cerr<<" x="<<hit->x<<" y="<<hit->y;
            if(expected)std::cerr<<" expected="<<expected->x<<','<<expected->y;std::cerr<<'\n';require(false,why);}
        if(device.valid!=bool(hit)||(hit&&std::hypot(device.x-hit->x,device.y-hit->y)>=.001))
            std::cerr<<"parity "<<why<<" CPU="<<bool(hit)<<" CPU point="<<(hit?hit->x:-1)<<','<<(hit?hit->y:-1)<<" GPU="<<device.valid<<" GPU point="<<device.x<<','<<device.y<<'\n';
        require(device.valid==bool(hit)&&(!hit||std::hypot(device.x-hit->x,device.y-hit->y)<.001),"fifth CPU/GPU parity");
    };
    cv::Mat frame=blank();cv::rectangle(frame,{158,148,5,5},{0,0,255},-1);check(frame,{{160,150}},"dot");
    frame=blank();cv::line(frame,{154,150},{166,150},{0,0,255});cv::line(frame,{160,144},{160,156},{0,0,255});check(frame,{{160,150}},"thin cross");
    frame=blank();cv::circle(frame,{160,150},8,{0,0,255});check(frame,{{160,150}},"hollow ring");
    frame=blank();cv::line(frame,{154,154},{160,148},{0,0,255});cv::line(frame,{160,148},{166,154},{0,0,255});check(frame,{{160,151}},"chevron");
    frame=blank();cv::line(frame,{154,148},{166,148},{0,0,255});cv::line(frame,{160,148},{160,156},{0,0,255});check(frame,{{160,150}},"T reticle");
    frame=blank();cv::line(frame,{155,144},{155,156},{0,0,255});cv::line(frame,{155,156},{165,156},{0,0,255});check(frame,{{157.39f,152.61f}},"asymmetric L reticle");
    frame=blank();
    for(int x:{151,165})for(int y:{141,155}){cv::line(frame,{x,y},{x+4,y},{0,0,255});cv::line(frame,{x,y},{x,y+4},{0,0,255});}
    check(frame,{{159.11f,149.11f}},"four separated corner strokes");
    const auto roi=crosshair::crosshair_search_roi(frame.size(),s);
    for(int y:{roi.y+3,roi.y+roi.height/2,roi.y+roi.height-4})for(int x:{roi.x+3,roi.x+roi.width/2,roi.x+roi.width-4}){
        frame=blank();cv::rectangle(frame,{x-2,y-2,5,5},{0,0,255},-1);check(frame,{{float(x),float(y)}},"complete ROI including edges");}
    frame=blank();check(frame,{},"blank image");
    frame=blank();cv::rectangle(frame,{120,190,80,4},{0,0,255},-1);check(frame,{},"scope decoration bar");
    frame=blank();cv::rectangle(frame,{148,142,26,26},{0,0,255},-1);check(frame,{},"large solid color patch");
    frame=blank();cv::rectangle(frame,{148,148,5,5},{0,0,255},-1);cv::rectangle(frame,{168,148,5,5},{0,0,255},-1);check(frame,{},"ambiguous equal dots");
    frame=blank();cv::rectangle(frame,{158,148,5,5},{0,0,255},-1);cv::rectangle(frame,{120,190,80,4},{0,0,255},-1);check(frame,{{160,150}},"dot with scope decoration");
    s.min_pixel_count=26;frame=blank();cv::rectangle(frame,{158,148,5,5},{0,0,255},-1);check(frame,{},"raw-pixel minimum");s.min_pixel_count=4;
    s.min_pixel_count=1;frame=blank();frame.at<cv::Vec3b>(150,160)={0,0,255};check(frame,{{160,150}},"explicit single-pixel threshold");s.min_pixel_count=4;
    for(const auto size:{cv::Size{640,480},cv::Size{320,224},cv::Size{256,192}}){
        frame=cv::Mat(size,CV_8UC3,cv::Scalar::all(35));const cv::Point center(size.width/2,size.height/2);
        cv::rectangle(frame,{center.x-2,center.y-2,5,5},{0,0,255},-1);check(frame,{cv::Point2f(center)},"adaptive rectangular CPU/GPU input");}
    for(bool dark:{false,true}){
        crosshair::CrosshairColorBand b;b.h_low=0;b.h_high=179;b.s_min=0;b.s_max=dark?255:35;b.v_min=dark?0:200;b.v_max=dark?100:255;b.exact_hsv=true;s.colors={b};
        frame=blank(dark?200:35);cv::line(frame,{154,150},{166,150},cv::Scalar::all(dark?0:245));cv::line(frame,{160,144},{160,156},cv::Scalar::all(dark?0:245));
        check(frame,{{160,150}},dark?"black etched reticle":"white reticle");
    }
    s.colors=crosshair::default_red_bands();
    const auto videoRoot=std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path()/"build/crosshair-video-20261021/all";
    const auto report=videoRoot.parent_path().parent_path()/"crosshair-range-tests/fast-video.csv";
    std::filesystem::create_directories(report.parent_path());
    std::ofstream csv(report);csv<<"frame,cpu_hit,x,y,gpu_hit,gpu_x,gpu_y,cpu_ms,gpu_ms\n";
    int replayed=0,near=0;double maxJump=0;std::optional<cv::Point2f> previous;
    for(int id=345;id<=374;++id){
        char name[32];std::snprintf(name,sizeof(name),"f%05d.jpg",id);const auto full=cv::imread((videoRoot/name).string());if(full.empty())continue;
        const auto crop=full(cv::Rect(full.cols/2-160,full.rows/2-160,320,320)).clone();
        auto start=std::chrono::steady_clock::now();const auto p=detector.detect(crop,s);
        const double cpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        runtime_config::set(configFor(s));require(gpu.upload(crop.data,320,320,3,crop.step),"replay upload");
        start=std::chrono::steady_clock::now();const auto g=crosshair_runtime::process_gpu_frame(gpu);
        const double gpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        require(g.valid==bool(p)&&(!p||std::hypot(g.x-p->x,g.y-p->y)<.001),"video CPU/GPU parity");
        if(p){if(previous)maxJump=std::max(maxJump,cv::norm(*p-*previous));previous=p;if(p->x>=150&&p->x<=170&&p->y>=110&&p->y<=190)++near;}
        csv<<id<<','<<bool(p)<<','<<(p?p->x:-1)<<','<<(p?p->y:-1)<<','<<g.valid<<','<<g.x<<','<<g.y<<','<<cpuMs<<','<<gpuMs<<'\n';++replayed;
    }
    if(replayed){std::cout<<"fifth replay: near reticle="<<near<<'/'<<replayed<<" max_step_px="<<maxJump<<'\n';require(near==replayed,"video must not switch to the lower scope decoration");}
    frame=blank();cv::rectangle(frame,{158,148,5,5},{0,0,255},-1);runtime_config::set(configFor(s));require(gpu.upload(frame.data,320,320,3,frame.step),"benchmark upload");
    std::vector<double> cpuTimes,gpuTimes;
    for(int i=-5;i<120;++i){auto t=std::chrono::steady_clock::now();auto p=detector.detect(frame,s);double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();if(i>=0)cpuTimes.push_back(ms);
        t=std::chrono::steady_clock::now();auto g=crosshair_runtime::process_gpu_frame(gpu);ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();if(i>=0)gpuTimes.push_back(ms);require(p&&g.valid,"benchmark detects reticle");}
    std::sort(cpuTimes.begin(),cpuTimes.end());std::sort(gpuTimes.begin(),gpuTimes.end());
    std::cout<<"fifth 100x256: CPU median_ms="<<cpuTimes[60]<<" p95="<<cpuTimes[114]<<" GPU-resident pipeline median_ms="<<gpuTimes[60]<<" p95="<<gpuTimes[114]<<'\n';
    for(int side:{256,512}){
        s.rect_w=s.rect_h=side;const cv::Mat large(640,640,CV_8UC3,cv::Scalar::all(35));frame=large.clone();cv::rectangle(frame,{318,318,5,5},{0,0,255},-1);
        runtime_config::set(configFor(s));require(gpu.upload(frame.data,640,640,3,frame.step),"large ROI upload");
        std::vector<double> measured;
        for(int i=-3;i<32;++i){const auto t=std::chrono::steady_clock::now();const auto p=crosshair_runtime::process_gpu_frame(gpu);
            const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
            require(p.valid&&std::hypot(p.x-320,p.y-320)<.1,"large ROI coordinates");if(i>=0)measured.push_back(ms);}
        std::sort(measured.begin(),measured.end());std::cout<<"fifth "<<side<<'x'<<side<<" GPU-resident pipeline median_ms="<<measured[16]<<" p95="<<measured[30]<<'\n';
    }
    s.rect_w=100;s.rect_h=256;frame=blank();cv::rectangle(frame,{158,148,5,5},{0,0,255},-1);
    {
        s.rect_w=s.rect_h=40;runtime_config::set(configFor(s));require(gpu.upload(frame.data,320,320,3,frame.step),"small ROI timing upload");
        std::vector<double> cpu,gput;
        for(int i=-20;i<500;++i){auto t=std::chrono::steady_clock::now();auto p=detector.detect(frame,s);const auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count();
            t=std::chrono::steady_clock::now();auto g=crosshair_runtime::process_gpu_frame(gpu);const auto gu=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count();require(p&&g.valid,"small ROI detects reticle");if(i>=0){cpu.push_back(us);gput.push_back(gu);}}
        std::sort(cpu.begin(),cpu.end());std::sort(gput.begin(),gput.end());std::cout<<"fifth 40x40: CPU median_us="<<cpu[250]<<" p95="<<cpu[475]<<" GPU-resident pipeline median_us="<<gput[250]<<" p95="<<gput[475]<<'\n';s.rect_w=100;s.rect_h=256;
    }
    runtime_config::set(configFor(s));require(gpu.upload(frame.data,320,320,3,frame.step),"worker test upload");
    // The two live color workers own independent CUDA readback resources.
    std::atomic<int> workerFailures{0};
    const auto worker=[&](){for(int i=0;i<8;++i){const auto p=crosshair_runtime::process_gpu_frame(gpu);
        if(!p.valid||std::hypot(p.x-160,p.y-150)>.1)++workerFailures;}};
    std::thread one(worker),two(worker);one.join();two.join();
    require(workerFailures==0,"worker-local CUDA state survives concurrent use and thread cleanup");
    std::cout<<"PASS fifth shapes, full range, background rejection, palette modes, raw-pixel minimum, video replay and CPU/GPU parity.\n";
}
