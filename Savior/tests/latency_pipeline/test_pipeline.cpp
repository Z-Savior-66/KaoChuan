#include "capture/raw_nv12_frame.h"
#include "runtime/frame_crosshair.h"
#include "runtime/same_frame_worker.h"
#include "runtime/pipeline_timings.h"
#include "crosshair/nv12_search_regions.h"
#include "runtime/latency_probe.h"
#include <cstdio>
#include <stdexcept>

#define CHECK(x) do{if(!(x))throw std::runtime_error(#x);++checks;}while(0)
int main(){setvbuf(stdout,nullptr,_IONBF,0);int checks=0;try{
    puts("Checking frame ownership");
    capture::RawNv12Frame raw;
    CHECK(raw.empty());
    auto storage=std::make_shared<std::vector<uint8_t>>(416*(416+208),42);
    raw={storage,416,416,416,0,0,416,416,12345};
    CHECK(!raw.empty());
    auto crop=raw.centerHeight(320);CHECK(crop.top==48&&crop.viewHeight==320);
    CHECK(!crop.empty()&&crop.storage==raw.storage);
    storage.reset();raw={};CHECK(!crop.empty()&&crop.storage->front()==42);
    auto invalid=crop;invalid.left=1;CHECK(invalid.empty());
    invalid=crop;invalid.viewHeight=500;CHECK(invalid.empty());
    invalid=crop;invalid.stride=1000;CHECK(invalid.empty());
    invalid=crop;invalid.height=415;CHECK(invalid.empty());
    raw=crop; raw.limitedRange=true; raw.colorMatrix=capture::Nv12ColorMatrix::Bt709;
    const auto colorCrop=raw.centerHeight(128);
    CHECK(colorCrop.limitedRange&&colorCrop.colorMatrix==capture::Nv12ColorMatrix::Bt709);
    for(uint32_t range=0;range<5;++range)for(uint32_t matrix=0;matrix<7;++matrix){
        const auto color=capture::nv12ColorFromMfMetadata(range,matrix);
        const bool supported=(range==1||range==2)&&(matrix==1||matrix==2);
        CHECK(color.matrix==(supported?(matrix==1?capture::Nv12ColorMatrix::Bt709:capture::Nv12ColorMatrix::Bt601):capture::Nv12ColorMatrix::Legacy));
        CHECK(color.limitedRange==(supported&&range==2));
    }

    const crosshair::UnifiedBand red{0,10,120,255,120,255,0},white{0,179,0,45,180,255,0};
    auto regions=crosshair::nv12SearchRegions(416,320,{50,240,40,40},true,&red,1);
    CHECK(regions[1].x==203&&regions[1].y==155&&regions[1].w==11&&regions[1].h==11);
    regions=crosshair::nv12SearchRegions(416,320,{190,140,40,40},true,&white,1);
    CHECK(regions[0].x==125&&regions[0].y==75&&regions[0].w==170&&regions[0].h==170);
    const crosshair::UnifiedBand black{0,179,0,255,0,60,0};
    regions=crosshair::nv12SearchRegions(416,320,{190,140,40,40},true,&black,1);
    CHECK(regions[0].x==80&&regions[0].y==30&&regions[0].w==260&&regions[0].h==260);
    regions=crosshair::nv12SearchRegions(416,320,{50,240,40,40},false,&red,1);
    CHECK(regions[0].x==50&&regions[0].w==40&&regions[1].w==0);

    runtime::FrameContext frame{100,12345,416,320,true};
    runtime::FrameCrosshair pivot{frame,210,150,0,true};
    runtime::CrosshairFrameHold hold;
    CHECK(hold.resolve(frame,pivot,0,416,0,1,320).source==runtime::CrosshairFrameHold::Source::CurrentFrame);
    for(int age=1;age<=3;++age){auto next=frame;next.sequence+=age;next.captured_ns+=age*4166667;
        CHECK(hold.resolve(next,{},0,416,0,age+1,320).source==runtime::CrosshairFrameHold::Source::PreviousFrame);}
    frame.sequence=104;frame.captured_ns+=4*4166667;
    CHECK(hold.resolve(frame,{},0,416,0,5,320).source==runtime::CrosshairFrameHold::Source::Center);

    puts("Checking worker association");
    runtime::SameFrameWorker<int> worker;
    std::promise<void> started,release;
    auto gate=release.get_future().share();
    auto a=worker.submit([&]{started.set_value();gate.wait();return 101;});
    started.get_future().wait();
    CHECK(a.wait_for(std::chrono::milliseconds(0))==std::future_status::timeout);
    auto b=worker.submit([]{return 102;});
    auto c=worker.submit([]{return 103;}); // only one pending; cancelled b cannot become c
    release.set_value();CHECK(a.get()==101);CHECK(c.get()==103);puts("Worker results delivered");
    bool cancelled=false;try{b.get();}catch(const std::future_error&){cancelled=true;}CHECK(cancelled);
    auto error=worker.submit([]()->int{throw std::runtime_error("expected");});
    bool propagated=false;try{error.get();}catch(const std::runtime_error&){propagated=true;}CHECK(propagated);
    CHECK(worker.submit([]{return 104;}).get()==104);
    auto owner=std::make_shared<int>(77);std::weak_ptr<int> weak=owner;
    auto owned=worker.submit([owner]{return *owner;});owner.reset();CHECK(owned.get()==77);
    CHECK(worker.submit([]{return 0;}).get()==0);CHECK(weak.expired());

    puts("Checking timings");
    using namespace runtime::timing;
    reset();traceEnabled(true);
    note(Step::ColorCompute,-1);note(Step::ColorCompute,std::nan(""));
    CHECK(snapshot()[size_t(Step::ColorCompute)].n==0);
    for(int i=1;i<=100;++i)note(Step::ColorCompute,i,12345,100);
    const auto timing=snapshot()[size_t(Step::ColorCompute)];
    CHECK(timing.n==100&&timing.mean==50.5&&timing.p95==95&&timing.peak==100);
    const auto trace=takeTrace();CHECK(trace.find("capture_ns=12345 seq=100")!=std::string::npos);
    CHECK(trace.find("ms=100.000000")!=std::string::npos);
    CHECK(takeTrace().empty());
    CHECK(summary().find("capture_read=NA")!=std::string::npos);
    for(int i=0;i<8200;++i)note(Step::Pid,0.1);
    CHECK(takeTrace().find("TRACE_DROPPED 8")!=std::string::npos);
    traceEnabled(false);note(Step::Pid,0.2);CHECK(takeTrace().empty());reset();
    CHECK(snapshot()[size_t(Step::Pid)].n==0);
    runtime::latency::FileLogConfig logConfig;
    logConfig.directory=(std::filesystem::current_path()/"log-check").string();
    logConfig.basename="stage-selftest";logConfig.interval_ms=50;
    CHECK(runtime::latency::startFileLog(logConfig));
    note(Step::ColorCompute,0.75,555,7);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    runtime::latency::stopFileLog();
    std::ifstream input(runtime::latency::fileLogPath());
    const std::string log((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
    CHECK(log.find("STAGE color_compute capture_ns=555 seq=7")!=std::string::npos);
    CHECK(log.find("STAGES_V2")!=std::string::npos);
    printf("Pipeline ownership, concurrency, fallback and timing checks passed: %d\n",checks);return 0;
}catch(const std::exception& e){fprintf(stderr,"FAIL: %s\n",e.what());return 1;}}
