#include "desktop.h"
#include <cmath>
#include <iostream>

// Exercise the production GPU conversion with padded rows, offset crops,
// both desktop channel orders, and every NDI color-matrix threshold.
// No screen capture, rendering window, settings changes or network access.
int main() {
    try {
        sender::ComPtr<ID3D11Device> device;
        sender::ComPtr<ID3D11DeviceContext> context;
        auto displays=sender::monitors();
        if(displays.empty()) throw std::runtime_error("No display adapter");
        sender::check(D3D11CreateDevice(displays[0].adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context),"Create test device");
        int cases=0, maximum=0;
        for(const auto format : {DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM})
        for(const auto size : {std::pair{34,38},std::pair{416,416},std::pair{1280,34},std::pair{1924,34}}) {
            const auto [width,height]=size;
            const int sourceWidth=width+12, sourceHeight=height+8;
            const auto rgb=[](int x,int y) {
                // Include a luminance ramp and adjacent pixels with different
                // chroma to catch channel/packing and averaging mistakes.
                return std::array<unsigned char,3>{static_cast<unsigned char>((x*17+y)%256),
                    static_cast<unsigned char>((x+y*13)%256),static_cast<unsigned char>((x*7+y*3)%256)};
            };
            std::vector<unsigned char> input(size_t(sourceWidth)*sourceHeight*4);
            for(int y=0;y<sourceHeight;++y) for(int x=0;x<sourceWidth;++x) {
                const auto color=rgb(x,y); auto* p=input.data()+(size_t(y)*sourceWidth+x)*4;
                p[0]=color[format==DXGI_FORMAT_B8G8R8A8_UNORM?2:0]; p[1]=color[1];
                p[2]=color[format==DXGI_FORMAT_B8G8R8A8_UNORM?0:2]; p[3]=255;
            }
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=sourceWidth; desc.Height=sourceHeight; desc.MipLevels=desc.ArraySize=1;
            desc.SampleDesc.Count=1; desc.Format=format; desc.Usage=D3D11_USAGE_DEFAULT;
            D3D11_SUBRESOURCE_DATA initial{input.data(),UINT(sourceWidth*4),0};
            sender::ComPtr<ID3D11Texture2D> source,staging;
            sender::check(device->CreateTexture2D(&desc,&initial,&source),"Create known RGB texture");
            desc.Width=width/2; desc.Height=height; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            sender::check(device->CreateTexture2D(&desc,nullptr,&staging),"Create test readback");
            sender::GpuUyvy converter(device.Get(),width,height,format);
            const D3D11_BOX crop{4,3,0,UINT(4+width),UINT(3+height),1};
            converter.copy(context.Get(),source.Get(),crop,staging.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            sender::check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Read converted pixels");
            // Independent double-precision reference; choose coefficients
            // directly rather than calling the production matrix function.
            const double kr=width>1920||height>1080?.2627:width>720||height>576?.2126:.299;
            const double kb=width>1920||height>1080?.0593:width>720||height>576?.0722:.114;
            const auto luminance=[&](auto p) { return (kr*p[0]+(1-kr-kb)*p[1]+kb*p[2])/255; };
            for(int y=0;y<height;++y) for(int x=0;x<width;x+=2) {
                const auto a=rgb(x+4,y+3),b=rgb(x+5,y+3);
                const double ya=luminance(a),yb=luminance(b),mean=(ya+yb)/2;
                const double u=128+112*((a[2]+b[2])/510.0-mean)/(1-kb);
                const double v=128+112*((a[0]+b[0])/510.0-mean)/(1-kr);
                const std::array<double,4> expected{u,16+219*ya,v,16+219*yb};
                const auto* actual=static_cast<const unsigned char*>(mapped.pData)+size_t(y)*mapped.RowPitch+x*2;
                for(int channel=0;channel<4;++channel)
                    maximum=std::max(maximum,std::abs(int(actual[channel])-int(std::lround(expected[channel]))));
            }
            context->Unmap(staging.Get(),0);
            ++cases;
        }
        if(maximum>1) throw std::runtime_error("GPU UYVY pixels differ from reference by "+std::to_string(maximum));
        std::cout<<"GPU UYVY: "<<cases<<" cases passed; maximum byte error="<<maximum<<"\n";
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<"\n"; return 1; }
}
