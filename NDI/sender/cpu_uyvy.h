#pragma once
#include <emmintrin.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sender {
// SSE2 is part of the x64 baseline. Convert directly from mapped, possibly
// padded RGB rows into the retained NDI buffer, without another RGB CPU copy.
class CpuUyvy {
public:
    CpuUyvy(int width,int height,bool rgba,const std::array<float,3>& matrix)
        : width_(width),height_(height),rgba_(rgba),kr_(matrix[0]),kg_(matrix[1]),kb_(matrix[2]) {}
    void convert(const void* source,size_t sourcePitch,void* destination,size_t destinationPitch) const {
        const auto mask=_mm_set1_epi32(255);
        const auto kr=_mm_set1_ps(kr_),kg=_mm_set1_ps(kg_),kb=_mm_set1_ps(kb_);
        const auto half=_mm_set1_ps(.5f),bias=_mm_set1_ps(128.f);
        const auto yScale=_mm_set1_ps(219.f/255),uScale=_mm_set1_ps(112.f/(255*(1-kb_))),vScale=_mm_set1_ps(112.f/(255*(1-kr_)));
        const auto quantize=[](__m128 v) {
            return _mm_cvttps_epi32(_mm_add_ps(_mm_min_ps(_mm_set1_ps(255.f),_mm_max_ps(_mm_setzero_ps(),v)),_mm_set1_ps(.5f)));
        };
        for(int row=0;row<height_;++row) {
            const auto* input=static_cast<const unsigned char*>(source)+row*sourcePitch;
            auto* output=static_cast<unsigned char*>(destination)+row*destinationPitch;
            int x=0;
            for(;x+4<=width_;x+=4) {
                const auto pixels=_mm_loadu_si128(reinterpret_cast<const __m128i*>(input+x*4));
                const auto low=_mm_cvtepi32_ps(_mm_and_si128(pixels,mask));
                const auto g=_mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(pixels,8),mask));
                const auto high=_mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(pixels,16),mask));
                const auto r=rgba_?low:high,b=rgba_?high:low;
                const auto y=_mm_add_ps(_mm_add_ps(_mm_mul_ps(r,kr),_mm_mul_ps(g,kg)),_mm_mul_ps(b,kb));
                // Adjacent pixels share chroma, computed before quantization.
                const auto yc=_mm_mul_ps(_mm_add_ps(y,_mm_shuffle_ps(y,y,_MM_SHUFFLE(2,3,0,1))),half);
                const auto bc=_mm_mul_ps(_mm_add_ps(b,_mm_shuffle_ps(b,b,_MM_SHUFFLE(2,3,0,1))),half);
                const auto rc=_mm_mul_ps(_mm_add_ps(r,_mm_shuffle_ps(r,r,_MM_SHUFFLE(2,3,0,1))),half);
                const auto yi=quantize(_mm_add_ps(_mm_set1_ps(16),_mm_mul_ps(y,yScale)));
                const auto ui=quantize(_mm_add_ps(bias,_mm_mul_ps(_mm_sub_ps(bc,yc),uScale)));
                const auto vi=quantize(_mm_add_ps(bias,_mm_mul_ps(_mm_sub_ps(rc,yc),vScale)));
                const auto ynext=_mm_shuffle_epi32(yi,_MM_SHUFFLE(2,3,0,1));
                auto packed=_mm_or_si128(_mm_or_si128(ui,_mm_slli_epi32(yi,8)),_mm_or_si128(_mm_slli_epi32(vi,16),_mm_slli_epi32(ynext,24)));
                packed=_mm_shuffle_epi32(packed,_MM_SHUFFLE(2,0,2,0));
                _mm_storel_epi64(reinterpret_cast<__m128i*>(output+x*2),packed);
            }
            // Even widths not divisible by four have one remaining pair.
            if(x<width_) {
                const auto* a=input+x*4; const auto* b=a+4;
                const int red=rgba_?0:2,blue=rgba_?2:0;
                const float ya=kr_*a[red]+kg_*a[1]+kb_*a[blue],yb=kr_*b[red]+kg_*b[1]+kb_*b[blue];
                const float mean=(ya+yb)*.5f;
                const auto byte=[](float v) {return static_cast<unsigned char>(v+.5f);};
                output[x*2]=byte(128+112*((a[blue]+b[blue])*.5f-mean)/(255*(1-kb_)));
                output[x*2+1]=byte(16+219*ya/255);
                output[x*2+2]=byte(128+112*((a[red]+b[red])*.5f-mean)/(255*(1-kr_)));
                output[x*2+3]=byte(16+219*yb/255);
            }
        }
    }
private:
    int width_,height_; bool rgba_; float kr_,kg_,kb_;
};
}
