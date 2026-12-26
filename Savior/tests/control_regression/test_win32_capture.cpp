#include "capture/win32_capture.h"
#include <Windows.h>
#include <cstdlib>
#include <iostream>
void check(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
int main(){
    std::string error;const auto monitors=win32_capture::EnumerateOutputs(error);
    check(!monitors.empty(),"Win32 desktop monitor enumeration");
    const auto before=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    {auto capture=win32_capture::Create("",64);int64_t previous=0;
        for(int i=0;i<60;++i){const auto frame=capture->GetNextFrameCpu();check(!frame.empty()&&frame.cols==64&&frame.rows==64&&frame.type()==CV_8UC3,"Win32 produces owned centered BGR frames at the configured size");
            check(capture->GetLastFrameCaptureNs()>previous,"Win32 frames carry increasing capture timestamps");previous=capture->GetLastFrameCaptureNs();}
        check(!capture->HasStopped(),"normal GDI capture stays active");}
    {auto capture=win32_capture::Create("missing-display-for-fallback-test",96);const auto frame=capture->GetNextFrameCpu();check(frame.size()==cv::Size(96,96),"missing display falls back to primary without changing output dimensions");}
    const auto after=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
    check(after<=before+2,"capture releases GDI bitmap and device contexts");
    std::cout<<"PASS Win32 monitor enumeration, real desktop capture, timestamps, fallback and GDI cleanup\n";
}
