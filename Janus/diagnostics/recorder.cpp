#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <setupapi.h>
#include "janus/janus_connection.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
using Bytes=std::vector<uint8_t>;
static std::atomic<bool> stopping=false,running=false;
static std::atomic<unsigned> phase=0;
static std::thread worker;
static HWND windowHandle,logBox,startButton,stopButton,folderButton,transportBox,portBox,baudBox,phaseBox,statusLabel;
static HFONT font;
static fs::path lastOutput;
static constexpr UINT WM_LOG=WM_APP+1,WM_DONE=WM_APP+2;
static constexpr const wchar_t *stages[]={L"基线 / 尚未分组",L"仅鼠标",L"仅键盘",L"键鼠同时",L"交换两个接收器端口"};
static const char *stageIds[]={"baseline","mouse_only","keyboard_only","both","ports_swapped"};
static std::wstring wide(const std::string &s)
{if(s.empty())return {};int n=MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),nullptr,0);std::wstring w(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),w.data(),n);return w;}
static std::string utf8(const std::wstring &w)
{if(w.empty())return {};int n=WideCharToMultiByte(CP_UTF8,0,w.data(),(int)w.size(),nullptr,0,nullptr,nullptr);std::string s(n,0);WideCharToMultiByte(CP_UTF8,0,w.data(),(int)w.size(),s.data(),n,nullptr,nullptr);return s;}
static std::string escaped(const std::string &s)
{std::ostringstream o;for(unsigned char c:s){if(c=='"'||c=='\\')o<<'\\'<<c;else if(c<32)o<<"\\u"<<std::hex<<std::setw(4)<<std::setfill('0')<<(unsigned)c<<std::dec;else o<<c;}return o.str();}
static std::string hex(const Bytes &b)
{std::ostringstream o;for(auto c:b)o<<std::hex<<std::setw(2)<<std::setfill('0')<<(unsigned)c;return o.str();}
static uint32_t u32(const Bytes &b,size_t p)
{if(p+4>b.size())throw std::runtime_error("short u32");return (uint32_t)b[p]|((uint32_t)b[p+1]<<8)|((uint32_t)b[p+2]<<16)|((uint32_t)b[p+3]<<24);}
static uint16_t u16(const Bytes &b,size_t p)
{if(p+2>b.size())throw std::runtime_error("short u16");return (uint16_t)(b[p]|(b[p+1]<<8));}
static void put32(Bytes &b,size_t p,uint32_t v){for(unsigned i=0;i<4;i++)b[p+i]=(uint8_t)(v>>(8*i));}
static std::string timestamp()
{SYSTEMTIME t;GetSystemTime(&t);char b[40];sprintf_s(b,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);return b;}
static void logText(const std::wstring &s)
{if(windowHandle){auto p=new std::wstring(s);if(!PostMessageW(windowHandle,WM_LOG,0,(LPARAM)p))delete p;}}
static bool pauseMs(unsigned ms)
{for(unsigned n=0;n<ms&&!stopping;n+=25)std::this_thread::sleep_for(std::chrono::milliseconds(std::min(25u,ms-n)));return !stopping;}

// ZIP "store" method: standard Windows-readable ZIP without external runtimes.
static uint32_t crcUpdate(uint32_t crc,const char *p,size_t n)
{while(n--){crc^=(unsigned char)*p++;for(int i=0;i<8;i++)crc=(crc>>1)^(0xEDB88320u&-(int32_t)(crc&1));}return crc;}
static void le(std::ostream &s,uint32_t v,unsigned n){for(unsigned i=0;i<n;i++)s.put((char)(v>>(8*i)));}
static void zipFiles(const fs::path &target,const std::vector<std::pair<std::string,fs::path>> &files)
{
    struct Entry{std::string name;uint32_t crc,size,offset;};std::vector<Entry> entries;
    fs::path temp=target;temp+=L".tmp";std::ofstream out(temp,std::ios::binary);out.exceptions(std::ios::badbit|std::ios::failbit);
    SYSTEMTIME local;GetLocalTime(&local);
    uint16_t date=(uint16_t)(((std::max<unsigned>(1980u,local.wYear)-1980u)<<9)|(local.wMonth<<5)|local.wDay);
    uint16_t time=(uint16_t)((local.wHour<<11)|(local.wMinute<<5)|(local.wSecond/2));
    for(const auto &[name,path]:files){
        auto size=fs::file_size(path);if(size>0x40000000u)throw std::runtime_error("recording too large for ZIP");
        std::ifstream input(path,std::ios::binary);if(!input)throw std::runtime_error("cannot read recording");
        uint32_t crc=~0u;char block[65536];while(input){input.read(block,sizeof(block));crc=crcUpdate(crc,block,(size_t)input.gcount());}
        if(!input.eof())throw std::runtime_error("recording read failed");
        Entry e{name,~crc,(uint32_t)size,(uint32_t)out.tellp()};entries.push_back(e);
        le(out,0x04034B50,4);le(out,20,2);le(out,0x800,2);le(out,0,2);le(out,time,2);le(out,date,2);
        le(out,e.crc,4);le(out,e.size,4);le(out,e.size,4);le(out,(uint32_t)name.size(),2);le(out,0,2);out<<name;
        input.clear();input.seekg(0);while(input){input.read(block,sizeof(block));out.write(block,input.gcount());}
    }
    uint32_t cd=(uint32_t)out.tellp();for(const auto &e:entries){
        le(out,0x02014B50,4);le(out,20,2);le(out,20,2);le(out,0x800,2);le(out,0,2);le(out,time,2);le(out,date,2);
        le(out,e.crc,4);le(out,e.size,4);le(out,e.size,4);le(out,(uint32_t)e.name.size(),2);
        le(out,0,2);le(out,0,2);le(out,0,2);le(out,0,2);le(out,0,4);le(out,e.offset,4);out<<e.name;
    }
    uint32_t end=(uint32_t)out.tellp();le(out,0x06054B50,4);le(out,0,2);le(out,0,2);
    le(out,(uint32_t)entries.size(),2);le(out,(uint32_t)entries.size(),2);le(out,end-cd,4);le(out,cd,4);le(out,0,2);out.close();
    if(!MoveFileExW(temp.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))throw std::runtime_error("ZIP rename failed");
}

struct Options{bool udp=false;std::string endpoint;unsigned baud=0;uint16_t port=17890;fs::path output;unsigned seconds=0;};
struct Session{
    Options options;std::unique_ptr<janus::JanusConnection> connection;
    std::ofstream journal;fs::path journalPath,summaryPath;Clock::time_point begin=Clock::now();
    unsigned api=0,fw=0,queries=0,timeouts=0,rejections=0,stale=0;std::array<uint32_t,5> generations{};
    std::array<Bytes,5> sourceInfo;
    std::array<uint8_t,5> interfaces{};std::map<unsigned,std::array<uint32_t,24>> previous;
    std::map<unsigned,uint32_t> previousGeneration;
    std::vector<std::array<unsigned,3>> activeEndpoints;std::string failure;
    uint64_t elapsed()const{return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-begin).count();}
    void event(const std::string &type,const std::string &details){journal<<"{\"type\":\""<<type<<"\",\"utc\":\""<<timestamp()<<"\",\"elapsed_ms\":"<<elapsed()<<",\"stage\":\""<<stageIds[std::min(phase.load(),4u)]<<"\","<<details<<"}\n";journal.flush();if(!journal)throw std::runtime_error("recording disk write failed");}
    bool request(uint8_t cmd,uint8_t response,const Bytes &payload,Bytes &result){
        if(stopping)return false;janus::Frame f;queries++;
        bool received=connection->request(cmd,true,payload,response,f,300),ok=received&&f.cmd==response;
        if(!received)timeouts++;else if(!ok)rejections++;
        event("query","\"cmd\":"+std::to_string(cmd)+",\"ok\":"+(ok?"true":"false")+",\"response_cmd\":"+std::to_string(f.cmd)+",\"request_hex\":\""+hex(payload)+"\",\"response_hex\":\""+hex(f.payload)+"\"");
        pauseMs(25);if(!ok)return false;result=std::move(f.payload);return true;
    }
    bool diagnostic(unsigned page,unsigned device,unsigned iface,unsigned ep,unsigned offset,uint32_t expected,Bytes &data,uint32_t *actual=nullptr){
        Bytes q(10),r;q[0]=(uint8_t)page;q[1]=(uint8_t)device;q[2]=(uint8_t)iface;q[3]=(uint8_t)ep;q[4]=(uint8_t)offset;q[5]=(uint8_t)(offset>>8);put32(q,6,expected);
        if(!request(janus::kCmdGetHidDiag,janus::kRespHidDiag,q,r))return false;
        if(r.size()<13||r.size()>64||r[0]!=1||r[1]!=page||r[2]!=device||r[3]!=iface||r[4]!=ep||u16(r,6)!=offset){event("invalid_reply","\"reason\":\"schema or selector mismatch\"");return false;}
        uint32_t g=u32(r,8);if(actual)*actual=g;
        if(r[5]==2 || (expected && g!=expected)){stale++;return false;}
        if(r[5])return false;data.assign(r.begin()+12,r.end()-1);return true;
    }
    bool descriptor(unsigned page,unsigned d,unsigned i,uint32_t generation){
        Bytes assembled;unsigned total=0;
        do{Bytes part;if(!diagnostic(page,d,i,0,(unsigned)assembled.size(),generation,part))return false;
            if(part.size()<2)return false;unsigned n=u16(part,0);if(n>512 || (!assembled.empty() && n!=total))return false;total=n;
            if(assembled.size()+part.size()-2>total || (part.size()==2 && assembled.size()<total))return false;
            assembled.insert(assembled.end(),part.begin()+2,part.end());
        }while(assembled.size()<total&&!stopping);
        if(assembled.size()!=total)return false;
        event("descriptor","\"page\":"+std::to_string(page)+",\"device\":"+std::to_string(d)+",\"interface\":"+std::to_string(i)+",\"generation\":"+std::to_string(generation)+",\"bytes_hex\":\""+hex(assembled)+"\"");return true;
    }
    void discover(){
        activeEndpoints.clear();for(unsigned d=0;d<5&&!stopping;d++){
            Bytes info;uint32_t generation=0;if(!diagnostic(1,d,0,0,0,0,info,&generation)||info.size()!=24){interfaces[d]=0;continue;}
            interfaces[d]=std::min(info[3],(uint8_t)4);
            if(generations[d]!=generation || sourceInfo[d]!=info){
                // Clear a hot-plug generation's old baseline before reading any counters.
                for(auto it=previous.begin();it!=previous.end();)if(it->first/16==d)it=previous.erase(it);else ++it;
                bool complete=descriptor(2,d,0,generation);
                for(unsigned i=0;i<interfaces[d]&&!stopping;i++)complete=descriptor(3,d,i,generation)&&complete;
                if(complete){generations[d]=generation;sourceInfo[d]=info;}
                wchar_t identity[80];swprintf_s(identity,L"%04X:%04X",u16(info,12),u16(info,14));
                logText(L"设备 "+std::to_wstring(d)+L"："+identity+L"，接口 "+std::to_wstring(interfaces[d])+L"，代次 "+std::to_wstring(generation));
            }
            for(unsigned i=0;i<interfaces[d]&&!stopping;i++)for(unsigned e=0;e<4&&!stopping;e++){
                Bytes metadata;if(diagnostic(6,d,i,e,0,generation,metadata)&&metadata.size()==14)activeEndpoints.push_back({d,i,e});
            }
        }
    }
    void collect(){
        Bytes r;unsigned lastPhase=999,consecutiveFailures=0;uint32_t lastUptime=0;
        while(!stopping && (!options.seconds || elapsed()<options.seconds*1000ull)){
            if(phase!=lastPhase){lastPhase=phase;event("stage","\"name\":\""+std::string(stageIds[std::min(lastPhase,4u)])+"\"");logText(L"记录阶段："+std::wstring(stages[std::min(lastPhase,4u)]));}
            if(!request(janus::kCmdGetStats,janus::kRespStats,{},r)){
                if(++consecutiveFailures>=3){failure="连接连续三轮未返回有效状态；已保存此前采集的数据";break;}
                pauseMs(1000);continue;
            }else consecutiveFailures=0;
            if(api>=3)request(janus::kCmdGetPerf,janus::kRespPerf,{},r);
            if(api>=6){
                if(diagnostic(0,0,0,0,0,0,r)&&r.size()==48){
                    uint32_t uptime=u32(r,40);
                    if(uptime<lastUptime){generations.fill(0);previous.clear();previousGeneration.clear();event("board_reset","\"uptime_ms\":"+std::to_string(uptime));}
                    lastUptime=uptime;
                    static const char *names[]={"mouse_submissions","mouse_busy","mouse_send_failures","pending_displacement_peak","mouse_pending_max_us","keyboard_pending_max_us","clone_depth","clone_peak","clone_drops","host_loop_max_us","uptime_ms","clock_hz"};
                    std::string fields;for(unsigned n=0;n<12;n++){if(n)fields+=",";fields+="\""+std::string(names[n])+"\":"+std::to_string(u32(r,n*4));}event("global",fields);
                }
                discover();
                for(auto key:activeEndpoints){
                    auto [d,i,e]=key;uint32_t g=0;Bytes a,b;
                    if(!diagnostic(4,d,i,e,0,0,a,&g)||a.size()!=48)continue;
                    if(!diagnostic(5,d,i,e,0,g,b)||b.size()!=48)continue;
                    std::array<uint32_t,24> v{};for(unsigned n=0;n<12;n++){v[n]=u32(a,n*4);v[n+12]=u32(b,n*4);}
                    unsigned id=d*16+i*4+e;auto old=previous.find(id);
                    if(old!=previous.end() && previousGeneration[id]==g && v[0]>=old->second[0]){
                        unsigned polls=v[0]-old->second[0],packets=v[1]-old->second[1];
                        unsigned rejected=(v[13]-old->second[13])+(v[14]-old->second[14])+(v[15]-old->second[15])+(v[21]-old->second[21]);
                        logText(L"d"+std::to_wstring(d)+L" / 接口"+std::to_wstring(i)+L" / 端点槽"+std::to_wstring(e)+L"：轮询 +"+std::to_wstring(polls)+L"，报告 +"+std::to_wstring(packets)+L"，解析跳过 +"+std::to_wstring(rejected)+L"，最大读取 "+std::to_wstring(v[7])+L" μs，队列 "+std::to_wstring(v[17])+L" / 峰值 "+std::to_wstring(v[18]));
                    }
                    static const char *names[]={"polls","packets","bytes","nak","stall","no_response","other_errors","read_max_us","gap_max_us","late_polls","read_total_us","gap_total_us","accepted","short_reports","other_report_id","unsupported_interface","backpressure_skips","queue_depth","queue_peak","queue_drops","queue_wait_max_us","parse_errors","slow_reads","queue_wait_total_us"};
                    std::string fields="\"device\":"+std::to_string(d)+",\"interface\":"+std::to_string(i)+",\"endpoint_slot\":"+std::to_string(e)+",\"generation\":"+std::to_string(g);
                    for(unsigned n=0;n<24;n++)fields+=",\""+std::string(names[n])+"\":"+std::to_string(v[n]);event("endpoint",fields);
                    Bytes detail;
                    if(diagnostic(7,d,i,e,0,g,detail)&&detail.size()==24){
                        static const char *detailNames[]={"control_calls","control_errors","control_max_us","control_total_us","parse_max_us","parse_total_us"};
                        std::string detailFields="\"device\":"+std::to_string(d)+",\"interface\":"+std::to_string(i)+",\"endpoint_slot\":"+std::to_string(e)+",\"generation\":"+std::to_string(g);
                        for(unsigned n=0;n<6;n++)detailFields+=",\""+std::string(detailNames[n])+"\":"+std::to_string(u32(detail,n*4));event("endpoint_detail",detailFields);
                    }
                    previous[id]=v;previousGeneration[id]=g;
                }
            }
            pauseMs(1000);
        }
    }
    void open(){
        std::string error;janus::VersionInfo version;
        if(options.udp){connection=janus::JanusConnection::openUdp(options.endpoint,options.port,error);
            if(!connection||!connection->queryVersion(version,500))throw std::runtime_error("网口未收到 Janus 版本回复，请核对地址和接线");}
        else{
            std::vector<unsigned> rates=options.baud?std::vector<unsigned>{options.baud}:std::vector<unsigned>{6000000,10000000,7500000,3000000,1500000,1000000,2000000,4000000,921600,115200,12000000,12500000,230400,460800,500000};
            for(unsigned rate:rates){if(stopping)break;
                auto c=janus::JanusConnection::openSerial(options.endpoint,rate,error);
                if(c && c->queryVersion(version,150)){connection=std::move(c);options.baud=rate;break;}}
            if(!connection)throw std::runtime_error("串口未收到 Janus 回复。请关闭占用该串口的程序，检查端口、驱动和接线。"+error);
        }
        fw=version.fwVer;Bytes r;if(!request(janus::kCmdGetApiVersion,janus::kRespApiVersion,{},r)||r.size()!=4)throw std::runtime_error("读取固件 API 版本失败");api=u16(r,0);
        event("session","\"tool\":\"1.20.0\",\"firmware\":"+std::to_string(fw)+",\"api\":"+std::to_string(api)+",\"mode\":"+std::to_string(r[2])+",\"transport\":\""+(options.udp?"udp":"serial")+"\",\"endpoint\":\""+escaped(options.endpoint)+"\",\"baud\":"+std::to_string(options.baud));
        wchar_t label[100];swprintf_s(label,L"已连接 Janus %x.%02x / API %u",fw>>8,fw&255,api);logText(label);
        if(api<6)logText(L"当前为旧版固件：采集基础统计；完整端点诊断需要升级至 1.20。");
    }
    bool run(){
        journalPath=options.output;journalPath+=L".jsonl";summaryPath=options.output;summaryPath+=L".summary.txt";
        if(!options.output.parent_path().empty())fs::create_directories(options.output.parent_path());
        if(fs::exists(journalPath))throw std::runtime_error("该名称已有原始记录，请换一个新的诊断包文件名");
        journal.open(journalPath,std::ios::binary);if(!journal)throw std::runtime_error("无法创建记录文件，请换一个可写入的保存目录");
        try{open();collect();}catch(const std::exception &e){failure=e.what();}
        connection.reset();event("end","\"queries\":"+std::to_string(queries)+",\"timeouts\":"+std::to_string(timeouts)+",\"rejections\":"+std::to_string(rejections)+",\"stale_replies\":"+std::to_string(stale)+",\"reason\":\""+escaped(failure)+"\"");journal.close();
        std::ofstream summary(summaryPath,std::ios::binary);summary<<"\xEF\xBB\xBF"<<"Janus 1.20 诊断记录\r\nUTC: "<<timestamp()<<"\r\n固件: "<<std::hex<<fw<<std::dec<<" / API "<<api<<"\r\n记录时长: "<<elapsed()<<" ms\r\n查询: "<<queries<<" / 未回复: "<<timeouts<<" / 设备代次变化: "<<stale<<"\r\n结束原因: "<<(failure.empty()?"用户停止或到达记录时长":failure)<<"\r\n\r\n数据口径：session.jsonl 保存查询响应、描述符、阶段和主机时间戳。\r\n计数自设备枚举开始累计，阶段比较应使用同一设备代次内的增量；最大值为累计最大值。\r\npage4/page5 在相邻查询时刻读取，不能视为同一原子快照。\r\nNO_RESPONSE 对应厂商通用事务超时结果，NAK 单独统计。\r\n输入等待时间截至固件提交 USB 发送，不能当成无线或游戏画面延迟。\r\n此版本保持现有输入解析和调度，供收集故障基线。\r\n";summary.close();if(!summary)throw std::runtime_error("summary write failed");
        zipFiles(options.output,{{"session.jsonl",journalPath},{"summary.txt",summaryPath}});
        std::error_code ec;fs::remove(journalPath,ec);fs::remove(summaryPath,ec);
        logText(L"诊断包已保存："+options.output.wstring());if(!failure.empty())logText(L"采集提示："+wide(failure));return fw!=0;
    }
};

static std::wstring textOf(HWND h){int n=GetWindowTextLengthW(h);std::wstring s(n+1,0);GetWindowTextW(h,s.data(),n+1);s.resize(n);return s;}
static HWND control(const wchar_t *kind,const wchar_t *text,DWORD style,int id)
{HWND h=CreateWindowExW(0,kind,text,WS_CHILD|WS_VISIBLE|style,0,0,0,0,windowHandle,(HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr);SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE);return h;}
static void add(HWND h,const std::wstring &s){SendMessageW(h,CB_ADDSTRING,0,(LPARAM)s.c_str());}
static std::map<std::wstring,std::wstring> friendlyPorts(){
    static const GUID portsGuid={0x4d36e978,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
    std::map<std::wstring,std::wstring> result;HDEVINFO devices=SetupDiGetClassDevsW(&portsGuid,nullptr,nullptr,DIGCF_PRESENT);if(devices==INVALID_HANDLE_VALUE)return result;
    SP_DEVINFO_DATA item{sizeof(item)};
    for(DWORD i=0;SetupDiEnumDeviceInfo(devices,i,&item);i++){
        HKEY key=SetupDiOpenDevRegKey(devices,&item,DICS_FLAG_GLOBAL,0,DIREG_DEV,KEY_QUERY_VALUE);if(key==INVALID_HANDLE_VALUE)continue;
        wchar_t port[128]{},label[512]{};DWORD bytes=sizeof(port),type=0;
        LONG code=RegQueryValueExW(key,L"PortName",nullptr,&type,(BYTE*)port,&bytes);RegCloseKey(key);
        if(code!=ERROR_SUCCESS||type!=REG_SZ)continue;
        if(SetupDiGetDeviceRegistryPropertyW(devices,&item,SPDRP_FRIENDLYNAME,nullptr,(BYTE*)label,sizeof(label),nullptr))result[port]=label;
    }
    SetupDiDestroyDeviceInfoList(devices);return result;
}
static void refreshPorts(){SendMessageW(portBox,CB_RESETCONTENT,0,0);wchar_t names[65536];DWORD n=QueryDosDeviceW(nullptr,names,65536);std::vector<std::wstring> ports;auto friendly=friendlyPorts();
    if(n)for(wchar_t *p=names;*p;p+=wcslen(p)+1)if(wcsncmp(p,L"COM",3)==0 && iswdigit(p[3]))ports.push_back(p);
    std::sort(ports.begin(),ports.end(),[&](auto &a,auto &b){bool ach=friendly[a].find(L"CH346")!=std::wstring::npos,bch=friendly[b].find(L"CH346")!=std::wstring::npos;if(ach!=bch)return ach;return _wtoi(a.c_str()+3)<_wtoi(b.c_str()+3);});for(auto &p:ports)add(portBox,p+(!friendly[p].empty()?L" — "+friendly[p]:L""));
    SendMessageW(portBox,CB_SETDROPPEDWIDTH,500,0);
    if(!ports.empty())SendMessageW(portBox,CB_SETCURSEL,0,0);else SetWindowTextW(portBox,L"COM13");}
static void layout(){RECT r;GetClientRect(windowHandle,&r);int w=r.right;
    MoveWindow(GetDlgItem(windowHandle,100),24,18,w-48,32,TRUE);MoveWindow(GetDlgItem(windowHandle,101),24,53,w-48,42,TRUE);
    MoveWindow(transportBox,24,108,115,180,TRUE);MoveWindow(portBox,150,108,180,240,TRUE);MoveWindow(baudBox,342,108,140,230,TRUE);
    MoveWindow(GetDlgItem(windowHandle,10),494,106,100,30,TRUE);MoveWindow(startButton,w-198,106,174,32,TRUE);
    MoveWindow(phaseBox,24,154,240,220,TRUE);MoveWindow(GetDlgItem(windowHandle,11),276,152,110,32,TRUE);
    MoveWindow(stopButton,400,152,100,32,TRUE);MoveWindow(folderButton,512,152,160,32,TRUE);
    MoveWindow(statusLabel,24,197,w-48,28,TRUE);MoveWindow(logBox,24,230,w-48,std::max(100L,r.bottom-254),TRUE);}
static void startRecording(){
    if(running)return;Options o;o.udp=SendMessageW(transportBox,CB_GETCURSEL,0,0)==1;o.endpoint=utf8(textOf(portBox));
    if(!o.udp && o.endpoint.rfind("COM",0)==0){size_t n=3;while(n<o.endpoint.size()&&o.endpoint[n]>='0'&&o.endpoint[n]<='9')n++;o.endpoint.resize(n);}
    if(o.endpoint.empty()){MessageBoxW(windowHandle,L"请填写串口或板子 IP。",L"Janus",MB_OK);return;}
    if(o.udp){auto colon=o.endpoint.find(':');if(colon!=std::string::npos){try{unsigned p=std::stoul(o.endpoint.substr(colon+1));if(!p||p>65535)throw std::runtime_error("port");o.port=(uint16_t)p;o.endpoint.resize(colon);}catch(...){MessageBoxW(windowHandle,L"网口格式示例：192.168.7.2:17890",L"地址无效",MB_OK);return;}}}
    else {auto value=textOf(baudBox);if(value!=L"自动探测"){try{o.baud=std::stoul(value);if(o.baud<115200||o.baud>12500000)throw std::runtime_error("baud");}catch(...){MessageBoxW(windowHandle,L"请选择自动探测或填写正确波特率。",L"波特率无效",MB_OK);return;}}}
    SYSTEMTIME t;GetLocalTime(&t);wchar_t name[128];swprintf_s(name,L"Janus诊断-%04u%02u%02u-%02u%02u%02u.zip",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    wchar_t path[32768];wcscpy_s(path,name);PWSTR docs=nullptr;SHGetKnownFolderPath(FOLDERID_Documents,0,nullptr,&docs);
    OPENFILENAMEW save{sizeof(save)};save.hwndOwner=windowHandle;save.lpstrFilter=L"诊断压缩包 (*.zip)\0*.zip\0\0";save.lpstrFile=path;save.nMaxFile=32768;save.lpstrDefExt=L"zip";save.lpstrInitialDir=docs;save.Flags=OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST;
    bool chosen=GetSaveFileNameW(&save)!=0;CoTaskMemFree(docs);if(!chosen)return;
    if(worker.joinable())worker.join();o.output=path;lastOutput=o.output;stopping=false;running=true;
    EnableWindow(startButton,FALSE);EnableWindow(stopButton,TRUE);EnableWindow(folderButton,FALSE);EnableWindow(transportBox,FALSE);EnableWindow(portBox,FALSE);EnableWindow(baudBox,FALSE);EnableWindow(GetDlgItem(windowHandle,10),FALSE);
    SetWindowTextW(logBox,L"");SetWindowTextW(statusLabel,L"正在连接并记录；每组建议至少 15 秒，切换阶段后正常移动鼠标或按键。");
    worker=std::thread([o]{try{Session s;s.options=o;s.run();}catch(const std::exception &e){logText(L"保存失败："+wide(e.what())+L"。原始 .jsonl 文件会保留。");}running=false;PostMessageW(windowHandle,WM_DONE,0,0);});
}
static LRESULT CALLBACK windowProc(HWND h,UINT msg,WPARAM wp,LPARAM lp){
    if(msg==WM_CREATE){windowHandle=h;font=CreateFontW(-16,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
        control(L"STATIC",L"Janus 诊断记录工具 1.20",0,100);control(L"STATIC",L"连接 Janus 控制串口或网口，分别记录单插与混插。停止后自动生成 ZIP，发回售后分析。\r\n串口连接前，请关闭占用同一串口的主程序。",0,101);
        transportBox=control(WC_COMBOBOXW,L"",CBS_DROPDOWNLIST|WS_TABSTOP,1);add(transportBox,L"串口");add(transportBox,L"网口 UDP");SendMessageW(transportBox,CB_SETCURSEL,0,0);
        portBox=control(WC_COMBOBOXW,L"",CBS_DROPDOWN|WS_VSCROLL|WS_TABSTOP,2);refreshPorts();
        baudBox=control(WC_COMBOBOXW,L"",CBS_DROPDOWN|WS_VSCROLL|WS_TABSTOP,3);add(baudBox,L"自动探测");for(unsigned v:{6000000u,10000000u,7500000u,3000000u,1500000u,1000000u,115200u})add(baudBox,std::to_wstring(v));SendMessageW(baudBox,CB_SETCURSEL,0,0);
        control(L"BUTTON",L"刷新串口",WS_TABSTOP,10);startButton=control(L"BUTTON",L"开始记录…",BS_DEFPUSHBUTTON|WS_TABSTOP,12);
        phaseBox=control(WC_COMBOBOXW,L"",CBS_DROPDOWNLIST|WS_TABSTOP,4);for(auto s:stages)add(phaseBox,s);SendMessageW(phaseBox,CB_SETCURSEL,0,0);
        control(L"BUTTON",L"标记阶段",WS_TABSTOP,11);stopButton=control(L"BUTTON",L"停止并保存",WS_TABSTOP,13);folderButton=control(L"BUTTON",L"打开记录目录",WS_TABSTOP,14);EnableWindow(stopButton,FALSE);EnableWindow(folderButton,FALSE);
        statusLabel=control(L"STATIC",L"就绪。完整端点诊断需要固件 1.20；1.19 可采集基础统计。",0,102);
        logBox=control(L"EDIT",L"",WS_BORDER|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL,103);layout();return 0;}
    if(msg==WM_SIZE){layout();return 0;}
    if(msg==WM_GETMINMAXINFO){auto m=(MINMAXINFO*)lp;m->ptMinTrackSize={820,520};return 0;}
    if(msg==WM_COMMAND){unsigned id=LOWORD(wp);if(id==10&&!running)refreshPorts();if(id==12)startRecording();
        if(id==13){stopping=true;EnableWindow(stopButton,FALSE);SetWindowTextW(statusLabel,L"正在停止并保存诊断包…");}
        if(id==11){phase=(unsigned)SendMessageW(phaseBox,CB_GETCURSEL,0,0);logText(L"已标记："+std::wstring(stages[std::min(phase.load(),4u)]));}
        if(id==14&&!lastOutput.empty())ShellExecuteW(h,L"open",lastOutput.parent_path().c_str(),nullptr,nullptr,SW_SHOWNORMAL);
        if(id==1&&HIWORD(wp)==CBN_SELCHANGE&&!running){bool udp=SendMessageW(transportBox,CB_GETCURSEL,0,0)==1;if(udp){SendMessageW(portBox,CB_RESETCONTENT,0,0);SetWindowTextW(portBox,L"192.168.7.2:17890");}else refreshPorts();EnableWindow(baudBox,!udp);EnableWindow(GetDlgItem(h,10),!udp);}return 0;}
    if(msg==WM_LOG){std::unique_ptr<std::wstring> s((std::wstring*)lp);int n=GetWindowTextLengthW(logBox);if(n>55000)SetWindowTextW(logBox,L"较早的显示记录已收起，完整数据仍保存在诊断包中。\r\n");SendMessageW(logBox,EM_SETSEL,(WPARAM)-1,(LPARAM)-1);std::wstring line=*s+L"\r\n";SendMessageW(logBox,EM_REPLACESEL,FALSE,(LPARAM)line.c_str());return 0;}
    if(msg==WM_DONE){EnableWindow(startButton,TRUE);EnableWindow(stopButton,FALSE);EnableWindow(folderButton,fs::exists(lastOutput));EnableWindow(transportBox,TRUE);EnableWindow(portBox,TRUE);bool udp=SendMessageW(transportBox,CB_GETCURSEL,0,0)==1;EnableWindow(baudBox,!udp);EnableWindow(GetDlgItem(h,10),!udp);SetWindowTextW(statusLabel,fs::exists(lastOutput)?L"记录结束。点击“打开记录目录”，把 ZIP 发回售后。":L"记录结束；请查看上方提示和记录目录中的原始文件。");return 0;}
    if(msg==WM_CLOSE){if(running){stopping=true;SetWindowTextW(statusLabel,L"正在保存；完成后可以关闭窗口。请稍候。");return 0;}DestroyWindow(h);return 0;}
    if(msg==WM_DESTROY){if(worker.joinable())worker.join();DeleteObject(font);PostQuitMessage(0);return 0;}
    return DefWindowProcW(h,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show){
    int argc=0;wchar_t **argv=CommandLineToArgvW(GetCommandLineW(),&argc);int code=0;
    if(argc>1){try{
        if(std::wstring(argv[1])==L"--capture-udp"&&argc==7){Session s;s.options.udp=true;s.options.endpoint=utf8(argv[2]);s.options.port=(uint16_t)std::stoul(argv[3]);s.options.seconds=std::stoul(argv[4]);s.options.output=argv[5];phase=std::stoul(argv[6]);code=s.run()?0:1;}
        else code=2;
    }catch(...){code=3;}LocalFree(argv);return code;}LocalFree(argv);
    INITCOMMONCONTROLSEX common{sizeof(common),ICC_STANDARD_CLASSES};InitCommonControlsEx(&common);CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    WNDCLASSW cls{};cls.lpfnWndProc=windowProc;cls.hInstance=instance;cls.lpszClassName=L"JanusDiagnosticRecorder";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);cls.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);RegisterClassW(&cls);
    HWND h=CreateWindowExW(0,cls.lpszClassName,L"Janus 诊断记录工具",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,960,640,nullptr,nullptr,instance,nullptr);if(!h)return 1;ShowWindow(h,show);
    MSG msg;while(GetMessageW(&msg,nullptr,0,0)>0){if(!IsDialogMessageW(h,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}
    CoUninitialize();return (int)msg.wParam;
}
