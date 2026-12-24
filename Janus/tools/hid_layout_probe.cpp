// Reads Windows' parsed HID layout. Never reads or writes input reports.
#define NOMINMAX
#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <setupapi.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc,char** argv)
{
    if(argc!=3)return 2;
    char *ve=nullptr,*pe=nullptr;
    const unsigned long vid=std::strtoul(argv[1],&ve,16),pid=std::strtoul(argv[2],&pe,16);
    if(!*argv[1]||!*argv[2]||*ve||*pe||vid>65535||pid>65535)return 2;
    GUID guid;HidD_GetHidGuid(&guid);
    HDEVINFO list=SetupDiGetClassDevsW(&guid,nullptr,nullptr,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE);
    if(list==INVALID_HANDLE_VALUE)return 2;
    bool found=false;std::puts("[");
    for(DWORD i=0;;i++){
        SP_DEVICE_INTERFACE_DATA iface{sizeof(iface)};
        if(!SetupDiEnumDeviceInterfaces(list,nullptr,&guid,i,&iface))break;
        DWORD length=0;
        SetupDiGetDeviceInterfaceDetailW(list,&iface,nullptr,0,&length,nullptr);
        std::vector<unsigned char> bytes(length);
        auto detail=reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(bytes.data());
        detail->cbSize=sizeof(*detail);
        if(!SetupDiGetDeviceInterfaceDetailW(list,&iface,detail,length,nullptr,nullptr))continue;
        HANDLE device=CreateFileW(detail->DevicePath,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
        if(device==INVALID_HANDLE_VALUE)continue;
        HIDD_ATTRIBUTES attributes{sizeof(attributes)};
        PHIDP_PREPARSED_DATA preparsed=nullptr;
        if(!HidD_GetAttributes(device,&attributes)||attributes.VendorID!=vid||attributes.ProductID!=pid||
           !HidD_GetPreparsedData(device,&preparsed)){CloseHandle(device);continue;}
        HIDP_CAPS caps{};
        if(HidP_GetCaps(preparsed,&caps)!=HIDP_STATUS_SUCCESS){HidD_FreePreparsedData(preparsed);CloseHandle(device);continue;}
        if(found)std::putchar(',');found=true;
        std::printf("{\"usage_page\":%u,\"usage\":%u,\"input_bytes\":%u,\"output_bytes\":%u,\"feature_bytes\":%u,\"values\":[",
                    caps.UsagePage,caps.Usage,caps.InputReportByteLength,caps.OutputReportByteLength,caps.FeatureReportByteLength);
        USHORT count=caps.NumberInputValueCaps;
        std::vector<HIDP_VALUE_CAPS> values(count);
        if(count&&HidP_GetValueCaps(HidP_Input,values.data(),&count,preparsed)==HIDP_STATUS_SUCCESS){
            for(USHORT n=0;n<count;n++){
                const auto& v=values[n];if(n)std::putchar(',');
                std::printf("{\"report_id\":%u,\"usage_page\":%u,\"usage_min\":%u,\"usage_max\":%u,\"bits\":%u,\"count\":%u,\"absolute\":%s,\"logical_min\":%ld,\"logical_max\":%ld}",
                            v.ReportID,v.UsagePage,v.IsRange?v.Range.UsageMin:v.NotRange.Usage,
                            v.IsRange?v.Range.UsageMax:v.NotRange.Usage,v.BitSize,v.ReportCount,v.IsAbsolute?"true":"false",
                            v.LogicalMin,v.LogicalMax);
            }
        }
        std::printf("],\"buttons\":[");
        count=caps.NumberInputButtonCaps;
        std::vector<HIDP_BUTTON_CAPS> buttons(count);
        if(count&&HidP_GetButtonCaps(HidP_Input,buttons.data(),&count,preparsed)==HIDP_STATUS_SUCCESS){
            for(USHORT n=0;n<count;n++){
                const auto& b=buttons[n];if(n)std::putchar(',');
                std::printf("{\"report_id\":%u,\"usage_page\":%u,\"usage_min\":%u,\"usage_max\":%u}",
                            b.ReportID,b.UsagePage,b.IsRange?b.Range.UsageMin:b.NotRange.Usage,
                            b.IsRange?b.Range.UsageMax:b.NotRange.Usage);
            }
        }
        std::printf("]}");HidD_FreePreparsedData(preparsed);CloseHandle(device);
    }
    SetupDiDestroyDeviceInfoList(list);std::puts("\n]");return found?0:1;
}
