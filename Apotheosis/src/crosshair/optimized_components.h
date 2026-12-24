#pragma once
#include <opencv2/imgproc.hpp>
#include <array>
#include <optional>
#include "compact_reticle.h"

namespace crosshair {
// Per-thread workspaces keep capture, inference and preview independent.
struct ComponentWorkspace {
    cv::Mat hsv, mask, temporary, raw, saliency, labels, stats, centroids, component;
    std::vector<std::vector<cv::Point>> contours;
};
inline const cv::Mat& cachedCloseKernel(int radius, bool ellipse) {
    static const auto rectangles=[] {
        std::array<cv::Mat,8> out;
        for(int r=1;r<8;++r)out[r]=cv::getStructuringElement(cv::MORPH_RECT,{2*r+1,2*r+1});
        return out;
    }();
    static const auto ellipses=[] {
        std::array<cv::Mat,8> out;
        for(int r=1;r<8;++r)out[r]=cv::getStructuringElement(cv::MORPH_ELLIPSE,{2*r+1,2*r+1});
        return out;
    }();
    return ellipse?ellipses[std::clamp(radius,1,7)]:rectangles[std::clamp(radius,1,7)];
}

// Quality is measured against a narrow ring around the component in THIS image.
// The bounded distance prior cannot overwhelm a much cleaner candidate.
inline double componentConfidence(const cv::Mat& region, cv::Rect bounds, double area) {
    bounds &= cv::Rect({},region.size());
    if(bounds.empty())return 0;
    double core=0,background=0;int n=0,m=0;
    const auto outer=(bounds+cv::Size(4,4)-cv::Point(2,2))&cv::Rect({},region.size());
    for(int y=outer.y;y<outer.br().y;++y)for(int x=outer.x;x<outer.br().x;++x) {
        const auto p=region.at<cv::Vec3b>(y,x);
        const int q=reticlePixelQuality(p[0],p[1],p[2]);
        if(bounds.contains(cv::Point(x,y))){core+=q;++n;}else{background+=q;++m;}
    }
    const double contrast=n&&m?std::clamp((core/n-background/m)/255.,0.,1.):0.;
    const double fill=std::clamp(area/std::max(1,bounds.area()),0.,1.);
    const double balance=double(std::min(bounds.width,bounds.height))/std::max(bounds.width,bounds.height);
    return contrast*0.65+fill*0.20+balance*0.15;
}

// Recover only small isolated original components erased by opening. No extra
// frames, enlarged HSV ranges or fabricated pixels contribute to their centroid.
inline std::optional<cv::Point2f> recoverThinCandidate(const cv::Mat& region,
    const cv::Mat& raw, const cv::Rect& roi, int minPixels, ComponentWorkspace& work) {
    if(minPixels>12)return {};
    cv::connectedComponentsWithStats(raw,work.labels,work.stats,work.centroids,8,CV_32S);
    double best=-1;std::optional<cv::Point2f> hit;
    for(int label=1;label<work.stats.rows;++label) {
        const int n=work.stats.at<int>(label,cv::CC_STAT_AREA);
        const cv::Rect b(work.stats.at<int>(label,cv::CC_STAT_LEFT),work.stats.at<int>(label,cv::CC_STAT_TOP),
            work.stats.at<int>(label,cv::CC_STAT_WIDTH),work.stats.at<int>(label,cv::CC_STAT_HEIGHT));
        if(n<std::max(1,minPixels)||n>12||b.width>5||b.height>5||n*100<b.area()*35)continue;
        if(b.x<2||b.y<2||b.br().x+2>raw.cols||b.br().y+2>raw.rows)continue;
        const cv::Rect outer(b.x-2,b.y-2,b.width+4,b.height+4);
        bool isolated=true;double foreground=0,background=0;int bg=0;
        for(int y=outer.y;y<outer.br().y;++y)for(int x=outer.x;x<outer.br().x;++x) {
            const auto p=region.at<cv::Vec3b>(y,x);const int q=reticlePixelQuality(p[0],p[1],p[2]);
            if(work.labels.at<int>(y,x)==label)foreground+=q;
            else {background+=q;++bg;if(raw.at<uchar>(y,x))isolated=false;}
        }
        if(!isolated||!bg||foreground/n-background/bg<48)continue;
        const double x=work.centroids.at<double>(label,0),y=work.centroids.at<double>(label,1);
        const double d=std::hypot(x-raw.cols*.5,y-raw.rows*.5)/std::max(1.,std::hypot(raw.cols*.5,raw.rows*.5));
        const double score=componentConfidence(region,b,n)-std::min(1.,d)*.20;
        if(score>best){best=score;hit=cv::Point2f(float(x+roi.x),float(y+roi.y));}
    }
    return hit;
}
}
