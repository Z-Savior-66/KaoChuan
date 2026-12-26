#pragma once
#include "types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace control {
// Maps pixels from the previous capture into the current capture. This is local
// image motion, not a metric camera pose or a persistent world coordinate system.
struct ImageTransform {
    std::array<double,9> h{1,0,0, 0,1,0, 0,0,1};
    static ImageTransform translation(double x,double y) {
        ImageTransform t;t.h[2]=x;t.h[5]=y;return t;
    }
    Vec2 map(Vec2 p) const {
        const double w=h[6]*p.x+h[7]*p.y+h[8];
        if(!std::isfinite(w)||w<=.05)return {NAN,NAN};
        return {(h[0]*p.x+h[1]*p.y+h[2])/w,(h[3]*p.x+h[4]*p.y+h[5])/w};
    }
    Box mapBox(const Box& box) const {
        if(!box.valid())return {};
        double l=std::numeric_limits<double>::infinity(),t=l,r=-l,b=-l;
        for(const auto& p:std::array<Vec2,4>{Vec2{box.x,box.y},Vec2{box.x+box.w,box.y},
                                            Vec2{box.x,box.y+box.h},Vec2{box.x+box.w,box.y+box.h}}){
            const auto q=map(p);if(!std::isfinite(q.x)||!std::isfinite(q.y))return {};
            l=std::min(l,q.x);r=std::max(r,q.x);t=std::min(t,q.y);b=std::max(b,q.y);
        }
        return {l,t,r-l,b-t};
    }
    ImageTransform followedBy(const ImageTransform& next) const {
        ImageTransform result;result.h.fill(0);
        for(int i=0;i<3;++i)for(int j=0;j<3;++j)for(int k=0;k<3;++k)
            result.h[i*3+j]+=next.h[i*3+k]*h[k*3+j];
        if(std::abs(result.h[8])>1e-8){const double scale=result.h[8];for(auto& v:result.h)v/=scale;}
        return result;
    }
    bool inverse(ImageTransform& result) const {
        const auto& a=h;
        const double det=a[0]*(a[4]*a[8]-a[5]*a[7])-a[1]*(a[3]*a[8]-a[5]*a[6])+a[2]*(a[3]*a[7]-a[4]*a[6]);
        if(!std::isfinite(det)||std::abs(det)<1e-12)return false;
        result.h={a[4]*a[8]-a[5]*a[7],a[2]*a[7]-a[1]*a[8],a[1]*a[5]-a[2]*a[4],
                  a[5]*a[6]-a[3]*a[8],a[0]*a[8]-a[2]*a[6],a[2]*a[3]-a[0]*a[5],
                  a[3]*a[7]-a[4]*a[6],a[1]*a[6]-a[0]*a[7],a[0]*a[4]-a[1]*a[3]};
        for(auto& v:result.h){v/=det;if(!std::isfinite(v))return false;}
        return true;
    }
};
struct CameraMotion {
    ImageTransform transform;
    bool valid=false,cut=false;
    double confidence=0,processingMs=0;
    int inliers=0;
};
}
