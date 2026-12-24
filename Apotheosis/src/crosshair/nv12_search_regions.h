#pragma once
#include "compact_reticle.h"
#include <algorithm>
#include <array>

namespace crosshair {
// Some optical classifiers inspect context beyond their seed rectangle:
// white guide lines reach 60 px, black guide lines 100+7 px. The independent
// hip-fire veto always samples the screen centre, even for an offset ROI.
inline std::array<UnifiedRoi,2> nv12SearchRegions(int width,int height,UnifiedRoi seed,
    bool optical,const UnifiedBand* bands,int count) {
    const int halo=!optical?0:reticleDarkEnabled(bands,count)?110:
        reticleWhiteEnabled(bands,count)?65:32;
    const auto clipped=[&](int x,int y,int right,int bottom){
        x=std::clamp(x,0,width);y=std::clamp(y,0,height);
        right=std::clamp(right,x,width);bottom=std::clamp(bottom,y,height);
        return UnifiedRoi{x,y,right-x,bottom-y};
    };
    std::array<UnifiedRoi,2> regions{clipped(seed.x-halo,seed.y-halo,
        seed.x+seed.w+halo,seed.y+seed.h+halo),UnifiedRoi{}};
    if(optical){
        const auto center=clipped(width/2-5,height/2-5,width/2+6,height/2+6);
        const auto& r=regions[0];
        if(center.x<r.x||center.y<r.y||center.x+center.w>r.x+r.w||center.y+center.h>r.y+r.h)
            regions[1]=center;
    }
    return regions;
}
}
