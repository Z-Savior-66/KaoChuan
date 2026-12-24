#pragma once
#include "crosshair/crosshair_detector.h"
#include <cstdio>

namespace overlay {
struct CrosshairPreviewStatus {
    bool showText=true;
    const char* source="idle";
    int cacheAgeFrames=0;
    double waitMs=0,searchMs=0,sampleAgeMs=-1;
};

// The inspection belongs to the unpainted PREVIEW image. Runtime source and
// timing refer to the last control batch and are labelled separately.
inline void drawCrosshairPreview(cv::Mat& display,cv::Rect content,cv::Size frame,double scale,
    const crosshair::CrosshairInspection& inspection,const CrosshairPreviewStatus& status)
{
    const auto point=[&](cv::Point p){return cv::Point(content.x+cvRound(p.x*scale),content.y+cvRound(p.y*scale));};
    const auto rect=[&](cv::Rect r){return cv::Rect(point(r.tl()),point(r.br()));};
    const int stroke=std::max(1,cvRound(scale));
    const auto text=[&](const std::string& label,cv::Point p,cv::Scalar color){
        const auto origin=point(p);int baseline=0;
        const auto size=cv::getTextSize(label,cv::FONT_HERSHEY_SIMPLEX,.45*scale,stroke,&baseline);
        cv::rectangle(display,{origin.x,origin.y-size.height-std::max(1,cvRound(3*scale))},
            {origin.x+size.width+std::max(1,cvRound(4*scale)),origin.y+std::max(1,cvRound(2*scale))},
            cv::Scalar::all(0),cv::FILLED);
        cv::putText(display,label,{origin.x+std::max(1,cvRound(2*scale)),origin.y-std::max(1,cvRound(2*scale))},
            cv::FONT_HERSHEY_SIMPLEX,.45*scale,color,stroke,cv::LINE_AA);
    };
    int shown=0;
    for(const auto& component:inspection.components) {
        if(shown++>=32)break;
        const bool selected=inspection.hit&&component.bounds.contains(cv::Point(cvRound(inspection.hit->x),cvRound(inspection.hit->y)));
        const auto color=selected?cv::Scalar(80,255,80):component.belowMinimum?cv::Scalar(80,100,255):cv::Scalar(60,180,255);
        cv::rectangle(display,rect(component.bounds),color,stroke,cv::LINE_AA);
        char label[64];std::snprintf(label,sizeof(label),"%dpx %s",component.pixels,
            selected?"selected":component.belowMinimum?"min pixels":"shape/rank");
        text(label,component.bounds.tl()-cv::Point(0,3),color);
    }
    if(inspection.hit)cv::drawMarker(display,point({cvRound(inspection.hit->x),cvRound(inspection.hit->y)}),
        {80,255,80},cv::MARKER_DIAMOND,std::max(1,cvRound(10*scale)),stroke,cv::LINE_AA);
    if(!inspection.mask.empty()) {
        const int side=std::max(24,std::min(96,frame.width/4));
        const double maskScale=std::min(double(side)/inspection.mask.cols,double(side)/inspection.mask.rows);
        const cv::Rect inset(frame.width-side-6,64,std::max(1,cvRound(inspection.mask.cols*maskScale)),
                             std::max(1,cvRound(inspection.mask.rows*maskScale)));
        const auto target=rect(inset)&cv::Rect({},display.size());
        if(!target.empty()) {
            cv::Mat mask,color;cv::resize(inspection.mask,mask,target.size(),0,0,cv::INTER_NEAREST);
            cv::cvtColor(mask,color,cv::COLOR_GRAY2BGR);color.copyTo(display(target));
            text("Color mask",{inset.x,inset.y-3},{240,240,240});
        }
    }
    if(!status.showText)return;
    char label[240];
    std::snprintf(label,sizeof(label),"Preview: %s color=%d count=%zu hip=%s",
        inspection.reason,inspection.matchedPixels,inspection.components.size(),inspection.hipCross?"local veto":"no");
    text(label,{6,14},{180,255,180});
    std::snprintf(label,sizeof(label),"Runtime: %s cache=%df age=%.1fms",
        status.source,status.cacheAgeFrames,status.sampleAgeMs);
    text(label,{6,29},{160,230,245});
    std::snprintf(label,sizeof(label),"wait=%.2fms search=%.2fms",status.waitMs,status.searchMs);
    text(label,{6,44},{160,230,245});
}
}
