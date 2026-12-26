#include "wgc_capture.h"
#include "ndi/latest_slot.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <condition_variable>
#include <iostream>
#include <thread>

namespace wgc_capture {
namespace {
using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock=std::chrono::steady_clock;
std::mutex statusMutex;Status status;
int64_t nowNs(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
struct Target {TargetInfo info;HWND window=nullptr;HMONITOR monitor=nullptr;std::string identity;};
std::string utf8(const std::wstring& s){return winrt::to_string(s);}
std::vector<Target> targets(){
    std::vector<Target> out;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR monitor,HDC,LPRECT,LPARAM param)->BOOL{
        auto& list=*reinterpret_cast<std::vector<Target>*>(param);MONITORINFOEXW info{};info.cbSize=sizeof(info);
        if(GetMonitorInfoW(monitor,&info)){const auto device=utf8(info.szDevice);
            Target t;t.monitor=monitor;t.info.id="monitor:"+device;t.info.label="屏幕 · "+device+(info.dwFlags&MONITORINFOF_PRIMARY?"（主显示器）":"");list.push_back(std::move(t));}return TRUE;
    },reinterpret_cast<LPARAM>(&out));
    EnumWindows([](HWND window,LPARAM param)->BOOL{
        if(!IsWindowVisible(window)||GetWindow(window,GW_OWNER)||GetWindowTextLengthW(window)<=0)return TRUE;
        std::wstring title(size_t(GetWindowTextLengthW(window))+1,L'\0');title.resize(GetWindowTextW(window,title.data(),int(title.size())));
        wchar_t cls[256]{};GetClassNameW(window,cls,256);DWORD pid=0;GetWindowThreadProcessId(window,&pid);
        std::wstring path;HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
        if(process){path.resize(32768);DWORD len=DWORD(path.size());if(QueryFullProcessImageNameW(process,0,path.data(),&len))path.resize(len);else path.clear();CloseHandle(process);}
        Target t;t.window=window;t.identity="window:"+utf8(path)+"|"+utf8(cls)+"|";
        t.info.id=t.identity+utf8(title);t.info.label="窗口 · "+utf8(title);
        reinterpret_cast<std::vector<Target>*>(param)->push_back(std::move(t));return TRUE;
    },reinterpret_cast<LPARAM>(&out));return out;
}
Target resolve(const std::string& wanted){
    auto list=targets();if(wanted.empty()){for(const auto& t:list)if(t.monitor)return t;return {};}
    for(const auto& t:list)if(t.info.id==wanted)return t;
    // A dynamic window title may change; accept only a unique executable/class match.
    const auto split=wanted.find('|',wanted.find('|')==std::string::npos?0:wanted.find('|')+1);
    if(wanted.starts_with("window:")&&split!=std::string::npos){const auto prefix=wanted.substr(0,split+1);Target match;int count=0;
        for(const auto& t:list)if(t.identity==prefix){match=t;++count;}if(count==1)return match;}
    return {};
}
struct Frame {cv::Mat image;int64_t capturedNs=0;};
class Capture final:public IScreenCapture {
public:
    Capture(std::string wanted,int side):wanted_(std::move(wanted)),side_(std::clamp(side,32,2048)){worker_=std::thread([this]{run();});}
    ~Capture()override{stop_=true;wake_.notify_all();frames_.close();if(worker_.joinable())worker_.join();}
    cv::Mat GetNextFrameCpu()override{auto f=frames_.take();if(!f)return {};deliveredNs_=f->capturedNs;return std::move(f->image);}
    bool WaitFrame(int ms)override{return frames_.wait(std::max(0,ms));}
    bool SupportsEventWait()const override{return true;}
    bool HasStopped()const override{return stopped_;}
    bool HandlesTargetFps()const override{return true;}
    void SetTargetFps(int fps)override{targetFps_=std::clamp(fps,0,1000);}
    int GetSourceFpsEstimate()const override{return fps_;}
    int64_t GetLastFrameCaptureNs()const override{return deliveredNs_;}
    int GetDeviceFrameAgeUs()const override{return deliveredNs_>0?int(std::clamp((nowNs()-deliveredNs_)/1000,int64_t(0),int64_t(2147483647))):-1;}
private:
    void report(std::string message,bool running){
        std::lock_guard lock(statusMutex);if(status.message!=message)std::cerr<<"[WGC] "<<message<<'\n';
        status.message=std::move(message);status.running=running;status.frames=completed_;status.fps=fps_;
    }
    void pause(int ms){std::unique_lock lock(waitMutex_);wake_.wait_for(lock,std::chrono::milliseconds(ms),[this]{return stop_.load();});}
    void session(const Target& target){
        stage_="创建 WGC 采集对象";
        auto interop=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();GraphicsCaptureItem item{nullptr};
        if(target.window)check_hresult(interop->CreateForWindow(target.window,guid_of<GraphicsCaptureItem>(),put_abi(item)));
        else check_hresult(interop->CreateForMonitor(target.monitor,guid_of<GraphicsCaptureItem>(),put_abi(item)));
        stage_="创建 D3D11 设备";com_ptr<ID3D11Device> device;com_ptr<ID3D11DeviceContext> context;
        check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,
            D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        auto dxgi=device.as<IDXGIDevice>();com_ptr<::IInspectable> inspectable;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspectable.put()));
        auto winDevice=inspectable.as<IDirect3DDevice>();auto size=item.Size();
        if(size.Width<=0||size.Height<=0)throw hresult_error(E_INVALIDARG,L"采集对象尺寸无效");
        stage_="创建 WGC 帧池";auto pool=Direct3D11CaptureFramePool::CreateFreeThreaded(winDevice,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);
        auto capture=pool.CreateCaptureSession(item);
        try{capture.IsCursorCaptureEnabled(false);}catch(const hresult_error&){}
        // Keep the OS capture border; WGC capture permission and protected content rules apply.
        stage_="启动 WGC 采集会话";capture.StartCapture();stage_="读取 WGC 图像";std::atomic<bool> closed=false;
        const auto token=item.Closed([&](auto&&,auto&&){closed=true;});
        struct Cleanup {GraphicsCaptureSession session;Direct3D11CaptureFramePool pool;GraphicsCaptureItem item;event_token token;
            ~Cleanup(){try{item.Closed(token);}catch(...){}try{session.Close();}catch(...){}try{pool.Close();}catch(...){}}} cleanup{capture,pool,item,token};
        com_ptr<ID3D11Texture2D> staging;int stagingSide=0;int count=0;auto fpsStart=Clock::now();int64_t lastDelivered=0,lastFrame=nowNs();
        while(!stop_&&!closed){
            auto frame=pool.TryGetNextFrame();if(!frame){if(nowNs()-lastFrame>2000000000LL)report("等待 WGC 新画面（窗口最小化或未刷新）",false);pause(2);continue;}
            for(;;){auto newer=pool.TryGetNextFrame();if(!newer)break;frame.Close();frame=std::move(newer);}
            lastFrame=nowNs();const auto content=frame.ContentSize();
            if(content.Width<=0||content.Height<=0){frame.Close();pause(10);continue;}
            if(content.Width!=size.Width||content.Height!=size.Height){frame.Close();size=content;pool.Recreate(winDevice,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,size);staging=nullptr;continue;}
            ++count;const auto elapsed=std::chrono::duration<double>(Clock::now()-fpsStart).count();if(elapsed>=1){fps_=int(std::lround(count/elapsed));count=0;fpsStart=Clock::now();}
            const int cap=targetFps_;if(cap>0&&lastDelivered>0&&lastFrame-lastDelivered<1000000000LL/cap){frame.Close();continue;}
            auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();com_ptr<ID3D11Texture2D> texture;
            check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
            const int width=std::min(content.Width,int(desc.Width)),height=std::min(content.Height,int(desc.Height));
            const int crop=std::min({side_,width,height});if(crop<=0){frame.Close();continue;}
            if(!staging||stagingSide!=crop){D3D11_TEXTURE2D_DESC s{};s.Width=s.Height=crop;s.MipLevels=s.ArraySize=1;s.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
                s.SampleDesc.Count=1;s.Usage=D3D11_USAGE_STAGING;s.CPUAccessFlags=D3D11_CPU_ACCESS_READ;staging=nullptr;check_hresult(device->CreateTexture2D(&s,nullptr,staging.put()));stagingSide=crop;}
            const UINT left=UINT((width-crop)/2),top=UINT((height-crop)/2);const D3D11_BOX region{left,top,0,left+UINT(crop),top+UINT(crop),1};
            context->CopySubresourceRegion(staging.get(),0,0,0,0,texture.get(),0,&region);D3D11_MAPPED_SUBRESOURCE mapped{};
            check_hresult(context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));
            cv::Mat bgr;try{cv::Mat bgra(crop,crop,CV_8UC4,mapped.pData,mapped.RowPitch);cv::cvtColor(bgra,bgr,cv::COLOR_BGRA2BGR);}catch(...){context->Unmap(staging.get(),0);throw;}
            context->Unmap(staging.get(),0);if(crop!=side_)cv::resize(bgr,bgr,{side_,side_});
            int64_t captured=frame.SystemRelativeTime().count()*100;
            if(captured<=0||captured>nowNs()+10000000||nowNs()-captured>10000000000LL)captured=lastFrame;
            frame.Close();lastDelivered=lastFrame;frames_.publish({std::move(bgr),captured});++completed_;report("WGC 运行中 · "+target.info.label,true);
        }
    }
    void run(){
        try{init_apartment(apartment_type::multi_threaded);
            if(!GraphicsCaptureSession::IsSupported()){report("系统不支持 WGC（需要 Windows 10 1903 或更新版本）",false);stopped_=true;frames_.close();uninit_apartment();return;}
            while(!stop_){auto target=resolve(wanted_);if(!target.window&&!target.monitor){report("等待所选 WGC 窗口或显示器；请确认目标仍存在",false);pause(500);continue;}
                try{session(target);}catch(const hresult_error& e){report("WGC "+stage_+"失败："+to_string(e.message())+
                    (e.code()==E_ACCESSDENIED?" 请检查 Windows 屏幕捕获权限及目标窗口保护设置。":""),false);}catch(const std::exception& e){report("WGC "+stage_+"失败："+std::string(e.what()),false);}
                if(!stop_)pause(500);
            }uninit_apartment();
        }catch(const hresult_error& e){report("WGC 初始化失败："+to_string(e.message()),false);}
         catch(const std::exception& e){report("WGC 初始化失败："+std::string(e.what()),false);}
        stopped_=true;frames_.close();if(stop_)report("WGC 已停止",false);
    }
    std::string wanted_,stage_;int side_;std::atomic<bool> stop_=false,stopped_=false;
    std::atomic<int> fps_=0,targetFps_=0;uint64_t completed_=0;int64_t deliveredNs_=0;
    ndi::LatestSlot<Frame> frames_;std::thread worker_;std::mutex waitMutex_;std::condition_variable wake_;
};
}
std::vector<TargetInfo> EnumerateTargets(){std::vector<TargetInfo> list;for(auto& t:targets())list.push_back(std::move(t.info));return list;}
std::unique_ptr<IScreenCapture> Create(const std::string& target,int side){return std::make_unique<Capture>(target,side);}
Status ReadStatus(){std::lock_guard lock(statusMutex);return status;}
}
