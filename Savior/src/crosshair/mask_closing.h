#pragma once
#include <vector>
#ifdef __CUDACC__
#define MASK_HD __host__ __device__
#else
#define MASK_HD
#endif
namespace crosshair {
// Preserve dark/seed flags. Close the strict and soft colour masks independently.
MASK_HD inline unsigned char closeMaskPassAt(const unsigned char* source,int w,int h,int x,int y,int radius,bool horizontal,bool erode){
    unsigned char bits=erode?5:0;
    for(int d=-radius;d<=radius;++d){
        const int xx=x+(horizontal?d:0),yy=y+(horizontal?0:d);
        if(xx<0||yy<0||xx>=w||yy>=h)continue;
        const auto value=source[yy*w+xx];
        bits=erode?bits&value:bits|value;
    }
    return (source[y*w+x]&~5)|(bits&5);
}
inline void closeReticleMask(std::vector<unsigned char>& mask,int w,int h,int radius,bool optimized=false){
    radius=radius<0?0:radius>7?7:radius;if(!radius)return;
    static thread_local std::vector<unsigned char> cached;
    std::vector<unsigned char> local;auto& scratch=optimized?cached:local;scratch.resize(mask.size());
    for(int pass=0;pass<4;++pass){
        const auto* input=pass%2?scratch.data():mask.data();auto* output=pass%2?mask.data():scratch.data();
        for(int y=0;y<h;++y)for(int x=0;x<w;++x)output[y*w+x]=closeMaskPassAt(input,w,h,x,y,radius,pass%2==0,pass>=2);
    }
}
}
#undef MASK_HD
