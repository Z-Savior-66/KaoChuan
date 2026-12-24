#include "crosshair/crosshair_runtime.h"
#include "runtime/config_snapshot.h"
#include "runtime/active_hotkey.h"
#include "detector/detection_buffer.h"
#include "config/config.h"
#include "mem/gpu_image.h"
#include <cstdlib>
#include <iostream>
#include "runtime/crosshair_frequency.h"
DetectionBuffer detectionBuffer;
namespace runtime { std::atomic<int> g_active_hotkey_index{0}; }
namespace runtime_config {
std::shared_ptr<const Config> current;
std::shared_ptr<const Config> read(){return std::atomic_load(&current);}
void set(const Config& cfg){std::atomic_store(&current,std::make_shared<const Config>(cfg));}
}
void require(bool ok,const char* why){if(!ok){std::cerr<<"FAIL runtime: "<<why<<'\n';std::exit(1);}}
runtime::FrameContext context(uint64_t seq,int width=320,int height=320){return {seq,int64_t(seq)*1000000,width,height,true};}
#include "test_fast_cases.h"
#include "test_template_cases.h"
#include "test_hotkey_cases.h"
#include "test_gallery_templates.h"
int main(){
    // Both retained-frame backends must receive the profile's switch. Exercise
    // a center outside the old +/-12px optical area and a configured boundary.
    for(int algorithm:{0,1})for(int x:{125,120}) {
        Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;
        cfg.hotkeys[0].crosshair_profile_configured=true;
        auto& p=cfg.hotkeys[0].crosshair;p.crosshair_algorithm=algorithm;
        p.crosshair_rect_w=80;p.crosshair_rect_h=96;p.crosshair_offset_y=20;
        CrosshairColorProfileConfig band;band.h_low=0;band.h_high=10;band.s_min=120;band.v_min=80;band.exact_hsv=true;p.crosshair_colors={band};
        cv::Mat sample(320,320,CV_8UC3,cv::Scalar::all(35));
        cv::rectangle(sample,{x-1,119,3,3},{0,0,255},-1);
        GpuImage gpu;require(gpu.upload(sample.data,320,320,3,sample.step),"full-range GPU upload");
        require(cudaDeviceSynchronize()==cudaSuccess,"full-range upload ready");
        for(bool enabled:{false,true,false}) {
            p.crosshair_full_range=enabled;runtime_config::set(cfg);crosshair_runtime::reset_frame_search();
            const auto cpu=crosshair_runtime::process_frame(sample,context(1).captured_ns,true);
            const auto device=crosshair_runtime::process_gpu_frame(gpu);
            require(cpu.valid==enabled&&device.valid==enabled,"full-range ON finds edge; OFF restores original optical exclusion");
            if(enabled)require(std::hypot(cpu.x-x,cpu.y-120)<.01&&std::hypot(cpu.x-device.x,cpu.y-device.y)<.01,"CPU/GPU full-range boundary centers match");
        }
    }
    cv::Mat dot(320,320,CV_8UC3,cv::Scalar::all(35)),blank=dot.clone();
    cv::rectangle(dot,{158,148,5,5},{0,0,255},-1);
    GpuImage image;require(image.upload(dot.data,320,320,3,dot.step),"GPU upload");
    require(cudaDeviceSynchronize()==cudaSuccess,"GPU upload completion");
    for(int algorithm=0;algorithm<5;++algorithm)for(bool oldOptions:{false,true}){
        Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;
        cfg.crosshair_algorithm=algorithm;cfg.crosshair_rect_w=cfg.crosshair_rect_h=64;
        CrosshairColorProfileConfig band;band.h_low=0;band.h_high=10;band.s_min=120;band.v_min=80;band.exact_hsv=true;
        cfg.crosshair_colors={band};
        // Scheduling does not change the original raw algorithm coordinates.
        cfg.crosshair_optimization_enabled=oldOptions;cfg.crosshair_force_new_result=oldOptions;
        cfg.crosshair_require_same_frame=oldOptions;cfg.crosshair_frequency_enabled=oldOptions;
        cfg.crosshair_cache_frames=oldOptions?0:120;cfg.crosshair_frequency_multiplier=oldOptions?16:.1;
        runtime_config::set(cfg);
        require(crosshair_runtime::same_frame_crosshair_active()&&!crosshair_runtime::cpu_path_active(),"original color/laser dispatch");
        const auto cpu=crosshair_runtime::process_frame(dot,context(1).captured_ns,true);
        const auto gpu=crosshair_runtime::process_gpu_frame(image);
        require(cpu.valid&&gpu.valid&&std::hypot(cpu.x-160,cpu.y-150)<2.2&&std::hypot(cpu.x-gpu.x,cpu.y-gpu.y)<.01,
            "four original algorithms preserve CPU/GPU coordinates regardless of obsolete options");
        require(!crosshair_runtime::process_frame(blank,context(2).captured_ns,true).valid,"current blank image is a MISS");
    }
    for(int algorithm=0;algorithm<5;++algorithm)for(bool gpu:{false,true}){
        Config cfg;cfg.hotkeys.resize(1);cfg.hotkeys[0].crosshair_detect_enabled=true;
        cfg.crosshair_algorithm=algorithm;cfg.crosshair_rect_w=cfg.crosshair_rect_h=64;
        CrosshairColorProfileConfig band;band.h_low=0;band.h_high=10;band.s_min=120;band.v_min=80;band.exact_hsv=true;
        cfg.crosshair_colors={band};
        for(bool force:{false,true})for(bool frequency:{false,true}){
            cfg.crosshair_force_new_result=force;cfg.crosshair_frequency_enabled=frequency;
            cfg.crosshair_frequency_multiplier=.1;cfg.capture_fps=1;
            runtime_config::set(cfg);crosshair_runtime::reset_frame_search();
            const auto initial=crosshair_runtime::for_inference_frame(dot,gpu?image:GpuImage{},context(1));
            require(initial.valid==force,"force ON searches; OFF does not secretly execute inference-side work");
            require(crosshair_runtime::capture_frequency_active()==(!force||frequency),"capture worker activation matrix");
            if(force){
                require(initial.sameFrame(context(1)),"forced source identity");
                require(!crosshair_runtime::for_inference_frame(blank,{},context(2)).valid,"forced next image is a real MISS");
            }else{
                crosshair_runtime::process_capture_frame(dot,gpu?image:GpuImage{},context(1));
                auto ready=crosshair_runtime::for_inference_frame(blank,{},context(1));
                require(ready.valid&&ready.sameFrame(context(1)),"OFF consumes independently completed exact image");
                require(crosshair_runtime::for_inference_frame(blank,{},context(3)).frame.sequence==1,"bounded preceding result retains identity");
                require(!crosshair_runtime::for_inference_frame(blank,{},context(5)).valid,"async preceding hit expires after three capture frames");
                runtime_config::set(cfg);crosshair_runtime::reset_frame_search();
                crosshair_runtime::process_capture_frame(dot,gpu?image:GpuImage{},context(9));
                require(!crosshair_runtime::for_inference_frame(dot,{},context(8)).valid,"newer reticle cannot be paired to an older target frame");
            }
        }
    }
    runtime::CrosshairFrequency rate;rate.noteInference(1000000000);rate.noteInference(1010000000);
    require(std::abs(rate.targetHz(2,false,60)-200)<.001,"frequency uses measured inference rate");
    require(std::abs(rate.targetHz(.5,false,60)-50)<.001,"fractional frequency");
    require(std::abs(rate.targetHz(.5,true,60)-100)<.001,"force minimum frequency");
    for(double hz:{50.,100.,200.,400.}){
        rate.resetSearch();int count=0;
        for(int i=0;i<400;++i){const int64_t t=2000000000+int64_t(i)*2500000+(i%2?-20000:20000);if(rate.due(t,hz)){rate.searched(t,hz);++count;}}
        require(std::abs(count-int(hz))<=1,"capture jitter respects requested frequency");
    }
    runtime::CrosshairFrameHold hold;
    const auto f=context(100);
    runtime::FrameCrosshair hit{f,160,150,0,true};
    auto point=hold.resolve(f,hit,0,320,0,1);
    require(point.source==runtime::CrosshairFrameHold::Source::CurrentFrame,"same-image acquisition");
    for(uint64_t seq=101;seq<=103;++seq){
        point=hold.resolve(context(seq),{},0,320,0,int(seq));
        require(point.source==runtime::CrosshairFrameHold::Source::PreviousFrame&&point.y==150,"original three-frame hold");
        require(hold.resolve(context(seq),{},0,320,0,int(seq)+1).y==150,"reused image cannot age the hold");
    }
    point=hold.resolve(context(104),{},0,320,0,5);
    require(point.source==runtime::CrosshairFrameHold::Source::Center&&point.y==160,"fourth capture MISS returns to center");
    require(!hit.forDetection(context(101),0,320)&&!hit.forDetection(f,1,320),"wrong image/hotkey rejected");
    hold.reset();hold.resolve(f,hit,0,320,0,1);
    require(hold.resolve(context(105),{},0,320,0,2).source==runtime::CrosshairFrameHold::Source::Center,"capture gaps count toward original hold");
    hold.reset();
    require(hold.resolve(context(102),hit,0,320,0,1,320,true).source==runtime::CrosshairFrameHold::Source::PreviousFrame,"async control accepts bounded previous source");
    require(hold.resolve(context(103),hit,0,320,0,2,320,true).source==runtime::CrosshairFrameHold::Source::PreviousFrame,"borrow does not renew original age");
    require(hold.resolve(context(104),hit,0,320,0,3,320,true).source==runtime::CrosshairFrameHold::Source::Center,"borrow expires by original capture identity");
    const auto rect=context(200,640,480);
    runtime::FrameCrosshair rectangleHit{rect,320,240,0,true};
    hold.reset();point=hold.resolve(rect,rectangleHit,0,640,0,1,480);
    require(point.x==320&&point.y==240,"adaptive rectangular dimensions remain supported");
    point=hold.resolve(context(204,640,480),{},0,640,0,2,480);
    require(point.x==320&&point.y==240&&point.source==runtime::CrosshairFrameHold::Source::Center,"rectangular fallback center");
    require(!runtime::crosshairReplacementReady(99,50,50)&&runtime::crosshairReplacementReady(100,50,50),"original activation delay");
    runFastCases();
    runTemplateCases();
    runHotkeyColorCases();
    auditGalleryTemplates();
    Config laser;laser.hotkeys.resize(1);laser.hotkeys[0].laser_detect_enabled=true;runtime_config::set(laser);
    require(crosshair_runtime::cpu_path_active()&&!crosshair_runtime::same_frame_crosshair_active(),"laser retains its independent CPU route");
    runtime::g_active_hotkey_index=-1;
    require(!crosshair_runtime::same_frame_crosshair_active()&&!crosshair_runtime::cpu_path_active(),"inactive hotkey");
    std::cout<<"PASS five-algorithm CPU/GPU runtime, obsolete-option isolation, three-frame hold, image identity, activation and rectangular capture.\n";
}
