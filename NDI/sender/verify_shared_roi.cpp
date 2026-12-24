#include "desktop.h"
#include <cmath>
#include <iostream>
#include <thread>

// Real cross-device ownership, offset cropping and GPU -> CPU pixels. This
// touches synthetic textures only: no capture interface, windows or network.
int main() {
    try {
        using namespace sender;
        auto displays=monitors();
        if(displays.empty()) throw std::runtime_error("No display adapter");
        ComPtr<ID3D11Device> producer,consumer;
        ComPtr<ID3D11DeviceContext> writeContext,readContext;
        check(D3D11CreateDevice(displays[0].adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&producer,nullptr,&writeContext),"Create producer");
        check(D3D11CreateDevice(displays[0].adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&consumer,nullptr,&readContext),"Create consumer");
        int cases=0,maximum=0,frames=0;
        for(auto format:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM})
        for(int conversion:{0,1,2}) {
            const bool uyvy=conversion==1,cpu=conversion==2;
            constexpr int width=416,height=416,sourceWidth=width+12,sourceHeight=height+8;
            const auto rgb=[](int x,int y,int frame) {
                return std::array<unsigned char,3>{static_cast<unsigned char>((x*17+y+frame*7)%256),
                    static_cast<unsigned char>((x+y*13+frame*5)%256),static_cast<unsigned char>((x*7+y*3+frame*11)%256)};
            };
            std::vector<unsigned char> input(size_t(sourceWidth)*sourceHeight*4);
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=sourceWidth; desc.Height=sourceHeight; desc.MipLevels=desc.ArraySize=1;
            desc.SampleDesc.Count=1; desc.Format=format;
            ComPtr<ID3D11Texture2D> source,staging;
            check(producer->CreateTexture2D(&desc,nullptr,&source),"Create upload texture");
            desc.Width=uyvy?width/2:width; desc.Height=height;
            desc.Format=uyvy?DXGI_FORMAT_R8G8B8A8_UNORM:format;
            desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            check(consumer->CreateTexture2D(&desc,nullptr,&staging),"Create staging texture");
            SharedRoi roi(producer.Get(),consumer.Get(),uyvy?width/2:width,height,
                uyvy?DXGI_FORMAT_R8G8B8A8_UNORM:format,false);
            std::unique_ptr<GpuUyvy> converter;
            if(uyvy) converter=std::make_unique<GpuUyvy>(producer.Get(),width,height,format);
            CpuUyvy cpuConverter(width,height,format==DXGI_FORMAT_R8G8B8A8_UNORM,luma(width,height));
            // Explicitly distinguish WAIT_TIMEOUT from a successful HRESULT.
            if(SharedRoi::acquire(roi.readMutex.Get(),1,0)) throw std::runtime_error("Wrong initial key acquired");
            std::atomic<int> consumed{0}; std::exception_ptr failure;
            std::thread reader([&] {
                try {
                    std::vector<unsigned char> converted(size_t(width)*height*2);
                    for(int frame=0;frame<96;++frame) {
                        if(!SharedRoi::acquire(roi.readMutex.Get(),1,2000)) throw std::runtime_error("Reader handoff timeout");
                        readContext->CopyResource(staging.Get(),roi.readTexture.Get());
                        check(roi.readMutex->ReleaseSync(0),"Reader release"); readContext->Flush();
                        D3D11_MAPPED_SUBRESOURCE mapped{};
                        check(readContext->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Map pipeline pixels");
                        if(cpu) cpuConverter.convert(mapped.pData,mapped.RowPitch,converted.data(),width*2);
                        for(int y=0;y<height;y+=7) for(int x=0;x<width;x+=2) {
                            const auto a=rgb(x+4,y+3,frame),b=rgb(x+5,y+3,frame);
                            const auto* actual=cpu?converted.data()+size_t(y)*width*2+x*2:
                                static_cast<const unsigned char*>(mapped.pData)+size_t(y)*mapped.RowPitch+x*(uyvy?2:4);
                            if(uyvy||cpu) {
                                const auto luma=[](auto p) {return (.299*p[0]+.587*p[1]+.114*p[2])/255;};
                                const double ya=luma(a),yb=luma(b),mean=(ya+yb)/2;
                                const std::array<double,4> expected{128+112*((a[2]+b[2])/510.0-mean)/.886,
                                    16+219*ya,128+112*((a[0]+b[0])/510.0-mean)/.701,16+219*yb};
                                for(int c=0;c<4;++c) maximum=std::max(maximum,std::abs(int(actual[c])-int(std::lround(expected[c]))));
                            } else {
                                const std::array<int,4> expected{a[format==DXGI_FORMAT_B8G8R8A8_UNORM?2:0],a[1],
                                    a[format==DXGI_FORMAT_B8G8R8A8_UNORM?0:2],255};
                                for(int c=0;c<4;++c) if(actual[c]!=expected[c]) throw std::runtime_error("RGB stale or corrupt pixels");
                            }
                        }
                        readContext->Unmap(staging.Get(),0); ++consumed;
                    }
                } catch(...) { failure=std::current_exception(); }
            });
            try {
                for(int frame=0;frame<96;++frame) {
                    for(int y=0;y<sourceHeight;++y) for(int x=0;x<sourceWidth;++x) {
                        const auto color=rgb(x,y,frame); auto* p=input.data()+(size_t(y)*sourceWidth+x)*4;
                        p[0]=color[format==DXGI_FORMAT_B8G8R8A8_UNORM?2:0]; p[1]=color[1];
                        p[2]=color[format==DXGI_FORMAT_B8G8R8A8_UNORM?0:2]; p[3]=255;
                    }
                    if(!SharedRoi::acquire(roi.writeMutex.Get(),0,2000)) throw std::runtime_error("Producer handoff timeout");
                    writeContext->UpdateSubresource(source.Get(),0,nullptr,input.data(),sourceWidth*4,0);
                    const D3D11_BOX crop{4,3,0,UINT(4+width),UINT(3+height),1};
                    if(converter) converter->copy(writeContext.Get(),source.Get(),crop,roi.writeTexture.Get());
                    else writeContext->CopySubresourceRegion(roi.writeTexture.Get(),0,0,0,0,source.Get(),0,&crop);
                    check(roi.writeMutex->ReleaseSync(1),"Producer release"); writeContext->Flush();
                }
            } catch(...) { reader.join(); throw; }
            reader.join(); if(failure) std::rethrow_exception(failure);
            if(consumed!=96) throw std::runtime_error("Missing pipeline frames");
            frames+=consumed; ++cases;
        }
        if(maximum>1) throw std::runtime_error("UYVY shared pixels differ from reference");
        std::cout<<"Shared ROI: "<<cases<<" threaded cases, "<<frames<<" frames passed; maximum byte error="<<maximum<<"\n";
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<"\n"; return 1; }
}
