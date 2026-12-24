#include "desktop.h"
#include <cmath>
#include <iostream>

// Independent full-pixel reference, padded/unaligned source and destination,
// row-boundary sentinels, scalar tails, and SD/HD/UHD matrix selection.
int main() {
    try {
        using namespace sender;
        int cases=0,maximum=0; double benchmarkMs=0;
        for(bool rgba:{false,true})
        for(auto size:{std::pair{2,2},std::pair{34,38},std::pair{416,416},std::pair{1280,34},std::pair{1924,34}}) {
            auto [width,height]=size;
            const size_t inputPitch=width*4+13,outputPitch=width*2+17;
            std::vector<unsigned char> input(inputPitch*height+2,0xcc),output(outputPitch*height+2,0xdd);
            auto rgb=[](int x,int y) {
                constexpr std::array<std::array<int,3>,8> edges{{{0,0,0},{255,255,255},{255,0,0},{0,255,0},
                    {0,0,255},{0,255,255},{255,0,255},{255,255,0}}};
                return y==0?edges[x%8]:std::array<int,3>{(x*17+y)%256,(x+y*13)%256,(x*7+y*3)%256};
            };
            for(int y=0;y<height;++y) for(int x=0;x<width;++x) {
                const auto color=rgb(x,y);auto* p=input.data()+1+y*inputPitch+x*4;
                p[0]=static_cast<unsigned char>(color[rgba?0:2]);p[1]=static_cast<unsigned char>(color[1]);
                p[2]=static_cast<unsigned char>(color[rgba?2:0]);p[3]=static_cast<unsigned char>((x+y)%256);
            }
            CpuUyvy converter(width,height,rgba,luma(width,height));
            converter.convert(input.data()+1,inputPitch,output.data()+1,outputPitch);
            const double kr=width>1920||height>1080?.2627:width>720||height>576?.2126:.299;
            const double kb=width>1920||height>1080?.0593:width>720||height>576?.0722:.114;
            auto luminance=[&](auto p){return (kr*p[0]+(1-kr-kb)*p[1]+kb*p[2])/255;};
            for(int y=0;y<height;++y) {
                for(int x=0;x<width;x+=2) {
                    const auto a=rgb(x,y),b=rgb(x+1,y);const auto ya=luminance(a),yb=luminance(b),mean=(ya+yb)/2;
                    const std::array<double,4> expected{128+112*((a[2]+b[2])/510.0-mean)/(1-kb),16+219*ya,
                        128+112*((a[0]+b[0])/510.0-mean)/(1-kr),16+219*yb};
                    const auto* actual=output.data()+1+y*outputPitch+x*2;
                    for(int c=0;c<4;++c) maximum=std::max(maximum,std::abs(int(actual[c])-int(std::lround(expected[c]))));
                }
                for(size_t x=width*2;x<outputPitch;++x) if(output[1+y*outputPitch+x]!=0xdd)
                    throw std::runtime_error("CPU conversion overwrote row padding");
            }
            if(output.front()!=0xdd||output.back()!=0xdd) throw std::runtime_error("CPU conversion overwrote sentinels");
            if(width==416) {
                const auto begin=Clock::now();
                for(int n=0;n<240;++n) converter.convert(input.data()+1,inputPitch,output.data()+1,outputPitch);
                benchmarkMs=std::max(benchmarkMs,std::chrono::duration<double,std::milli>(Clock::now()-begin).count()/240);
            }
            ++cases;
        }
        if(maximum>1) throw std::runtime_error("CPU UYVY differs from reference");
        std::cout<<"CPU SSE2 UYVY: "<<cases<<" cases passed; maximum byte error="<<maximum
            <<"; 416x416 conversion mean="<<benchmarkMs<<" ms\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
}
