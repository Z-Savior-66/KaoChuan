#pragma once
#include "crosshair_detector.h"
#include "fast_crosshair_pixel.h"
#include "hitmarker_filter.h"
#include <array>
#include <cstdint>
#include <limits>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace crosshair {
namespace fast_detail {
struct Component {
    int n=0,x0=0,y0=0,x1=0,y1=0,parts=1;
    int64_t sx=0,sy=0,q=0,value=0;
    int kinds[3]{};
    uint32_t members=0;
    double rank=0;
    double contrast=0;
};
struct Scratch {
    std::vector<FastCrosshairPixel> pixels;
    std::vector<unsigned char> mask;
    std::vector<int> queue;
    std::vector<int> active;
    std::vector<unsigned char> surroundQ,surroundV;
    std::vector<Component> components;
    std::vector<TemplateCandidate> candidates;
    cv::Mat closed;
    std::array<cv::Mat,8> kernels;
};
inline Scratch& scratch(){static thread_local Scratch s;return s;}
inline void add(Component& a,const Component& b){
    a.n+=b.n;a.sx+=b.sx;a.sy+=b.sy;a.q+=b.q;a.value+=b.value;
    a.x0=std::min(a.x0,b.x0);a.y0=std::min(a.y0,b.y0);
    a.x1=std::max(a.x1,b.x1);a.y1=std::max(a.y1,b.y1);
    for(int k=0;k<3;++k)a.kinds[k]+=b.kinds[k];
    a.members|=b.members;++a.parts;
    a.contrast=std::max(a.contrast,b.contrast);
}
}

// One segmentation, one component traversal, at most 24x24 grouping checks.
// No shape templates, full-range neighbourhood scans or temporal state.
inline std::optional<cv::Point2f> fastCrosshairFromPixels(const FastCrosshairPixel* pixels,
    const cv::Rect& roi,cv::Size frame,const CrosshairDetectorSettings& settings,
    const std::vector<int>* indices=nullptr,bool sparseContrast=false) {
    if(!pixels||roi.width<1||roi.height<1)return {};
    auto& work=fast_detail::scratch();const int w=roi.width,h=roi.height,total=w*h;
    work.mask.resize(total);int active=0,x0=w,y0=h,x1=-1,y1=-1;
    std::fill(work.mask.begin(),work.mask.end(),0);
    const auto mark=[&](int i){work.mask[i]=255;++active;const int y=i/w,x=i-y*w;
        x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);};
    if(indices){for(int i:*indices)mark(i);}
    else for(int i=0;i<total;++i)if(pixels[i].color)mark(i);
    const int minimum=std::max(1,settings.min_pixel_count);
    if(active<minimum||(total>=1024&&active>total*.35))return {};
    const double refX=frame.width*.5-roi.x,refY=frame.height*.5-roi.y;
    // Surgically suppress 4-arm 45°/135° hitmarker X flashes before morphology/CC
    // so they neither fuse with the true reticle nor pull its centroid.
    const auto hm=suppressHitmarkerX(work.mask.data(),w,h,refX,refY);
    const FastCrosshairPixel* evalPixels=pixels;
    static thread_local std::vector<FastCrosshairPixel> cleanedPixels;
    if(hm.detected){
        cleanedPixels.assign(pixels,pixels+total);
        for(int i=0;i<total;++i)if(!work.mask[i])cleanedPixels[i].color=0;
        evalPixels=cleanedPixels.data();
    }
    const int radius=std::clamp(settings.close_radius,0,7);
    x0=std::max(0,x0-radius*2);y0=std::max(0,y0-radius*2);
    x1=std::min(w-1,x1+radius*2);y1=std::min(h-1,y1+radius*2);
    unsigned char* mask=work.mask.data();
    if(radius){
        auto& kernel=work.kernels[radius];if(kernel.empty())kernel=cv::getStructuringElement(cv::MORPH_RECT,{2*radius+1,2*radius+1});
        const cv::Rect bounds(x0,y0,x1-x0+1,y1-y0+1);
        // Isolated boundary semantics match the full ROI; two radii of zero
        // padding retain exactly the same close result without filtering it all.
        cv::morphologyEx(cv::Mat(h,w,CV_8UC1,mask)(bounds),work.closed,cv::MORPH_CLOSE,kernel,
            {-1,-1},1,cv::BORDER_CONSTANT|cv::BORDER_ISOLATED);
        work.closed.copyTo(cv::Mat(h,w,CV_8UC1,mask)(bounds));
    }
    work.components.clear();work.queue.clear();
    const int maxSpan=settings.reticles?512:std::clamp(std::min(frame.width,frame.height)/2,32,192);
    for(int row=y0;row<=y1;++row)for(int col=x0;col<=x1;++col){const int at=row*w+col;
        if(!mask[at])continue;
        fast_detail::Component c;c.x0=w;c.y0=h;c.x1=c.y1=-1;
        work.queue.clear();work.queue.push_back(at);mask[at]=0;
        for(size_t head=0;head<work.queue.size();++head){
            const int index=work.queue[head],y=index/w,x=index-y*w;
            const auto p=evalPixels[index];
            if(p.color){++c.n;c.sx+=x;c.sy+=y;c.q+=p.color&63;c.value+=p.value;
                const int kind=p.color>>6;double q=0,v=0;
                if(sparseContrast){q=work.surroundQ[index];v=work.surroundV[index];}
                else {int samples=0;for(const auto delta:std::array<cv::Point,4>{{{-3,0},{3,0},{0,-3},{0,3}}}){
                    const int xx=x+delta.x,yy=y+delta.y;if(xx<0||yy<0||xx>=w||yy>=h)continue;
                    const auto around=pixels[yy*w+xx];v+=around.value;if((around.color>>6)==kind)q+=(around.color&63)*4;++samples;}
                    if(samples){q=int(q)/samples;v=int(v)/samples;}else {q=(p.color&63)*4;v=p.value;}}
                c.contrast=std::max(c.contrast,kind==1?(p.color&63)*4-q:kind==2?p.value-v:v-p.value);
                ++c.kinds[(p.color>>6)-1];c.x0=std::min(c.x0,x);c.x1=std::max(c.x1,x);c.y0=std::min(c.y0,y);c.y1=std::max(c.y1,y);}
            for(int yy=std::max(0,y-1);yy<=std::min(h-1,y+1);++yy)
                for(int xx=std::max(0,x-1);xx<=std::min(w-1,x+1);++xx){
                    const int next=yy*w+xx;if(mask[next]){mask[next]=0;work.queue.push_back(next);}}
        }
        if(!c.n)continue;
        const int cw=c.x1-c.x0+1,ch=c.y1-c.y0+1;
        if(!settings.reticles&&(std::max(cw,ch)>maxSpan||
            (std::max(cw,ch)>18&&double(c.n)/(cw*ch)>.72)||
            (std::max(cw,ch)>16&&std::max(cw,ch)>std::min(cw,ch)*10)))continue;
        const double dx=double(c.sx)/c.n-refX,dy=double(c.sy)/c.n-refY;
        c.rank=double(c.q)/c.n*8-std::hypot(dx,dy)*2;
        work.components.push_back(c);
        if(work.components.size()>4096)return {};
    }
    auto& components=work.components;
    if(components.empty())return {};
    if(components.size()>24){std::nth_element(components.begin(),components.begin()+24,components.end(),
        [](const auto&a,const auto&b){return a.rank>b.rank;});components.resize(24);}
    for(size_t i=0;i<components.size();++i)components[i].members=uint32_t(1)<<i;
    struct Choice {double score=-std::numeric_limits<double>::infinity();cv::Point2f point{};uint32_t members=0;};
    Choice best,second;
    work.candidates.clear();
    const auto consider=[&](const fast_detail::Component& c){
        if(c.n<minimum)return;
        const int cw=c.x1-c.x0+1,ch=c.y1-c.y0+1;
        if(settings.reticles){work.candidates.push_back({{c.x0,c.y0,cw,ch},{float(double(c.sx)/c.n),float(double(c.sy)/c.n)},c.n});return;}
        if(std::max(cw,ch)>maxSpan||(std::max(cw,ch)>18&&double(c.n)/(cw*ch)>.72))return;
        int kind=0;for(int k=1;k<3;++k)if(c.kinds[k]>c.kinds[kind])kind=k;
        if(c.kinds[kind]<c.n*.8)return;
        const double q=double(c.q)/c.n*4,contrast=c.contrast;
        if(q<28||contrast<12)return;
        const double x=double(c.sx)/c.n,y=double(c.sy)/c.n;
        double score=q*1.5+std::min(255.,std::max(0.,contrast))*1.5-std::hypot(x-refX,y-refY)*3;
        // Consolidated, genuinely separated reticle strokes receive a small
        // grouping preference, shared by every shape rather than a type tier.
        if(c.parts>1)score+=16;
        Choice choice{score,{float(x+roi.x),float(y+roi.y)},c.members};
        if(choice.score>best.score){if(!(choice.members&best.members))second=best;best=choice;}
        else if(!(choice.members&best.members)&&choice.score>second.score)second=choice;
    };
    for(const auto& c:components)consider(c);
    const auto compactDot=[](const fast_detail::Component& c){
        const int w=c.x1-c.x0+1,h=c.y1-c.y0+1;
        return std::max(w,h)<=10&&double(c.n)/(w*h)>.65;
    };
    for(size_t i=0;i<components.size();++i){
        if(!settings.reticles&&compactDot(components[i]))continue;
        auto group=components[i];
        for(size_t j=0;j<components.size();++j){
            if(i==j)continue;const auto& c=components[j];if(!settings.reticles&&compactDot(c))continue;
            const int gapX=std::max({0,c.x0-group.x1-1,group.x0-c.x1-1});
            const int gapY=std::max({0,c.y0-group.y1-1,group.y0-c.y1-1});
            const int gap=settings.reticles?96:std::clamp(10+radius*2,10,18);
            const int nw=std::max(c.x1,group.x1)-std::min(c.x0,group.x0)+1;
            const int nh=std::max(c.y1,group.y1)-std::min(c.y0,group.y0)+1;
            if(gapX>gap||gapY>gap||std::max(nw,nh)>(settings.reticles?512:64)||group.parts>=8)continue;
            // Two isolated specks do not establish a multi-stroke reticle.
            if(group.parts==1&&group.n<=3&&c.n<=3)continue;
            fast_detail::add(group,c);
        }
        if(group.parts>1)consider(group);
    }
    if(settings.reticles){auto p=matchReticles(evalPixels,roi.size(),{float(refX),float(refY)},work.candidates,*settings.reticles,minimum,hm.detected?nullptr:indices);
        if(p){p->x+=roi.x;p->y+=roi.y;}return p;}
    if(!std::isfinite(best.score))return {};
    if(std::isfinite(second.score)&&!(second.members&best.members)&&cv::norm(best.point-second.point)>6&&
        best.score-second.score<std::max(10.,std::abs(best.score)*.035))return {};
    return best.point;
}

inline std::optional<cv::Point2f> fastComponentCrosshair(const cv::Mat& region,
    const cv::Rect& roi,cv::Size frame,const CrosshairDetectorSettings& settings) {
    UnifiedBand bands[kUnifiedMaxBands];int count=0;
    for(const auto& c:settings.colors)if(c.enabled&&count<kUnifiedMaxBands)
        bands[count++]={std::clamp(c.h_low,0,179),std::clamp(c.h_high,0,179),std::clamp(c.s_min,0,255),
            std::clamp(c.s_max,0,255),std::clamp(c.v_min,0,255),std::clamp(c.v_max,0,255),c.exact_hsv?0:1};
    if(!count)return {};
    const auto box=unifiedBox(bands,count);auto& work=fast_detail::scratch();
    for(int i:work.active)if(size_t(i)<work.pixels.size())work.pixels[i]={};
    work.pixels.resize(region.total());work.surroundQ.resize(region.total());work.surroundV.resize(region.total());work.active.clear();
    const auto evaluate=[&](int x,int y){const auto p=region.at<cv::Vec3b>(y,x);return fastCrosshairPixel(p[0],p[1],p[2],bands,count,box);};
    const auto visit=[&](int x,int y){const auto p=evaluate(x,y);if(!p.color)return;const int i=y*region.cols+x;
        int q=0,v=0,n=0;
        for(const auto delta:std::array<cv::Point,4>{{{-3,0},{3,0},{0,-3},{0,3}}}){
            const int xx=x+delta.x,yy=y+delta.y;if(xx<0||yy<0||xx>=region.cols||yy>=region.rows)continue;
            const auto around=evaluate(xx,yy);v+=around.value;if((around.color>>6)==(p.color>>6))q+=(around.color&63)*4;++n;}
        if(settings.reticles&&(p.color>>6)==3&&n&&v/n-p.value<4)return;
        work.pixels[i]=p;work.active.push_back(i);work.surroundQ[i]=n?q/n:(p.color&63)*4;work.surroundV[i]=n?v/n:p.value;};
    for(int y=0;y<region.rows;++y){int x=0;
#if defined(_M_X64) || defined(__SSE2__)
        const auto vmin=_mm_set1_epi8(char(box.v_lo)),vmax=_mm_set1_epi8(char(box.v_hi));
        const auto dmin=_mm_set1_epi8(char((box.s_lo*box.v_lo+254)/255));
        const auto* row=region.ptr<unsigned char>(y);
        const auto five=[&](int start){const auto* p=row+start*3;
            const auto a=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            const auto b=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+1));
            const auto c=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+2));
            const auto hi=_mm_max_epu8(a,_mm_max_epu8(b,c)),lo=_mm_min_epu8(a,_mm_min_epu8(b,c));
            const auto delta=_mm_sub_epi8(hi,lo);
            const auto valid=_mm_and_si128(_mm_cmpeq_epi8(_mm_max_epu8(hi,vmin),hi),
                _mm_and_si128(_mm_cmpeq_epi8(_mm_min_epu8(hi,vmax),hi),_mm_cmpeq_epi8(_mm_max_epu8(delta,dmin),delta)));
            const unsigned bits=_mm_movemask_epi8(valid)&0x1249;
            if(bits)for(int lane=0;lane<5;++lane)if(bits&(1u<<(lane*3)))visit(start+lane,y);
        };
        // Reject sixteen pixels together when the whole byte block is outside
        // the value interval; no RGB unpacking, HSV or mask writes are needed.
        for(;x+16<=region.cols;x+=16){const auto* p=row+x*3;
            const auto a=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            const auto b=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+16));
            const auto c=_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+32));
            const auto hi=_mm_max_epu8(a,_mm_max_epu8(b,c)),lo=_mm_min_epu8(a,_mm_min_epu8(b,c));
            if(!_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_max_epu8(hi,vmin),hi))||
               !_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_min_epu8(lo,vmax),lo)))continue;
            five(x);five(x+5);five(x+10);visit(x+15,y);
        }
        for(;x+6<=region.cols;x+=5)five(x);
#endif
        for(;x<region.cols;++x)visit(x,y);
    }
    return fastCrosshairFromPixels(work.pixels.data(),roi,frame,settings,&work.active,true);
}
}
