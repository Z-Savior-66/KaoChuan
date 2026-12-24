#include "runtime/kx_diagnostics.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

namespace kx=runtime::kx;
static int64_t now(){return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static std::string read(const std::filesystem::path& p){std::ifstream in(p,std::ios::binary);assert(in);return {std::istreambuf_iterator<char>(in),{}};}
static kx::Status saved(){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(std::chrono::steady_clock::now()<deadline){const auto s=kx::status();if(!s.active&&!s.saving){assert(s.error.empty());assert(!s.report.empty());return s;}std::this_thread::sleep_for(std::chrono::milliseconds(5));}
    assert(false&&"export timeout");return {};
}
int main(int argc,char** argv){
    const auto root=std::filesystem::absolute(argc>1?argv[1]:"kx-fixtures");
    const auto parent=root/("run_"+std::to_string(now()));
    assert(!kx::enabled());
    kx::missingFrame(now(),"disabled");assert(kx::status().received==0);
    assert(kx::start(parent));assert(!kx::start(parent));
    constexpr int w=64,h=48,stride=68;
    std::vector<uint8_t> pixels(stride*h*3/2,32);
    int64_t firstVisible=0,firstDetection=0,firstMove=0;
    for(int i=0;i<90;++i){
        std::this_thread::sleep_for(std::chrono::milliseconds(4));const auto cap=now();
        if(i>=40){pixels[20*stride+32]=240;if(!firstVisible)firstVisible=cap;}
        kx::frame(pixels.data(),pixels.size(),{w,h,stride,kx::PixelFormat::Nv12},cap,"fixture");
        kx::Box box{24,16,12,24,.9f,2};
        if(i==42)firstDetection=cap;
        // Frame 40 is visible but intentionally never consumed by inference.
        if(i!=40)kx::inference(cap,i+1,w,h,5,0,i>=42?&box:nullptr,i>=42?1:0);
        kx::ControlRecord c;c.captureNs=cap;c.sequence=i+1;c.fresh=true;c.crossFresh=true;
        c.hotkey=0;c.candidates=i>=42;c.hasTarget=i>=43;c.engaged=i>=43;c.ready=i>=43;c.targetId=i>=43?1:-1;
        c.gate=i>=43?"ready":"not_engaged";kx::control(c);kx::control(c); // repeated ticks coalesce
        if(i==41)kx::send(cap,8,0,false,now(),now());
        if(i==43){firstMove=cap;kx::send(cap,8,0,true,now(),now());}
        if(i==44)kx::send(cap,8,0,true,now(),now());
    }
    assert(!std::filesystem::exists(parent)); // no writes while recording
    const auto live=kx::status();assert(live.received==90&&live.images==90&&live.clips==1&&live.sends==3&&live.controls==90);
    kx::stop();const auto s=saved();assert(s.clips==1&&s.dropped==0);
    const auto dir=s.report.parent_path();
    const auto caps=read(dir/"capture.csv"),dets=read(dir/"detections.csv"),controls=read(dir/"control.csv"),sends=read(dir/"sends.csv"),html=read(s.report);
    assert(caps.find(std::to_string(firstVisible))!=std::string::npos);
    assert(dets.find(std::to_string(firstVisible))==std::string::npos);
    assert(dets.find(std::to_string(firstDetection))!=std::string::npos);
    assert(sends.find(std::to_string(firstMove))!=std::string::npos);
    assert(html.find("dropped\":0")!=std::string::npos&&html.find("const data=")!=std::string::npos);
    const auto bmp=read(dir/"frames"/("f_"+std::to_string(firstVisible)+".bmp"));
    assert(bmp.substr(0,2)=="BM"&&bmp.size()==1078+w*h);
    assert(uint8_t(bmp[1078+(h-1-20)*w+32])==240); // padded input, correct orientation
    assert(!kx::enabled());
    puts("Kx: first visible frame survives skipped inference; detections, controls, failed/successful sends and BMP pixels correlate; no live writes");

    assert(kx::start(parent));
    const auto cap=now();std::vector<uint8_t> rgb(4*3*2);
    // Bottom-up BGRA: physical bottom red, physical top green.
    for(int x=0;x<3;++x){rgb[x*4+2]=255;rgb[12+x*4+1]=255;}
    kx::frame(rgb.data(),rgb.size(),{3,2,-12,kx::PixelFormat::Bgra32},cap,"rgb_fixture");
    kx::frame(rgb.data(),1,{3,2,12,kx::PixelFormat::Bgra32},now(),"truncated_fixture");
    kx::missingFrame(now(),"unsupported_fixture");
    kx::stop();const auto rgbStatus=saved();assert(rgbStatus.images==1&&rgbStatus.dropped==2);
    const auto rgbBmp=read(rgbStatus.report.parent_path()/"frames"/("f_"+std::to_string(cap)+".bmp"));
    assert(uint8_t(rgbBmp[1078])==77&&uint8_t(rgbBmp[1082])==149);
    puts("Kx: bottom-up BGRA luminance, BMP padding, truncated/unsupported samples, empty-movement export and restart passed");

    assert(kx::start(parent));
    std::atomic<int64_t> latest{0};
    std::thread producer([&]{
        std::vector<uint8_t> large(640*480*3/2,64);
        for(int i=0;i<48;++i){const auto cap=now();latest=cap;
            kx::frame(large.data(),large.size(),{640,480,640,kx::PixelFormat::Nv12},cap,"concurrent_fixture");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    });
    std::thread consumer([&]{for(int i=0;i<96;++i){const auto cap=latest.load();
        kx::inference(cap,i,640,480,5,0,nullptr,0);kx::ControlRecord c;c.captureNs=cap;c.sequence=i;kx::control(c);
        std::this_thread::sleep_for(std::chrono::microseconds(500));}});
    // Stop while a producer may be copying outside the recorder mutex.
    std::this_thread::sleep_for(std::chrono::milliseconds(35));kx::stop();producer.join();consumer.join();
    const auto concurrent=saved();assert(concurrent.received>=concurrent.images&&concurrent.images>0);
    puts("Kx: concurrent acquisition/inference/control and stop during image copy passed");

    assert(kx::start(parent,1));saved();assert(!kx::enabled());
    puts("Kx: automatic stop/export passed");
    // Export failure is surfaced and a later session can restart successfully.
    std::filesystem::create_directories(parent);const auto blocked=parent/"not_a_directory";
    {std::ofstream file(blocked);file<<"file";}
    assert(kx::start(blocked));kx::stop();
    while(kx::status().saving)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(!kx::status().error.empty()&&kx::status().report.empty());
    assert(kx::start(parent));kx::stop();saved();kx::shutdown();
    puts("Kx: export error reporting and restart passed");
    return 0;
}
