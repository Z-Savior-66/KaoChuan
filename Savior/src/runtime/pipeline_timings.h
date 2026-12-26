#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace runtime::timing {
enum class Step {
    CaptureRead, CaptureCopy, CaptureProcessQueue, CaptureConvertSubmit, CaptureDelivery,
    DetectorQueue, InputUploadCpu, InputUploadGpu, PreprocessGpu, InferenceSubmit,
    InferenceGpu, OutputCopyGpu, GpuWait, ColorQueue, ColorConvert, ColorCompute,
    ColorJoin, Postprocess, Nms, ControlPrepare, Controller, Pid, Path, Trigger,
    ControlTick, MoveEnqueue, MoveQueue, DriverSend, PreviewCopy, Count
};
struct Description {const char* key;const char* label;const char* meaning;};
inline constexpr Description descriptions[]{
    {"capture_read","采集回调→读出","包含主机调度与取样等待，不含采集卡内部传输"},
    {"capture_copy","采集缓冲复制","CPU 复制与裁切，包含分配，不是 USB 传输"},
    {"capture_process_queue","采集处理排队","原转换路径的待处理队列等待"},
    {"capture_convert_submit","采集转换提交","CPU 调用耗时；异步 GPU 完成不在此项内"},
    {"capture_delivery","采集回调→交接","采集回调到采集线程取得图像；包含前述采集阶段"},
    {"detector_queue","检测器最新槽等待","提交到检测器后，等待被检测线程选取"},
    {"upload_cpu","输入上传调用","主机提交或暂存上传的墙钟时间"},
    {"upload_gpu","输入上传 GPU","GPU 事件测量，可能含 GPU 调度间隙"},
    {"preprocess_gpu","模型预处理 GPU","含缩放、色彩、布局；Graph 分段不可用时不记录"},
    {"infer_submit","模型提交 CPU","enqueue/Graph launch 的调用耗时"},
    {"infer_gpu","模型执行 GPU","事件测量；不等于软件闭环延迟"},
    {"output_gpu","结果回传 GPU","GPU 到主机的完成耗时"},
    {"gpu_wait","推理完成等待 CPU","CPU 等待 GPU；与 GPU 阶段重叠，不可重复相加"},
    {"color_queue","同帧找色任务等待","检测器提交任务到找色线程开始执行"},
    {"color_convert","找色区域转换","NV12 小区域转换与完成等待，与搜索分别记录"},
    {"color_compute","找色搜索","搜索墙钟时间，含搜索 GPU 等待；不含 NV12 区域转换"},
    {"color_join","发布阶段找色衔接","并行时为剩余等待；串行时含执行，与找色子项不可重复相加"},
    {"postprocess","CPU 解码与后处理","检测结果解码/NMS 等，不含找色等待"},
    {"nms","NMS","属于 CPU 后处理子项"},
    {"control_prepare","控制输入准备","读取检测、过滤、配置和运动反馈；属于控制 Tick"},
    {"controller","跟踪选目标与控制","整个控制器更新，包含 PID 子项"},
    {"pid","PID 计算","纯控制公式计算，不含设备发送"},
    {"path","移动轨迹整形","移动输出的轨迹处理"},
    {"trigger","扳机处理","扳机判断或维护调用，不代表游戏中开火生效时间"},
    {"control_tick","控制 Tick","控制线程工作总时间，包含前述控制子项"},
    {"move_enqueue","控制消费→移动入队","控制处理到提交移动，包含控制阶段"},
    {"move_queue","移动排队与调度","进入软件移动槽至开始驱动发送，包括互斥等待"},
    {"driver_send","移动驱动发送调用","含协议处理和主机写入，不代表 HID/游戏已接收"},
    {"preview_copy","预览图像回读","后台预览/镭射图像回读，可能与推理重叠"}
};
inline constexpr size_t count=static_cast<size_t>(Step::Count);
static_assert(std::size(descriptions)==count);
inline int64_t nowNs(){return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();}
struct Event {Step step;double ms;int64_t capturedNs,finishedNs;uint64_t sequence;};
struct Samples {
    std::array<double,256> values{};
    uint64_t n=0;size_t size=0,next=0;int64_t updatedNs=0;
    double last=0,mean=0,p95=0,peak=0;
};
struct Registry {
    std::mutex mutex;
    std::array<Samples,count> steps{};
    std::deque<Event> events;
    std::atomic<bool> trace{false};
    uint64_t traceDropped=0;
};
inline Registry& registry(){static Registry r;return r;}
inline std::atomic<int>& modeBits(){static std::atomic<int> bits{-1};return bits;}
inline void setMode(bool raw,bool overlap,bool graph){modeBits()=(raw?1:0)|(overlap?2:0)|(graph?4:0);}
inline std::string modeText(){const int bits=modeBits().load();if(bits<0)return "等待图像";
    return std::string(bits&1?"NV12 按需处理":"原 BGR 路径")+" / "+
        (bits&2?"同帧找色并行":"找色串行或未启用")+" / "+(bits&4?"CUDA Graph":"普通提交");}
inline void note(Step step,double ms,int64_t capturedNs=0,uint64_t sequence=0){
    if(!std::isfinite(ms)||ms<0||size_t(step)>=count)return;
    const auto finished=nowNs();auto& r=registry();std::lock_guard lock(r.mutex);
    auto& s=r.steps[size_t(step)];s.last=ms;s.updatedNs=finished;
    s.values[s.next]=ms;s.next=(s.next+1)%s.values.size();s.size=std::min(s.size+1,s.values.size());
    s.peak=s.n?std::max(s.peak,ms):ms;++s.n;
    if(r.trace.load(std::memory_order_relaxed)){
        if(r.events.size()==8192){r.events.pop_front();++r.traceDropped;}
        r.events.push_back({step,ms,capturedNs,finished,sequence});
    }
}
inline void interval(Step step,int64_t start,int64_t end,int64_t capturedNs=0,uint64_t sequence=0){
    if(start>0&&end>=start)note(step,double(end-start)/1e6,capturedNs,sequence);
}
class Scope {
public:
    explicit Scope(Step step,int64_t capture=0,uint64_t sequence=0):step_(step),capture_(capture),sequence_(sequence),start_(nowNs()){}
    ~Scope(){finish();}
    void finish(){if(start_){interval(step_,start_,nowNs(),capture_,sequence_);start_=0;}}
private:Step step_;int64_t capture_;uint64_t sequence_;int64_t start_;
};
inline std::array<Samples,count> snapshot(){
    std::array<Samples,count> result;
    {auto& r=registry();std::lock_guard lock(r.mutex);result=r.steps;}
    const auto now=nowNs();
    for(auto& s:result){
        if(!s.size||now-s.updatedNs>2000000000LL){s.size=0;continue;}
        double sum=0;for(size_t i=0;i<s.size;++i)sum+=s.values[i];s.mean=sum/s.size;
        auto sorted=s.values;std::sort(sorted.begin(),sorted.begin()+s.size);
        s.p95=sorted[size_t(std::ceil(s.size*.95))-1];
    }return result;
}
inline void reset(){auto& r=registry();std::lock_guard lock(r.mutex);r.steps={};r.events.clear();r.traceDropped=0;modeBits()=-1;}
inline void traceEnabled(bool enabled){auto& r=registry();std::lock_guard lock(r.mutex);r.trace=enabled;r.events.clear();r.traceDropped=0;}
inline std::string summary(){
    const auto stages=snapshot();std::ostringstream out;out<<"STAGES_V2 mode_bits="<<modeBits().load()<<std::fixed<<std::setprecision(4);
    for(size_t i=0;i<count;++i){const auto& s=stages[i];out<<' '<<descriptions[i].key<<'=';
        if(!s.size)out<<"NA";else out<<s.mean<<",p95="<<s.p95<<",n="<<s.n;}
    return out.str();
}
inline std::string takeTrace(){
    std::deque<Event> events;uint64_t lost;
    {auto& r=registry();std::lock_guard lock(r.mutex);events.swap(r.events);lost=r.traceDropped;r.traceDropped=0;}
    std::ostringstream out;out<<std::fixed<<std::setprecision(6);
    if(lost)out<<"TRACE_DROPPED "<<lost<<'\n';
    for(const auto& e:events)out<<"STAGE "<<descriptions[size_t(e.step)].key<<" capture_ns="<<e.capturedNs
        <<" seq="<<e.sequence<<" finished_ns="<<e.finishedNs<<" ms="<<e.ms<<'\n';
    return out.str();
}
}
