#include "win32_capture.h"
#include <Windows.h>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace win32_capture {
namespace {
std::string utf8(const wchar_t* text) {
    const int length=WideCharToMultiByte(CP_UTF8,0,text,-1,nullptr,0,nullptr,nullptr);
    if(length<=1)return {};
    std::string result(length,'\0');WideCharToMultiByte(CP_UTF8,0,text,-1,result.data(),length,nullptr,nullptr);
    result.pop_back();return result;
}
struct Monitor { HMONITOR handle; MONITORINFOEXW info; };
BOOL CALLBACK collect(HMONITOR handle,HDC,LPRECT,LPARAM parameter) {
    MONITORINFOEXW info{};info.cbSize=sizeof(info);
    if(GetMonitorInfoW(handle,&info))reinterpret_cast<std::vector<Monitor>*>(parameter)->push_back({handle,info});
    return TRUE;
}
std::vector<Monitor> monitors() {
    std::vector<Monitor> result;EnumDisplayMonitors(nullptr,nullptr,collect,reinterpret_cast<LPARAM>(&result));return result;
}
class Win32Capture final:public IScreenCapture {
public:
    Win32Capture(std::string name,int side):name_(std::move(name)),side_(std::clamp(side,32,2048)) {
        screen_=GetDC(nullptr);
        memory_=screen_?CreateCompatibleDC(screen_):nullptr;
        if(!screen_||!memory_){cleanup();throw std::runtime_error("Win32 capture: cannot create desktop device context");}
    }
    ~Win32Capture() override {cleanup();}
    cv::Mat GetNextFrameCpu() override {
        MONITORINFOEXW info{};info.cbSize=sizeof(info);
        if(name_.empty())monitor_=MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY);
        const auto now=std::chrono::steady_clock::now();
        if(!monitor_||!GetMonitorInfoW(monitor_,&info)||now>=refreshAt_) {
        const auto all=monitors();if(all.empty())return {};
        const Monitor* selected=nullptr;
        for(const auto& m:all)if(!name_.empty()&&utf8(m.info.szDevice)==name_){selected=&m;break;}
        if(!selected)for(const auto& m:all)if(m.info.dwFlags&MONITORINFOF_PRIMARY){selected=&m;break;}
        if(!selected)selected=&all.front();
        monitor_=selected->handle;info=selected->info;refreshAt_=now+std::chrono::seconds(1);
        }
        const auto rect=info.rcMonitor;
        const auto crop=dxgi_capture::centerCrop(rect.right-rect.left,rect.bottom-rect.top,side_);
        if(crop.size<=0)return {};
        if(size_!=crop.size&&!createSurface(crop.size))return {};
        const auto started=std::chrono::steady_clock::now();
        if(!BitBlt(memory_,0,0,size_,size_,screen_,rect.left+crop.x,rect.top+crop.y,SRCCOPY|CAPTUREBLT))return {};
        GdiFlush();
        cv::Mat result;cv::cvtColor(cv::Mat(size_,size_,CV_8UC4,bits_),result,cv::COLOR_BGRA2BGR);
        if(crop.scale)cv::resize(result,result,{side_,side_},0,0,cv::INTER_LINEAR);
        capturedNs_=std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count();
        return result;
    }
    int64_t GetLastFrameCaptureNs() const override {return capturedNs_;}
private:
    bool createSurface(int size) {
        releaseSurface();BITMAPINFO bitmap{};bitmap.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth=size;bitmap.bmiHeader.biHeight=-size;bitmap.bmiHeader.biPlanes=1;
        bitmap.bmiHeader.biBitCount=32;bitmap.bmiHeader.biCompression=BI_RGB;
        surface_=CreateDIBSection(screen_,&bitmap,DIB_RGB_COLORS,&bits_,nullptr,0);
        if(!surface_)return false;
        previous_=SelectObject(memory_,surface_);
        if(!previous_||previous_==HGDI_ERROR){previous_=nullptr;releaseSurface();return false;}
        size_=size;return true;
    }
    void releaseSurface() {
        if(previous_&&memory_)SelectObject(memory_,previous_);
        previous_=nullptr;if(surface_)DeleteObject(surface_);
        surface_=nullptr;bits_=nullptr;size_=0;
    }
    void cleanup() {
        releaseSurface();if(memory_)DeleteDC(memory_);if(screen_)ReleaseDC(nullptr,screen_);
        memory_=nullptr;screen_=nullptr;
    }
    std::string name_;
    int side_=320,size_=0;
    HDC screen_=nullptr,memory_=nullptr;
    HBITMAP surface_=nullptr;
    HGDIOBJ previous_=nullptr;
    void* bits_=nullptr;
    HMONITOR monitor_=nullptr;
    std::chrono::steady_clock::time_point refreshAt_{};
    int64_t capturedNs_=0;
};
}
std::vector<dxgi_capture::OutputInfo> EnumerateOutputs(std::string& error) {
    std::vector<dxgi_capture::OutputInfo> result;error.clear();
    for(const auto& m:monitors()){const auto r=m.info.rcMonitor;result.push_back({utf8(m.info.szDevice),r.right-r.left,r.bottom-r.top,bool(m.info.dwFlags&MONITORINFOF_PRIMARY),false});}
    if(result.empty())error="Win32 capture: no desktop monitors are available";
    return result;
}
std::unique_ptr<IScreenCapture> Create(const std::string& outputName,int outputSide) {
    auto result=std::make_unique<Win32Capture>(outputName,outputSide);
    std::cout<<"[Win32Capture] GDI desktop capture, centered "<<std::clamp(outputSide,32,2048)<<"px output\n";
    return result;
}
}
