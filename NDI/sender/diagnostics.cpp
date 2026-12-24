#include "diagnostics.h"
#include "scheduling.h"
#include <ws2tcpip.h>
#include <psapi.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string_view>

namespace sender {
namespace {
std::string utf8(const std::wstring& value) {
    int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}
std::string quoted(const std::string& value) {
    std::string out = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c < 32) out += ' ';
        else out += char(c);
    }
    return out+'"';
}
uint64_t ticks(FILETIME value) { return (uint64_t(value.dwHighDateTime)<<32)|value.dwLowDateTime; }
std::string registry(const wchar_t* path, const wchar_t* name) {
    wchar_t value[512]{}; DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path, name, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return "unavailable";
    return utf8(value);
}
struct Percentiles {
    // 0.05 ms buckets through 200 ms, plus overflow. Constant memory.
    std::array<uint64_t,4002> bins{};
    uint64_t count = 0; double sum = 0, maximum = 0;
    void add(double value) {
        value = std::max(0.0, value); ++count; sum += value; maximum = std::max(maximum,value);
        ++bins[std::min<size_t>(4001, size_t(value*20))];
    }
    double percentile(double fraction) const {
        uint64_t seen=0, target=uint64_t(std::ceil(count*fraction));
        for (size_t i=0;i<bins.size();++i) if ((seen+=bins[i])>=target) return i==4001?maximum:(i+1)*0.05;
        return maximum;
    }
};
// Only read-only NVML entry points are loaded. Missing metrics are null, never 0.
struct Nvml {
    using Device = void*;
    struct Util { unsigned gpu, memory; };
    // NVML v1 ABI: total, free, used bytes; this is allocation, not bandwidth.
    struct Memory { unsigned long long total, free, used; };
    HMODULE module = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool initialized = false;
    template<class T> T proc(const char* name) { return module?reinterpret_cast<T>(GetProcAddress(module,name)):nullptr; }
    using Simple = int(*)();
    using Count = int(*)(unsigned*);
    using Handle = int(*)(unsigned,Device*);
    using Name = int(*)(Device,char*,unsigned);
    using Utilization = int(*)(Device,Util*);
    using MemoryInfo = int(*)(Device,Memory*);
    using Scalar = int(*)(Device,unsigned*);
    using ClockInfo = int(*)(Device,unsigned,unsigned*);
    using Reasons = int(*)(Device,unsigned long long*);
    Simple shutdown = proc<Simple>("nvmlShutdown");
    Count count = proc<Count>("nvmlDeviceGetCount_v2");
    Handle handle = proc<Handle>("nvmlDeviceGetHandleByIndex_v2");
    Name name = proc<Name>("nvmlDeviceGetName");
    Utilization utilization = proc<Utilization>("nvmlDeviceGetUtilizationRates");
    MemoryInfo memoryInfo = proc<MemoryInfo>("nvmlDeviceGetMemoryInfo");
    Scalar power = proc<Scalar>("nvmlDeviceGetPowerUsage");
    ClockInfo clock = proc<ClockInfo>("nvmlDeviceGetClockInfo");
    ClockInfo temperature = proc<ClockInfo>("nvmlDeviceGetTemperature");
    Reasons reasons = proc<Reasons>("nvmlDeviceGetCurrentClocksThrottleReasons");
    Nvml() { auto init=proc<Simple>("nvmlInit_v2"); initialized=init&&shutdown&&init()==0; }
    ~Nvml() { if(initialized) shutdown(); if(module) FreeLibrary(module); }
    void sample(std::ostream& out) {
        unsigned n=0;
        if(!initialized||!count||!handle||count(&n)!=0) { out<<"null"; return; }
        out<<'[';
        for(unsigned i=0;i<n;++i) {
            if(i) out<<',';
            Device device=nullptr; int status=handle(i,&device);
            out<<"{\"index\":"<<i<<",\"status\":"<<status;
            if(status==0) {
                char text[128]{}; if(name&&name(device,text,sizeof(text))==0) out<<",\"name\":"<<quoted(text);
                Util u{}; int r=utilization?utilization(device,&u):-1;
                out<<",\"util_status\":"<<r<<",\"gpu_percent\":";
                if(!r) out<<u.gpu; else out<<"null";
                out<<",\"memory_busy_percent\":"; if(!r) out<<u.memory; else out<<"null";
                Memory memory{}; const int memoryStatus=memoryInfo?memoryInfo(device,&memory):-1;
                out<<",\"vram_status\":"<<memoryStatus<<",\"vram_total_mb\":";
                if(!memoryStatus) out<<memory.total/1048576.0; else out<<"null";
                out<<",\"vram_used_mb\":"; if(!memoryStatus) out<<memory.used/1048576.0; else out<<"null";
                out<<",\"vram_free_mb\":"; if(!memoryStatus) out<<memory.free/1048576.0; else out<<"null";
                unsigned value=0;
                out<<",\"power_w\":"; if(power&&power(device,&value)==0) out<<value/1000.0; else out<<"null";
                out<<",\"graphics_mhz\":"; if(clock&&clock(device,0,&value)==0) out<<value; else out<<"null";
                out<<",\"memory_mhz\":"; if(clock&&clock(device,2,&value)==0) out<<value; else out<<"null";
                out<<",\"temperature_c\":"; if(temperature&&temperature(device,0,&value)==0) out<<value; else out<<"null";
                unsigned long long mask=0;
                out<<",\"clock_limit_reasons\":"; if(reasons&&reasons(device,&mask)==0) out<<mask; else out<<"null";
            }
            out<<'}';
        }
        out<<']';
    }
};
struct Telemetry {
    Nvml nvml;
    uint64_t previousCpu=0, previousIdle=0, previousSystem=0;
    double previousMs=0;
    std::map<DWORD,uint64_t> threadCpu;
    std::map<ULONG,std::pair<uint64_t,uint64_t>> network;
    void sample(std::ostream& out, double time, uint64_t dropped, uint64_t attempts, uint64_t ns, uint64_t maxNs) {
        const auto sampleStart=Clock::now();
        const double elapsed=time-previousMs;
        FILETIME creation{},exit{},kernel{},user{},idle{},sysKernel{},sysUser{};
        SYSTEM_INFO info{}; GetNativeSystemInfo(&info);
        GetProcessTimes(GetCurrentProcess(),&creation,&exit,&kernel,&user);
        uint64_t cpu=ticks(kernel)+ticks(user);
        GetSystemTimes(&idle,&sysKernel,&sysUser);
        uint64_t total=ticks(sysKernel)+ticks(sysUser), idleTicks=ticks(idle);
        PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb=sizeof(memory);
        GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory));
        MEMORYSTATUSEX systemMemory{}; systemMemory.dwLength=sizeof(systemMemory);
        const bool memoryAvailable=GlobalMemoryStatusEx(&systemMemory)!=FALSE;
        PERFORMANCE_INFORMATION commit{}; commit.cb=sizeof(commit);
        const bool commitAvailable=GetPerformanceInfo(&commit,sizeof(commit))!=FALSE;
        DWORD foreground=0; GetWindowThreadProcessId(GetForegroundWindow(),&foreground);
        std::wstring processName=L"unavailable";
        if(HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,foreground)) {
            wchar_t path[32768]{}; DWORD size=DWORD(std::size(path));
            if(QueryFullProcessImageNameW(process,0,path,&size)) processName=std::filesystem::path(path).filename().wstring();
            CloseHandle(process);
        }
        out<<std::fixed<<std::setprecision(4)<<"{\"t_ms\":"<<time<<",\"foreground_pid\":"<<foreground<<",\"foreground_process\":"<<quoted(utf8(processName));
        out<<",\"sender_cpu_cores\":"; if(previousMs>0&&elapsed>0) out<<(cpu-previousCpu)/(elapsed*10000); else out<<"null";
        out<<",\"system_cpu_percent\":"; if(previousSystem&&total>previousSystem) out<<100.0*(1.0-double(idleTicks-previousIdle)/double(total-previousSystem)); else out<<"null";
        out<<",\"working_set_mb\":"<<memory.WorkingSetSize/1048576.0<<",\"available_memory_mb\":";
        if(memoryAvailable) out<<systemMemory.ullAvailPhys/1048576.0; else out<<"null";
        out<<",\"total_memory_mb\":"; if(memoryAvailable) out<<systemMemory.ullTotalPhys/1048576.0; else out<<"null";
        out<<",\"memory_load_percent\":"; if(memoryAvailable) out<<systemMemory.dwMemoryLoad; else out<<"null";
        out<<",\"commit_total_mb\":"; if(commitAvailable) out<<double(commit.CommitTotal)*commit.PageSize/1048576.0; else out<<"null";
        out<<",\"commit_limit_mb\":"; if(commitAvailable) out<<double(commit.CommitLimit)*commit.PageSize/1048576.0; else out<<"null";
        // Includes soft faults; disk-backed hard faults require ETW.
        out<<",\"sender_page_fault_count\":"<<memory.PageFaultCount<<",\"sample_qpc\":"<<qpcNow();
        out<<",\"capture_processes\":[";
        HANDLE processes=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0); bool processFirst=true; unsigned processCount=0;
        bool processInventoryOk=false;
        if(processes!=INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W item{}; item.dwSize=sizeof(item);
            processInventoryOk=bool(Process32FirstW(processes,&item));
            if(processInventoryOk) do {
                ++processCount;
                if(_wcsicmp(item.szExeFile,L"ndi_sender.exe")&&_wcsicmp(item.szExeFile,L"FNSender.exe")&&
                   _wcsicmp(item.szExeFile,L"FNSenderPersonal.exe")&&_wcsicmp(item.szExeFile,L"obs64.exe")&&
                   _wcsicmp(item.szExeFile,L"DeltaForceClient-Win64-Shipping.exe")&&_wcsicmp(item.szExeFile,L"ToDesk.exe")&&
                   _wcsicmp(item.szExeFile,L"NVIDIA Overlay.exe")&&_wcsicmp(item.szExeFile,L"NVIDIAOverlay.exe")) continue;
                if(!processFirst) out<<','; processFirst=false;
                out<<"{\"pid\":"<<item.th32ProcessID<<",\"name\":"<<quoted(utf8(item.szExeFile))<<'}';
            } while(Process32NextW(processes,&item));
            CloseHandle(processes);
        }
        out<<"],\"process_inventory_count\":"<<processCount<<",\"process_inventory_ok\":"<<(processInventoryOk?"true":"false")
           <<",\"process_inventory_scope\":\"sender-visible process view; absence is not proof of no competing capture\"";
        out<<",\"priority_class\":"<<GetPriorityClass(GetCurrentProcess())<<",\"trace_dropped\":"<<dropped<<",\"trace_calls\":"<<attempts
           <<",\"trace_enqueue_total_ms\":"<<ns/1000000.0<<",\"trace_enqueue_max_ms\":"<<maxNs/1000000.0;
        out<<",\"threads\":[";
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0); bool first=true;
        if(snapshot!=INVALID_HANDLE_VALUE) {
            THREADENTRY32 entry{}; entry.dwSize=sizeof(entry);
            if(Thread32First(snapshot,&entry)) do {
                if(entry.th32OwnerProcessID!=GetCurrentProcessId()) continue;
                HANDLE thread=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
                if(!thread) continue;
                if(GetThreadTimes(thread,&creation,&exit,&kernel,&user)) {
                    uint64_t now=ticks(kernel)+ticks(user); auto old=threadCpu.find(entry.th32ThreadID);
                    if(!first) out<<','; first=false;
                    out<<"{\"tid\":"<<entry.th32ThreadID<<",\"priority\":"<<GetThreadPriority(thread)<<",\"cpu_ms\":";
                    if(old!=threadCpu.end()&&now>=old->second) out<<(now-old->second)/10000.0; else out<<"null";
                    out<<'}'; threadCpu[entry.th32ThreadID]=now;
                }
                CloseHandle(thread);
            } while(Thread32Next(snapshot,&entry));
            CloseHandle(snapshot);
        }
        out<<"],\"nvidia_driver\":";
        using Driver=int(*)(char*,unsigned);
        auto driver=nvml.proc<Driver>("nvmlSystemGetDriverVersion"); char version[128]{};
        if(nvml.initialized&&driver&&driver(version,sizeof(version))==0) out<<quoted(version); else out<<"null";
        out<<",\"gpus\":"; nvml.sample(out);
        out<<",\"network\":["; first=true; PMIB_IF_TABLE2 table=nullptr;
        if(GetIfTable2(&table)==NO_ERROR) {
            for(ULONG i=0;i<table->NumEntries;++i) {
                const auto& row=table->Table[i]; if(row.OperStatus!=IfOperStatusUp||row.Type==IF_TYPE_SOFTWARE_LOOPBACK||row.InterfaceAndOperStatusFlags.FilterInterface||!row.TransmitLinkSpeed) continue;
                if(!first) out<<','; first=false;
                out<<"{\"index\":"<<row.InterfaceIndex<<",\"adapter\":"<<quoted(utf8(row.Description))<<",\"tx_link_mbps\":"<<row.TransmitLinkSpeed/1000000.0;
                auto old=network.find(row.InterfaceIndex);
                out<<",\"tx_mbps\":"; if(old!=network.end()&&elapsed>0&&row.OutOctets>=old->second.second) out<<(row.OutOctets-old->second.second)*0.008/elapsed; else out<<"null";
                out<<",\"rx_mbps\":"; if(old!=network.end()&&elapsed>0&&row.InOctets>=old->second.first) out<<(row.InOctets-old->second.first)*0.008/elapsed; else out<<"null";
                out<<",\"out_errors_total\":"<<row.OutErrors<<",\"out_discards_total\":"<<row.OutDiscards<<",\"in_errors_total\":"<<row.InErrors<<",\"in_discards_total\":"<<row.InDiscards<<'}';
                network[row.InterfaceIndex]={row.InOctets,row.OutOctets};
            }
            FreeMibTable(table);
        }
        out<<"],\"sample_duration_ms\":"<<std::chrono::duration<double,std::milli>(Clock::now()-sampleStart).count()<<"}\n";
        previousCpu=cpu; previousIdle=idleTicks; previousSystem=total; previousMs=time;
    }
};
}
double Diagnostics::ms(Clock::time_point time) const { return std::chrono::duration<double,std::milli>(time-start_).count(); }
std::string Diagnostics::pathUtf8() const { return utf8(directory_.wstring()); }
Diagnostics::Diagnostics(const Options& options) {
    normalScheduling_=options.normalScheduling;
    wchar_t path[32768]{};
    if(!GetModuleFileNameW(nullptr,path,DWORD(std::size(path)))) throw std::runtime_error("Cannot locate diagnostic output folder");
    SYSTEMTIME time{}; GetLocalTime(&time);
    std::ostringstream id; id<<std::setfill('0')<<std::setw(4)<<time.wYear<<std::setw(2)<<time.wMonth<<std::setw(2)<<time.wDay<<'-'<<std::setw(2)<<time.wHour<<std::setw(2)<<time.wMinute<<std::setw(2)<<time.wSecond<<'-'<<std::setw(3)<<time.wMilliseconds<<'-'<<GetCurrentProcessId();
    sessionId_=id.str(); directory_=std::filesystem::path(path).parent_path()/L"logs"/std::filesystem::path(sessionId_);
    std::filesystem::create_directories(directory_.parent_path());
    for(unsigned n=1;!std::filesystem::create_directory(directory_);++n) directory_=directory_.parent_path()/(id.str()+"-"+std::to_string(n));
    sessionId_=directory_.filename().string();
    std::ofstream config(directory_/L"session.json",std::ios::binary);
    if(!config) throw std::runtime_error("Cannot write diagnostic session; test has not started");
    SYSTEM_INFO system{}; GetNativeSystemInfo(&system); LARGE_INTEGER frequency{}; QueryPerformanceFrequency(&frequency);
    const auto anchorBefore=qpcNow(); const auto anchorClock=Clock::now();
    FILETIME anchorUtc{}; GetSystemTimePreciseAsFileTime(&anchorUtc); const auto anchorAfter=qpcNow();
    config<<"{\n\"schema\":1,\"build\":"<<quoted(BuildVersion)<<",\"compiled\":"<<quoted(__DATE__ " " __TIME__)<<",\"session\":"<<quoted(sessionId_)
      <<",\"pid\":"<<GetCurrentProcessId()<<",\"executable\":"<<quoted(utf8(path))<<",\"source_name\":"<<quoted(options.name)
      <<",\"target_fps\":"<<options.fps<<",\"monitor\":"<<options.monitor<<",\"roi_side\":"<<options.side
      <<",\"uyvy\":"<<options.uyvy<<",\"capture_only\":"<<options.captureOnly<<",\"test_pattern\":"<<options.pattern<<",\"static_pattern\":"<<options.staticPattern<<",\"jitter_pattern\":"<<options.jitter
      <<",\"pattern_fps\":"<<options.patternFps
      <<",\"pattern_refresh\":"<<options.patternRefresh
      <<",\"send_queue_capacity\":"<<(options.latestFrame?1:3)<<",\"cpu_buffer_count\":6"
      <<",\"send_pacing\":"<<quoted(options.latestFrame?"latest_arrival":"fixed_deadline")
      <<",\"latest_frame\":"<<options.latestFrame
      <<",\"serial_capture\":"<<options.serialCapture<<",\"plaintext_diagnostic\":"<<options.plaintext<<",\"seconds_limit\":"<<options.seconds
      <<",\"polling_readback\":"<<options.pollingReadback
      <<",\"legacy_capture\":"<<options.legacyCapture
      <<",\"split_capture\":"<<options.splitCapture
      <<",\"normal_scheduling\":"<<options.normalScheduling
      <<",\"trace_stages\":"<<options.traceStages<<",\"trace_gpu_all\":"<<options.traceGpuAll<<",\"acquire_only\":"<<options.acquireOnly
      <<",\"color_conversion\":"<<quoted(options.acquireOnly?"none":options.uyvy?(options.gpuUyvy?"gpu":"cpu_sse2"):"none")
      <<",\"capture_pipeline\":"<<quoted(options.acquireOnly?"acquire_only":options.legacyCapture||options.serialCapture?"shared_context":options.splitCapture?"independent_devices":"direct_staging")
      <<",\"pending_limit\":"<<(options.acquireOnly?0:options.serialCapture?1:options.legacyCapture?2:4)
      <<",\"readback_wake_on_submission\":"<<(!options.acquireOnly&&!options.legacyCapture&&!options.serialCapture)
      <<",\"logical_processors\":"<<system.dwNumberOfProcessors<<",\"qpc_frequency\":"<<frequency.QuadPart
      <<",\"qpc_anchor\":"<<(anchorBefore+(anchorAfter-anchorBefore)/2)
      <<",\"utc_anchor_filetime\":"<<ticks(anchorUtc)
      <<std::fixed<<std::setprecision(6)<<",\"qpc_anchor_ms\":"<<ms(anchorClock)
      <<",\"qpc_anchor_uncertainty_ms\":"<<1000.0*(anchorAfter-anchorBefore)/frequency.QuadPart
      <<",\"cpu\":"<<quoted(registry(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",L"ProcessorNameString"))
      <<",\"windows_product\":"<<quoted(registry(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",L"ProductName"))
      <<",\"windows_build\":"<<quoted(registry(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",L"CurrentBuildNumber"))
      <<",\"policy\":"<<quoted(options.latestFrame?
          "capture uncapped; one latest pending ready image; submit on arrival without target-rate waiting or repeats; fps is nominal NDI metadata; busy sender replaces oldest pending; NDI clock_video=false":
          "capture uncapped; bounded three-frame ordered ready queue; fixed-phase target-rate output; overflow replaces oldest; stale backlog discarded after three ready-age periods; repeats counted separately; whole missed output slots reported; NDI clock_video=false")
      <<",\"measurement_scope\":\"sender only; send means async submission, not remote delivery; source_ms is DXGI LastPresentTime, not game render time; GPU readback includes scheduling and notification; no screenshots or keys\"}\n";
    config.close(); if(!config) throw std::runtime_error("Cannot save diagnostic configuration");
    // Fail before starting capture if any required stream cannot be opened.
    for(const auto* file:{L"events.jsonl",L"system.jsonl",L"performance.log"}) {
        std::ofstream probe(directory_/file,std::ios::binary); if(!probe) throw std::runtime_error("Cannot create diagnostic stream");
    }
    events_.reserve(Capacity); messages_.reserve(128);
    wake_=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!wake_) throw std::runtime_error("Cannot create diagnostic writer stop event");
    try { writer_=std::thread([this]{write();}); } catch(...) { CloseHandle(wake_); throw; }
}
Diagnostics::~Diagnostics() {
    SetEvent(wake_); if(writer_.joinable()) writer_.join(); CloseHandle(wake_);
}
void Diagnostics::complete() {
    complete_=true; SetEvent(wake_); if(writer_.joinable()) writer_.join();
}
void Diagnostics::record(const char* event,uint64_t epoch,uint64_t frame,Clock::time_point begin,std::initializer_list<Field> fields) {
    const auto end=Clock::now();
    Event value; value.name=event; value.epoch=epoch; value.frame=frame; value.thread=GetCurrentThreadId(); value.begin=ms(begin); value.end=ms(end);
    value.count=unsigned(std::min(fields.size(),value.fields.size())); std::copy_n(fields.begin(),value.count,value.fields.begin());
    if(fields.size()>value.fields.size()) ++fieldOverflow_;
    { std::lock_guard lock(mutex_); if(events_.size()<Capacity) events_.push_back(value); else ++dropped_; }
    const auto ns=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-end).count());
    ++attempts_; enqueueNs_.fetch_add(ns); auto maximum=enqueueMaxNs_.load();
    while(ns>maximum&&!enqueueMaxNs_.compare_exchange_weak(maximum,ns)) {}
}
void Diagnostics::message(const std::string& value) {
    std::ostringstream line; line<<std::fixed<<std::setprecision(3)<<ms(Clock::now())<<"ms "<<value;
    std::lock_guard lock(mutex_); if(messages_.size()<1024) messages_.push_back(line.str()); else ++dropped_;
}
void Diagnostics::write() {
    try {
        record("thread_logger",0,0,Clock::now());
        ThreadScheduling writerScheduling(*this,"scheduler_logger",nullptr,"background",!normalScheduling_);
        std::ofstream events(directory_/L"events.jsonl",std::ios::binary|std::ios::app), system(directory_/L"system.jsonl",std::ios::binary|std::ios::app), log(directory_/L"performance.log",std::ios::binary|std::ios::app);
        events<<std::fixed<<std::setprecision(6);
        std::vector<Event> batch; batch.reserve(Capacity); std::vector<std::string> messages; messages.reserve(128);
        std::map<std::string,uint64_t> counts, windowCounts; std::map<std::string,Percentiles> timings, windowTimings;
        std::map<std::string,DWORD> roles;
        std::map<std::string,double> captureSetup;
        std::map<std::string,std::map<std::string,double>> scheduling;
        Telemetry telemetry; auto nextSample=Clock::now(); uint64_t written=0, liveErrors=0;
        double windowStart=0;
        for(;;) {
            const bool stopping=WaitForSingleObject(wake_,250)==WAIT_OBJECT_0;
            { std::lock_guard lock(mutex_); batch.swap(events_); messages.swap(messages_); }
            for(const auto& value:batch) {
                events<<"{\"event\":"<<quoted(value.name)<<",\"begin_ms\":"<<value.begin<<",\"t_ms\":"<<value.end<<",\"duration_ms\":"<<value.end-value.begin<<",\"epoch\":"<<value.epoch<<",\"frame\":"<<value.frame<<",\"tid\":"<<value.thread;
                for(unsigned i=0;i<value.count;++i) events<<','<<quoted(value.fields[i].name)<<':'<<value.fields[i].value;
                events<<"}\n"; ++written; ++counts[value.name]; timings[std::string(value.name)+".duration_ms"].add(value.end-value.begin);
                ++windowCounts[value.name];
                if(std::string_view(value.name).starts_with("thread_")) roles[value.name]=value.thread;
                if(std::string_view(value.name).starts_with("scheduler_")) {
                    auto& state=scheduling[value.name]; state.clear(); state["tid"]=double(value.thread);
                    for(unsigned i=0;i<value.count;++i) state[value.fields[i].name]=value.fields[i].value;
                }
                if(std::string_view(value.name)=="capture_setup") {
                    captureSetup.clear(); captureSetup["epoch"]=double(value.epoch);
                    for(unsigned i=0;i<value.count;++i) captureSetup[value.fields[i].name]=value.fields[i].value;
                }
                for(unsigned i=0;i<value.count;++i) {
                    std::string key=value.fields[i].name;
                    if(key.ends_with("_ms")&&key!="source_ms"&&key!="ready_ms"&&key!="deadline_ms"&&key!="capture_ms"&&value.fields[i].value>=0) {
                        timings[std::string(value.name)+"."+key].add(value.fields[i].value);
                        if(key=="readback_ms"||key=="convert_ms"||key=="map_ms"||key=="finalize_lock_ms"||key=="lock_ms"||key=="queue_delay_ms"||key=="roi_gpu_ms"||key=="gpu_work_ms"||key=="call_ms")
                            windowTimings[std::string(value.name)+"."+key].add(value.fields[i].value);
                    }
                }
                if(std::string_view(value.name)=="acquire") for(unsigned i=0;i<value.count;++i)
                    if(std::string_view(value.fields[i].name)=="accumulated") {
                        windowCounts["desktop_updates"]+=uint64_t(value.fields[i].value);
                        windowCounts["desktop_merged"]+=uint64_t(std::max(0.0,value.fields[i].value-1));
                    }
            }
            for(const auto& value:messages) log<<value<<'\n';
            batch.clear(); messages.clear();
            if(Clock::now()>=nextSample||stopping) {
                telemetry.sample(system,ms(Clock::now()),dropped_,attempts_,enqueueNs_,enqueueMaxNs_);
                // Only the background writer formats this one-second snapshot.
                // Atomic publication lets online readers avoid partial JSON.
                const double now=ms(Clock::now()), elapsed=now-windowStart;
                const auto temporary=directory_/L"live.json.tmp", live=directory_/L"live.json";
                std::ofstream snapshot(temporary,std::ios::binary);
                snapshot<<std::fixed<<std::setprecision(6)<<"{\"session\":"<<quoted(sessionId_)<<",\"pid\":"<<GetCurrentProcessId()
                    <<",\"t_ms\":"<<now<<",\"window_begin_ms\":"<<windowStart<<",\"window_ms\":"<<elapsed
                    <<",\"stopped\":"<<(stopping?"true":"false")<<",\"trace_dropped\":"<<dropped_
                    <<",\"field_overflow\":"<<fieldOverflow_<<",\"io_failed\":"<<(ioFailed_?"true":"false")
                    <<",\"live_write_errors\":"<<liveErrors<<",\"counts\":{";
                bool first=true; for(const auto& [key,count]:counts) {if(!first) snapshot<<','; first=false; snapshot<<quoted(key)<<':'<<count;}
                snapshot<<"},\"thread_roles\":{"; first=true;
                for(const auto& [key,tid]:roles) {if(!first) snapshot<<','; first=false; snapshot<<quoted(key)<<':'<<tid;}
                snapshot<<"},\"thread_scheduling\":{"; first=true;
                for(const auto& [role,state]:scheduling) {
                    if(!first) snapshot<<','; first=false; snapshot<<quoted(role)<<":{"; bool fieldFirst=true;
                    for(const auto& [key,value]:state) {if(!fieldFirst) snapshot<<','; fieldFirst=false; snapshot<<quoted(key)<<':'<<value;}
                    snapshot<<'}';
                }
                snapshot<<"},\"capture_setup\":{"; first=true;
                for(const auto& [key,value]:captureSetup) {if(!first) snapshot<<','; first=false; snapshot<<quoted(key)<<':'<<value;}
                snapshot<<"},\"rates\":{"; first=true;
                for(const char* name:{"desktop_updates","desktop_merged","acquire","readback","send_fresh","send_repeat","drop_readback","drop_mailbox","drop_pending","wait_capacity","pool_busy"}) {
                    if(!first) snapshot<<','; first=false; snapshot<<quoted(name)<<':'<<(elapsed>0?windowCounts[name]*1000.0/elapsed:0);
                }
                snapshot<<"},\"timings_ms\":{"; first=true;
                for(const auto& [key,value]:windowTimings) {if(!first) snapshot<<','; first=false;
                    snapshot<<quoted(key)<<":{\"n\":"<<value.count<<",\"mean\":"<<value.sum/value.count
                        <<",\"p99_upper\":"<<value.percentile(.99)<<",\"max\":"<<value.maximum<<'}';}
                snapshot<<"}}\n"; snapshot.close();
                if(!snapshot||!MoveFileExW(temporary.c_str(),live.c_str(),MOVEFILE_REPLACE_EXISTING)) ++liveErrors;
                windowStart=now; windowCounts.clear(); windowTimings.clear();
                nextSample=Clock::now()+std::chrono::seconds(1);
            }
            events.flush(); system.flush(); log.flush();
            if(!events||!system||!log) ioFailed_=true;
            if(stopping) break;
        }
        std::ofstream summary(directory_/L"summary.json",std::ios::binary);
        summary<<std::fixed<<std::setprecision(6)<<"{\"session\":"<<quoted(sessionId_)<<",\"clean_stop\":"<<(complete_?"true":"false")<<",\"io_failed\":"<<(ioFailed_?"true":"false")<<",\"elapsed_ms\":"<<ms(Clock::now())<<",\"trace_events\":"<<written<<",\"trace_dropped\":"<<dropped_<<",\"trace_enqueue_total_ms\":"<<enqueueNs_/1000000.0<<",\"trace_enqueue_max_ms\":"<<enqueueMaxNs_/1000000.0<<",\"counts\":{";
        bool first=true; for(const auto& [key,count]:counts) { if(!first) summary<<','; first=false; summary<<quoted(key)<<':'<<count; }
        summary<<"},\"field_overflow\":"<<fieldOverflow_<<",\"live_write_errors\":"<<liveErrors<<",\"timings_ms\":{"; first=true;
        for(const auto& [key,value]:timings) { if(!first) summary<<','; first=false; summary<<quoted(key)<<":{\"n\":"<<value.count<<",\"mean\":"<<value.sum/value.count<<",\"p50_upper\":"<<value.percentile(.50)<<",\"p95_upper\":"<<value.percentile(.95)<<",\"p99_upper\":"<<value.percentile(.99)<<",\"max\":"<<value.maximum<<'}'; }
        summary<<"}}\n"; summary.close(); if(!summary) ioFailed_=true;
    } catch(...) { ioFailed_=true; }
}
}
