#pragma once
#include "unified_color.h"

#ifdef __CUDACC__
#define FAST_XHAIR_HD __host__ __device__ __forceinline__
#else
#define FAST_XHAIR_HD inline
#endif
namespace crosshair {
// Two bytes per ROI pixel: palette kind/quality, and original value for local
// contrast. Identical scalar math is used by CPU and CUDA.
struct FastCrosshairPixel { unsigned char color=0, value=0; };
struct FastSparsePixel { unsigned int index=0; FastCrosshairPixel pixel{}; unsigned char surroundQ=0,surroundV=0; };
struct FastSparseTile { unsigned int occupied[4]{}; FastSparsePixel points[128]; };
FAST_XHAIR_HD FastCrosshairPixel fastCrosshairPixel(int b,int g,int r,
    const UnifiedBand* bands,int count,const UnifiedBox& box) {
    const int v=r>g?(r>b?r:b):(g>b?g:b);
    const int lo=r<g?(r<b?r:b):(g<b?g:b);
    FastCrosshairPixel out{0,static_cast<unsigned char>(v)};
    if(!count||v<box.v_lo||v>box.v_hi||(v>0&&(v-lo)*255<box.s_lo*v))return out;
    int h,s,value;unifiedHsv(b,g,r,h,s,value);
    int best=0,kind=0;
    for(int i=0;i<count;++i){
        const auto& band=bands[i];if(!unifiedMatch(band,h,s,value))continue;
        const bool dark=band.s_min==0&&band.v_max<=120;
        const bool white=band.s_max<=80&&band.v_min>=150;
        const int quality=dark?255-v:white?v-s/2:v-lo;
        if(quality>best){best=quality;kind=dark?192:white?128:64;}
    }
    if(best>0){int q=best/4;if(q<1)q=1;if(q>63)q=63;out.color=static_cast<unsigned char>(kind|q);}
    return out;
}
}
#undef FAST_XHAIR_HD
