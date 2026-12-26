#pragma once
#include "control/optic_scope_state.h"
#include <cstdint>
#include <string_view>
namespace capture {struct RawNv12Frame;struct OpticLumaFrame;enum class OpticLumaArea;}
namespace cv {class Mat;}
class GpuImage;
namespace runtime::optics {
struct Snapshot {
    control::OpticSelection selection;
    int reason=0,width=0,height=0,zoomSourceWidth=0,zoomSourceDepth=0;
    double score=0,margin=0,elapsedMs=0;
    bool shapeModelReady=false;
    bool boundAdsActive=false;
    int backend=0; // 0=legacy fallback, 1=shape model, 2=unsupported sniper optic
};
struct AdsKeyInput {
    bool enabled = false;
    bool toggle = false;
    std::string_view key;
    bool down = false;
};
void configure(bool enabled);
void submit(const capture::RawNv12Frame& raw,const cv::Mat& cpu,const GpuImage& gpu,int64_t captureNs);
void zoomKeys(bool switchDown,bool resetDown,bool switchEnabled,bool manualAds,AdsKeyInput adsKey = {});
void setAutomaticAds(bool active);
capture::OpticLumaArea zoomLumaArea();
void publishZoomLuma(capture::OpticLumaFrame luma);
void resetSource();
Snapshot snapshot();
}
