#include "optic_recognition.h"
#include "runtime/prediction_scope.h"
#include "control/optic_matcher.h"
#include "control/optic_holo_zoom_reader.h"
#include "control/optic_zoom_reader.h"
#include "optic_shape_model.h"
#include <QFile>
#include "capture/raw_nv12_frame.h"
#include "capture/optic_luma.h"
#include "mem/gpu_image.h"
#include <opencv2/imgproc.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
namespace runtime::optics {
namespace {
int64_t nowUs(){return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
std::atomic<int64_t> automaticAdsUntil{0};
using capture::OpticLumaArea;
std::atomic<OpticLumaArea> zoomLumaRequested{OpticLumaArea::None};
OpticLumaArea indicatorArea(control::OpticKind kind) {
    if (kind == control::OpticKind::Variable12) return OpticLumaArea::LowerIndicator;
    if (kind == control::OpticKind::Variable24) return OpticLumaArea::RightIndicator;
    return OpticLumaArea::None;
}
cv::Rect centerPatch(int width,int height){const int w=std::min(width,1280),h=std::min(height,960);return {(width-w)/2,(height-h)/2,w,h};}
cv::Mat rawPatch(const capture::RawNv12Frame& raw){
    if(raw.empty())return {};
    // The owned source may retain pixels outside the software inference crop.
    // Hardware-cropped pixels are never synthesized or inferred as present.
    const auto rect=centerPatch(raw.width,raw.height);cv::Mat out(rect.height,rect.width,CV_8UC3);
    const auto* yPlane=raw.storage->data();const auto* uvPlane=yPlane+size_t(raw.stride)*raw.height;
    for(int y=0;y<rect.height;++y){auto* dst=out.ptr<cv::Vec3b>(y);const int sy=rect.y+y;
        for(int x=0;x<rect.width;++x){const int sx=rect.x+x;const auto* uv=uvPlane+size_t(sy/2)*raw.stride+(sx&~1);
            const auto color=capture::nv12ToBgr(yPlane[size_t(sy)*raw.stride+sx],uv[0],uv[1],raw.colorSpec());dst[x]={color.b,color.g,color.r};}}
    return out;
}
struct Worker {
    std::mutex mutex;std::condition_variable cv;std::thread thread;
    bool quit=false,enabled=false,pending=false,manualAds=false;
    bool useAdsKey=false,adsToggle=false,adsKeyHeld=false,adsKeyActive=false;
    std::string adsKey;
    uint64_t generation=0;int64_t submitted=0,captureNs=0,sourceSinceNs=0;
    capture::RawNv12Frame raw;cv::Mat cpu;GpuImage gpu;
    capture::OpticLumaFrame sourceLuma,previousLuma;
    control::OpticScopeState state;Snapshot result;
    Worker(){thread=std::thread([this]{loop();});}
    ~Worker(){{std::lock_guard lock(mutex);quit=true;}cv.notify_one();if(thread.joinable())thread.join();}
    void sampleAdsKey(AdsKeyInput input, int64_t now) {
        const std::string_view key = input.enabled ? input.key : std::string_view{};
        const bool configured = input.enabled && !key.empty() && key != "None";
        const bool changed = useAdsKey != input.enabled || adsToggle != input.toggle || adsKey != key;
        const bool wasActive = adsKeyActive;
        if (!configured || changed) adsKeyActive = false;
        if (configured) {
            if (!input.toggle) adsKeyActive = input.down;
            else if (!changed && input.down && !adsKeyHeld) adsKeyActive = !adsKeyActive;
        }
        adsKeyHeld = configured && input.down;
        if (changed) adsKey = key;
        useAdsKey = input.enabled;
        adsToggle = input.toggle;
        if (changed || adsKeyActive != wasActive) {
            ++generation;
            pending = false;
            raw = {};
            cpu.release();
            gpu.release();
            sourceLuma = {};
            previousLuma = {};
            submitted = 0;
            state.setAds(false, now);
        }
    }
    void syncAds(int64_t now) {
        const bool ads = useAdsKey ? adsKeyActive : manualAds || now < automaticAdsUntil.load(std::memory_order_relaxed);
        state.setAds(ads,now);
        zoomLumaRequested.store(enabled && state.readingZoom() ? indicatorArea(state.selection().kind) :
                                OpticLumaArea::None,std::memory_order_relaxed);
    }
    void publishSelection() {
        result.selection=state.selection();
        result.boundAdsActive = adsKeyActive;
        g_predictionScope.store(useAdsKey && !adsKeyActive ? 0 : result.selection.scope,std::memory_order_relaxed);
    }
    void clearSource() {
        ++generation;
        sourceSinceNs=nowUs()*1000;
        state.reset();
        result={};
        sourceLuma={};previousLuma={};
        pending=false;raw={};cpu.release();gpu.release();submitted=0;
        zoomLumaRequested.store(OpticLumaArea::None,std::memory_order_relaxed);
        publishSelection();
    }
    void loop(){control::OpticMatcher matcher;control::OpticZoomReader zoomReader;
        control::OpticHoloZoomReader holoZoomReader;detail::ShapeOpticModel model;
        QFile embedded(QStringLiteral(":/models/optic_shape.onnx"));if(embedded.open(QIODevice::ReadOnly)){const auto bytes=embedded.readAll();model.load({reinterpret_cast<const unsigned char*>(bytes.constData()),size_t(bytes.size())});}
        for(;;){capture::RawNv12Frame ownedRaw;capture::OpticLumaFrame luma;cv::Mat image;GpuImage ownedGpu;int64_t stamp;uint64_t epoch;
            {std::unique_lock lock(mutex);cv.wait(lock,[&]{return quit||pending;});if(quit)return;
                ownedRaw=std::move(raw);image=std::move(cpu);ownedGpu=std::move(gpu);stamp=captureNs;epoch=generation;pending=false;
                const auto& recent=sourceLuma.capturedNs<=stamp?sourceLuma:previousLuma;
                // Capture and recognition each throttle independently. The state
                // consumes each source timestamp at most once.
                if(recent.capturedNs>0&&stamp>=recent.capturedNs&&stamp-recent.capturedNs<=90000000) luma=recent;
            }
            const auto start=nowUs();control::OpticMatch match;int width=0,height=0,backend=0;
            control::OpticZoomHint readout;
            int64_t readoutUs=stamp/1000;
            int readoutWidth=0,readoutDepth=0;
            try{
                if(!ownedRaw.empty())image=rawPatch(ownedRaw);else if(!ownedGpu.empty())ownedGpu.download(image);
                width=image.cols;height=image.rows;
                if(!image.empty()){
                    const auto area=centerPatch(image.cols,image.rows);image=image(area);
                    const cv::Mat modelView=image;
                    const double factor=std::min(1.,640./std::max(image.cols,image.rows));
                    if(factor<1)cv::resize(image,image,{},factor,factor,cv::INTER_AREA);
                    match=matcher.match(image);
                    const bool sniper=match.kind==control::OpticKind::Sniper6||match.kind==control::OpticKind::Variable48||
                        (match.bestKind==control::OpticKind::AmbiguousSniper&&match.score>=.85);
                    if(sniper){
                        backend=2;
                        if(match.kind==control::OpticKind::Unknown) match.kind=control::OpticKind::AmbiguousSniper;
                        match.reason=control::OpticMatch::UnsupportedMagnification;
                    }else if(model.ready()){
                        const auto prediction=model.predict(modelView);backend=1;
                        match.kind=prediction.score>=detail::ShapeOpticModel::entryThreshold&&prediction.margin>=detail::ShapeOpticModel::entryMargin?prediction.kind:control::OpticKind::Unknown;
                        match.bestKind=prediction.kind;match.score=prediction.score;match.margin=prediction.margin;
                        match.reason=match.kind==control::OpticKind::Unknown?control::OpticMatch::LowConfidence:control::OpticMatch::Confirmed;
                    }
                    const auto readoutArea=indicatorArea(match.kind);
                    if(readoutArea!=OpticLumaArea::None){
                        cv::Mat gray;
                        cv::Point center(modelView.cols/2,modelView.rows/2);
                        const bool lower=readoutArea==OpticLumaArea::LowerIndicator;
                        const int sourceDepth=luma.gray.rows-luma.center.y;
                        const int imageDepth=modelView.rows-center.y;
                        const bool morePixels=lower ? sourceDepth>imageDepth ||
                            (sourceDepth==imageDepth && luma.gray.cols-luma.center.x>modelView.cols-center.x) :
                            luma.gray.cols>modelView.cols;
                        if(luma.area==readoutArea && morePixels){
                            gray=luma.gray;
                            center=luma.center;
                            if(luma.capturedNs>0) readoutUs=luma.capturedNs/1000;
                        }else{
                            cv::cvtColor(modelView,gray,cv::COLOR_BGR2GRAY);
                        }
                        readoutWidth=gray.cols;
                        readoutDepth=lower ? gray.rows-center.y : 0;
                        readout=lower ? holoZoomReader.read(gray,center) : zoomReader.read(gray);
                    }
                }
            }catch(const std::exception&){match={};}
            const auto completed=nowUs();
            {std::lock_guard lock(mutex);if(epoch!=generation||!enabled)continue;
                // Reject work that completed after its image had expired.
                if(completed<stamp/1000||completed-stamp/1000>200000)continue;
                syncAds(completed);
                state.observe(match.kind,stamp/1000);
                if(indicatorArea(match.kind)!=OpticLumaArea::None && state.selection().kind==match.kind)
                    state.observeHint(readout,readoutUs);
                syncAds(completed);
                result.reason=match.reason;result.width=width;result.height=height;result.score=match.score;result.margin=match.margin;result.elapsedMs=(completed-start)/1000.;
                result.shapeModelReady=model.ready();result.backend=backend;
                if(readoutWidth>0){result.zoomSourceWidth=readoutWidth;result.zoomSourceDepth=readoutDepth;}
                publishSelection();
            }
        }
    }
};
Worker& worker(){static Worker value;return value;}
}
void configure(bool enabled){auto& w=worker();std::lock_guard lock(w.mutex);
    if(w.enabled!=enabled)w.clearSource();
    w.enabled=enabled;
}
void submit(const capture::RawNv12Frame& raw,const cv::Mat& cpu,const GpuImage& gpu,int64_t captureNs){auto& w=worker();const auto now=nowUs();
    std::lock_guard lock(w.mutex);if(!w.enabled||(w.useAdsKey&&!w.adsKeyActive)||captureNs<=w.sourceSinceNs||now-w.submitted<50000)return;
    w.raw=raw;w.cpu.release();w.gpu.release();
    if(raw.empty()){
        if(!gpu.empty()){const auto r=centerPatch(gpu.cols(),gpu.rows());w.gpu=gpu.subRect(r.x,r.y,r.width,r.height);}
        else if(!cpu.empty())w.cpu=cpu(centerPatch(cpu.cols,cpu.rows)).clone();
        else return;
    }
    w.captureNs=captureNs;w.submitted=now;w.pending=true;w.cv.notify_one();
}
void zoomKeys(bool switchDown,bool resetDown,bool switchEnabled,bool manualAds,AdsKeyInput adsKey){
    auto& w=worker();std::lock_guard lock(w.mutex);
    const auto now=nowUs();
    w.manualAds=manualAds;
    w.sampleAdsKey(adsKey,now);
    w.syncAds(now);
    w.state.keys(switchDown,resetDown,switchEnabled,now);
    w.publishSelection();
}
void setAutomaticAds(bool active){automaticAdsUntil.store(active?nowUs()+200000:0,std::memory_order_relaxed);}
capture::OpticLumaArea zoomLumaArea(){return zoomLumaRequested.load(std::memory_order_relaxed);}
void publishZoomLuma(capture::OpticLumaFrame luma){
    if(luma.gray.type()!=CV_8UC1||luma.gray.empty()||luma.capturedNs<=0)return;
    auto& w=worker();std::lock_guard lock(w.mutex);
    if(!w.enabled||(w.useAdsKey&&!w.adsKeyActive)||luma.capturedNs<=w.sourceLuma.capturedNs||luma.capturedNs<=w.sourceSinceNs)return;
    w.previousLuma=std::move(w.sourceLuma);
    w.sourceLuma=std::move(luma);
}
void resetSource(){auto& w=worker();std::lock_guard lock(w.mutex);w.clearSource();}
Snapshot snapshot(){auto& w=worker();std::lock_guard lock(w.mutex);return w.result;}
}
