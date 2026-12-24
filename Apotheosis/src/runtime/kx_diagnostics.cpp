#include "kx_diagnostics.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

namespace runtime::kx {
namespace {
int64_t clockNs(){return std::chrono::duration_cast<std::chrono::nanoseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();}
constexpr size_t historyFrames=40,preFrames=24,postFrames=8,maxClips=16;
constexpr size_t pixelBudget=192ull*1024*1024,maxEvents=100000;
struct Image {
    int64_t capture=0,recorded=0;uint64_t ordinal=0;
    int width=0,height=0,left=0,top=0,sourceWidth=0,sourceHeight=0;
    double copyMs=0;std::string backend;
    std::vector<uint8_t> y;
};
using ImagePtr=std::shared_ptr<Image>;
struct Inference {int64_t capture=0,time=0;uint64_t sequence=0;int width=0,height=0,mode=0,hotkey=-1;std::vector<Box> boxes;};
struct Send {int64_t capture=0,begin=0,end=0;int dx=0,dy=0;bool success=false;};
struct Received {int64_t capture=0;uint64_t ordinal=0;bool image=false;};
struct Clip {int64_t trigger=0,source=0;size_t remaining=postFrames;std::vector<ImagePtr> images;};
struct Session {
    int64_t started=0,ended=0,lastSend=0;
    uint64_t received=0,dropped=0,imageCount=0;
    size_t retainedBytes=0;
    std::filesystem::path directory;
    std::deque<ImagePtr> history;
    std::vector<Received> captures;
    std::vector<Inference> inferences;
    std::vector<ControlRecord> controls;
    std::vector<Send> sends;
    std::vector<Clip> clips;
};
void writeReport(const Session& s);
struct Recorder {
    std::mutex mutex,lifecycle;
    std::condition_variable cv;
    Session session;
    Status result;
    std::thread worker;
    bool saving=false;
    ~Recorder(){shutdown();}
};
Recorder& recorder(){static Recorder r;return r;}
// Try-locks bound interference on acquisition/control threads. Every lost
// diagnostic record is counted and makes a claim of complete coverage invalid.
std::atomic<uint64_t> contentionDrops{0};
std::atomic<uint64_t> receivedFrames{0};
void dropped(){contentionDrops.fetch_add(1,std::memory_order_relaxed);}
bool usable(const Session& s,int64_t cap){return cap>=s.started;}
void writeBmp(const std::filesystem::path& file,const Image& im){
    std::ofstream out(file,std::ios::binary);out.exceptions(std::ios::badbit|std::ios::failbit);
    auto u16=[&](uint16_t v){char b[]{char(v),char(v>>8)};out.write(b,2);};
    auto u32=[&](uint32_t v){char b[]{char(v),char(v>>8),char(v>>16),char(v>>24)};out.write(b,4);};
    const uint32_t row=(im.width+3u)&~3u,offset=14+40+256*4;
    out.write("BM",2);u32(offset+row*im.height);u32(0);u32(offset);
    u32(40);u32(im.width);u32(im.height);u16(1);u16(8);u32(0);u32(row*im.height);
    u32(0);u32(0);u32(256);u32(256);
    for(unsigned i=0;i<256;++i){out.put(char(i));out.put(char(i));out.put(char(i));out.put(0);}
    const char zeros[4]{};
    for(int y=im.height-1;y>=0;--y){out.write(reinterpret_cast<const char*>(im.y.data()+size_t(y)*im.width),im.width);out.write(zeros,row-im.width);}
}
void writeReport(const Session& s){
    std::filesystem::create_directories(s.directory/"frames");
    std::map<int64_t,ImagePtr> images;
    for(const auto& c:s.clips)for(const auto& f:c.images)images.emplace(f->capture,f);
    // A session with no successful movement still yields a useful final window.
    if(images.empty())for(const auto& f:s.history)images.emplace(f->capture,f);
    auto output=[&](const char* name){std::ofstream f(s.directory/name,std::ios::binary);f.exceptions(std::ios::badbit|std::ios::failbit);return f;};
    auto captureCsv=output("capture.csv");captureCsv<<"capture_ns,source_ordinal,image_recorded\n";
    for(const auto& c:s.captures)captureCsv<<c.capture<<','<<c.ordinal<<','<<c.image<<'\n';
    auto frameCsv=output("frames.csv");frameCsv<<"capture_ns,source_ordinal,backend,source_width,source_height,left,top,width,height,copy_ms,file\n";
    for(const auto& [cap,f]:images){
        const auto name="f_"+std::to_string(cap)+".bmp";writeBmp(s.directory/"frames"/name,*f);
        frameCsv<<cap<<','<<f->ordinal<<','<<f->backend<<','<<f->sourceWidth<<','<<f->sourceHeight<<','<<f->left<<','<<f->top<<','<<f->width<<','<<f->height<<','<<f->copyMs<<",frames/"<<name<<'\n';
    }
    auto detCsv=output("detections.csv");detCsv<<"capture_ns,sequence,published_ns,width,height,mode_bits,hotkey,detection_count,box_index,class,confidence,x,y,w,h\n";
    for(const auto& d:s.inferences){
        auto prefix=[&]{detCsv<<d.capture<<','<<d.sequence<<','<<d.time<<','<<d.width<<','<<d.height<<','<<d.mode<<','<<d.hotkey<<','<<d.boxes.size()<<',';};
        if(d.boxes.empty()){prefix();detCsv<<"-1,-1,0,0,0,0,0\n";}
        for(size_t i=0;i<d.boxes.size();++i){const auto& b=d.boxes[i];prefix();detCsv<<i<<','<<b.classId<<','<<b.confidence<<','<<b.x<<','<<b.y<<','<<b.w<<','<<b.h<<'\n';}
    }
    auto ctlCsv=output("control.csv");ctlCsv<<"capture_ns,sequence,event_ns,hotkey,candidates,fresh,cross_fresh,has_target,engaged,ready,waiting,idle_reason,target_id,target_class,lock_state,dx,dy,gate\n";
    for(const auto& c:s.controls)ctlCsv<<c.captureNs<<','<<c.sequence<<','<<c.timeNs<<','<<c.hotkey<<','<<c.candidates<<','<<c.fresh<<','<<c.crossFresh<<','<<c.hasTarget<<','<<c.engaged<<','<<c.ready<<','<<c.waiting<<','<<c.idle<<','<<c.targetId<<','<<c.targetClass<<','<<c.lockState<<','<<c.dx<<','<<c.dy<<','<<c.gate<<'\n';
    auto sendCsv=output("sends.csv");sendCsv<<"capture_ns,begin_ns,end_ns,success,dx,dy\n";
    for(const auto& m:s.sends)sendCsv<<m.capture<<','<<m.begin<<','<<m.end<<','<<m.success<<','<<m.dx<<','<<m.dy<<'\n';
    auto manifest=output("session.txt");
    manifest<<"Kx frame diagnostics v1\nstarted_ns="<<s.started<<"\nended_ns="<<s.ended<<"\nreceived="<<s.received
      <<"\nrecorded_images="<<s.imageCount<<"\nsaved_images="<<images.size()<<"\nclips="<<s.clips.size()<<"\ndropped_diagnostic_records="<<s.dropped
      <<"\npre_frames="<<preFrames<<"\npost_frames="<<postFrames<<"\n";
    manifest<<u8"手动确认首个可见目标帧；检测框为实际发布的后处理结果，不含被阈值过滤的原始候选。\n"
      <<u8"capture.csv 包含接收回调记录，可检查中间是否有未送入检测器的帧。\n"
      <<u8"灰度图片来自 GPU 转换前的原始 CPU 缓冲，中心最多 640×640，超出区域不在图中。\n"
      <<u8"source_ordinal 跳号或 dropped_diagnostic_records 非零时，不能断言中间没有更早目标帧。\n"
      <<u8"发送成功只指驱动调用返回成功，不代表主机 HID 或游戏已生效。\n"
      <<u8"诊断会增加 CPU 缓冲锁定、灰度复制和记录开销；copy_ms 不含 MF 缓冲映射成本。\n"
      <<u8"整个测试保持原采集/找色/模型设置，不用本报告推算采集卡内部延迟。\n";
    auto html=output("index.html");
    html<<R"HTML(<!doctype html><meta charset="utf-8"><title>Kx 逐帧诊断</title>
<style>body{font:16px "Microsoft YaHei",sans-serif;background:#17191d;color:#e5e5e5;max-width:1200px;margin:24px auto;padding:0 16px}button,select{font:inherit;padding:7px;margin:5px}img{max-width:100%;image-rendering:pixelated;border:1px solid #666}pre{white-space:pre-wrap;background:#24272e;padding:12px}#view{display:grid;grid-template-columns:minmax(300px,640px) 1fr;gap:20px}input{width:100%}.warn{color:#ffd182}</style>
<h1>Kx 逐帧诊断</h1><p>先选择一轮，逐帧查看图像，找到目标刚出现的第一帧，点击“标记为首次可见”。图像为采集缓冲亮度图。</p>
<p class="warn">记录开销可能影响测试。这里只比较同一次测试里的帧与事件；不测 HDMI→USB、HID 到达或游戏生效。灰度图最多覆盖中心 640×640；画面外的目标不能据此判断。</p>
<div id="coverage" class="warn"></div><select id="round"></select><button id="prev">上一帧</button><button id="next">下一帧</button><button id="mark">标记为首次可见</button><input id="slider" type="range" min="0" value="0"><div id="view"><div><img id="image"><pre id="frame"></pre></div><div><pre id="result"></pre><pre id="events"></pre></div></div>
<p>完整记录：<a href="capture.csv">接收帧</a> · <a href="frames.csv">保存图像</a> · <a href="detections.csv">检测结果</a> · <a href="control.csv">控制状态</a> · <a href="sends.csv">移动发送</a> · <a href="session.txt">测量说明</a></p><script>
const data=)HTML";
    html<<"{\"dropped\":"<<s.dropped<<",\"frames\":[";
    bool comma=false;
    for(const auto& [cap,f]:images){if(comma)html<<',';comma=true;
        html<<"{\"id\":\""<<cap<<"\",\"n\":"<<f->ordinal<<",\"t\":"<<std::fixed<<std::setprecision(6)<<double(cap-s.started)/1e6
            <<",\"copy\":"<<f->copyMs<<",\"w\":"<<f->width<<",\"h\":"<<f->height<<",\"left\":"<<f->left<<",\"top\":"<<f->top<<",\"sw\":"<<f->sourceWidth<<",\"sh\":"<<f->sourceHeight<<'}';}
    html<<"],\"clips\":[";comma=false;
    for(const auto& c:s.clips){if(comma)html<<',';comma=true;html<<"{\"t\":"<<double(c.trigger-s.started)/1e6<<",\"source\":\""<<c.source<<"\",\"ids\":[";
        for(size_t i=0;i<c.images.size();++i){if(i)html<<',';html<<'"'<<c.images[i]->capture<<'"';}html<<"]}";}
    html<<"],\"detections\":[";comma=false;
    for(const auto& d:s.inferences)if(images.count(d.capture)){if(comma)html<<',';comma=true;
        html<<"{\"id\":\""<<d.capture<<"\",\"seq\":"<<d.sequence<<",\"t\":"<<double(d.time-s.started)/1e6<<",\"mode\":"<<d.mode<<",\"boxes\":[";
        for(size_t i=0;i<d.boxes.size();++i){if(i)html<<',';const auto& b=d.boxes[i];html<<'['<<b.classId<<','<<b.confidence<<','<<b.x<<','<<b.y<<','<<b.w<<','<<b.h<<']';}html<<"]}";}
    html<<"],\"controls\":[";comma=false;
    for(const auto& c:s.controls)if(images.count(c.captureNs)){if(comma)html<<',';comma=true;
        html<<"{\"id\":\""<<c.captureNs<<"\",\"t\":"<<double(c.timeNs-s.started)/1e6<<",\"has\":"<<c.hasTarget<<",\"ready\":"<<c.ready
            <<",\"fresh\":"<<c.fresh<<",\"cross\":"<<c.crossFresh<<",\"idle\":"<<c.idle<<",\"target\":"<<c.targetId<<",\"count\":"<<c.candidates
            <<",\"dx\":"<<c.dx<<",\"dy\":"<<c.dy<<",\"gate\":\""<<c.gate<<"\"}";}
    html<<"],\"sends\":[";comma=false;
    for(const auto& m:s.sends){if(comma)html<<',';comma=true;html<<"{\"id\":\""<<m.capture<<"\",\"t\":"<<double(m.end-s.started)/1e6<<",\"ok\":"<<m.success<<",\"dx\":"<<m.dx<<",\"dy\":"<<m.dy<<'}';}
    html<<R"HTML(]};
const $=id=>document.getElementById(id),marks={};
if(!data.clips.length)data.clips=[{t:0,ids:data.frames.map(f=>f.id)}];
data.clips.forEach((c,i)=>{const o=document.createElement('option');o.value=i;o.textContent=`第 ${i+1} 组移动`; $('round').appendChild(o)});
const frameMap=new Map(data.frames.map(f=>[f.id,f]));
function rows(){return data.clips[+$('round').value].ids.map(id=>frameMap.get(id)).filter(Boolean).sort((a,b)=>a.n-b.n)}
function render(){const a=rows();$('slider').max=Math.max(0,a.length-1);const index=Math.min(+$('slider').value,a.length-1),f=a[index];
 $('coverage').textContent=`诊断丢样 ${data.dropped} 条。${data.dropped?'存在记录缺口，不能断言首帧完整。':''}`;
 if(!f){$('frame').textContent='没有保存图像；请查看 session.txt 与 capture.csv，确认采集为支持的原始格式。';return}
 $('image').src=`frames/f_${f.id}.bmp`;
 const d=data.detections.filter(x=>x.id===f.id),c=data.controls.filter(x=>x.id===f.id),m=data.sends.filter(x=>x.id===f.id);
 $('frame').textContent=`图像 ${index+1}/${a.length}\n接收编号 ${f.n}，capture_ns=${f.id}\n接收时刻 ${f.t.toFixed(3)} ms\n中心区域 ${f.w}×${f.h}，源尺寸 ${f.sw}×${f.sh}，偏移 ${f.left},${f.top}\n灰度复制 ${f.copy.toFixed(4)} ms`;
 $('events').textContent=`此帧检测 ${d.length?d[0].boxes.length:'未记录'} 个，模式 ${d.length?d[0].mode:'未知'}\n框：[类别,置信度,x,y,w,h]\n${d.flatMap(x=>x.boxes).map(x=>JSON.stringify(x)).join('\n')}\n\n控制状态（时间为相对该帧接收的 ms）：\n${c.map(x=>`${(x.t-f.t).toFixed(3)}ms target=${x.target}, candidates=${x.count}, fresh=${x.fresh}, cross=${x.cross}, ready=${x.ready}, idle=${x.idle}, gate=${x.gate}, move=${x.dx},${x.dy}`).join('\n')}\n\n此帧移动：\n${m.map(x=>`${(x.t-f.t).toFixed(3)}ms 成功=${x.ok} 位移=${x.dx},${x.dy}`).join('\n')}`;
 const marked=frameMap.get(marks[$('round').value]);if(!marked){$('result').textContent='请逐帧找到目标首次可见的图像并标记。\n如果第一张图已经有目标，说明缓存不足以确认首次出现，本轮不能下结论。';return}
 const ids=new Set(a.filter(x=>x.n>=marked.n).map(x=>x.id));
 const det=data.detections.filter(x=>ids.has(x.id)&&x.boxes.length).sort((a,b)=>a.t-b.t)[0];
 const ctl=data.controls.filter(x=>ids.has(x.id)&&x.has).sort((a,b)=>a.t-b.t)[0];
 const move=data.sends.filter(x=>ids.has(x.id)&&x.ok).sort((a,b)=>a.t-b.t)[0];
 const describe=(label,event)=>{if(!event)return `${label}：未记录`;const src=frameMap.get(event.id);return `${label}：源帧相差 ${src.n-marked.n} 帧，源帧接收相差 ${(src.t-marked.t).toFixed(3)}ms，事件完成距首次可见 ${(event.t-marked.t).toFixed(3)}ms`};
 const gap=a.some((x,i)=>i&&x.n!==a[i-1].n+1);
 $('result').textContent=`人工标记首次可见：接收编号 ${marked.n}\n${marked.id===a[0].id?'警告：标记位于缓存第一帧，无法确认更早是否已有目标；以下只能作边界参考。\n':''}${gap?'警告：这段图像接收编号有缺口。\n':''}${describe('首次非空检测',det)}\n${describe('首次选中目标',ctl)}\n${describe('首次成功发送',move)}\n\n自动匹配使用任意非空检测/选中结果，必须结合框和图像确认它们确实对应测试目标。多目标、残留锁定或图像缺口会影响判断。\n标记只保留在本页，关闭前可截图结果。`;
}
$('slider').oninput=render;$('round').onchange=()=>{$('slider').value=0;render()};
$('prev').onclick=()=>{$('slider').value=Math.max(0,+$('slider').value-1);render()};$('next').onclick=()=>{$('slider').value=Math.min(+$('slider').max,+$('slider').value+1);render()};
$('mark').onclick=()=>{const a=rows(),f=a[+$('slider').value];if(f){marks[$('round').value]=f.id;render()}};render();
</script>)HTML";
}
}

bool start(const std::filesystem::path& parent,unsigned durationSeconds){
    auto& r=recorder();std::lock_guard life(r.lifecycle);
    {std::lock_guard lock(r.mutex);if(enabled()||r.saving)return false;}
    if(r.worker.joinable())r.worker.join();
    {std::lock_guard lock(r.mutex);
        r.session={};r.result={};r.session.started=clockNs();
        // Directory creation and all writes occur only after recording stops.
        r.session.directory=parent/("kx_trace_"+std::to_string(r.session.started));
        r.session.captures.reserve(24000);r.session.inferences.reserve(24000);
        r.session.controls.reserve(24000);r.session.sends.reserve(1000);
        contentionDrops=0;receivedFrames=0;r.saving=true;recording.store(true,std::memory_order_release);
    }
    durationSeconds=std::clamp(durationSeconds,1u,90u);
    try{r.worker=std::thread([&r,durationSeconds]{
        Session done;
        {std::unique_lock lock(r.mutex);
            r.cv.wait_for(lock,std::chrono::seconds(durationSeconds),[]{return !enabled();});
            recording.store(false,std::memory_order_release);r.session.ended=clockNs();
            r.session.received=receivedFrames.load();
            r.session.dropped+=contentionDrops.load();done=std::move(r.session);
            r.result.active=false;r.result.saving=true;r.result.received=done.received;r.result.images=done.imageCount;
            r.result.inferences=done.inferences.size();r.result.controls=done.controls.size();r.result.sends=done.sends.size();
            r.result.clips=done.clips.size();r.result.dropped=done.dropped;r.result.seconds=double(done.ended-done.started)/1e9;
        }
        std::string error;
        try{writeReport(done);}catch(const std::exception& e){error=e.what();}catch(...){error="unknown export error";}
        {std::lock_guard lock(r.mutex);r.result.error=error;r.result.saving=false;r.saving=false;
            if(error.empty())r.result.report=done.directory/"index.html";}
    });}catch(const std::exception& e){std::lock_guard lock(r.mutex);recording=false;r.saving=false;r.result.error=e.what();return false;}
    return true;
}
void stop(){recording.store(false,std::memory_order_release);recorder().cv.notify_all();}
void shutdown(){auto& r=recorder();std::lock_guard life(r.lifecycle);stop();if(r.worker.joinable())r.worker.join();}
Status status(){auto& r=recorder();std::lock_guard lock(r.mutex);auto s=r.result;
    if(enabled()){s.active=true;s.saving=false;s.received=receivedFrames.load();s.images=r.session.imageCount;s.inferences=r.session.inferences.size();
        s.controls=r.session.controls.size();s.sends=r.session.sends.size();s.clips=r.session.clips.size();s.dropped=r.session.dropped+contentionDrops.load();s.seconds=double(clockNs()-r.session.started)/1e9;}
    else if(r.saving)s.saving=true;return s;
}
void frame(const uint8_t* bytes,size_t size,Layout layout,int64_t captureNs,const char* backend) noexcept {
    if(!enabled())return;
    try{
        const uint64_t ordinal=receivedFrames.fetch_add(1,std::memory_order_relaxed)+1;
        const int64_t begin=clockNs();auto& r=recorder();std::unique_lock lock(r.mutex,std::try_to_lock);
        if(!lock.owns_lock()){dropped();return;}if(!enabled()||!usable(r.session,captureNs))return;
        auto& s=r.session;s.received=std::max(s.received,ordinal);
        if(s.captures.size()>=maxEvents){++s.dropped;return;}
        const size_t record=s.captures.size();s.captures.push_back({captureNs,ordinal,false});
        if(!bytes||layout.format==PixelFormat::Unsupported||layout.width<=0||layout.height<=0||layout.width>16384||layout.height>16384||layout.stride==0||layout.stride==INT32_MIN){++s.dropped;return;}
        const size_t stride=size_t(layout.stride<0?-layout.stride:layout.stride);
        const size_t channels=layout.format==PixelFormat::Bgra32?4:layout.format==PixelFormat::Bgr24?3:layout.format==PixelFormat::Yuy2?2:1;
        if(stride<size_t(layout.width)*channels||size/stride<size_t(layout.height)){++s.dropped;return;}
        const int w=std::min(layout.width,640),h=std::min(layout.height,640);
        // This conservative budget counts retained clips plus the entire live ring.
        if(s.retainedBytes+(historyFrames+1)*640ull*640>pixelBudget){++s.dropped;recording=false;r.cv.notify_all();return;}
        const int64_t sessionStarted=s.started;
        // Pixel allocation/copy does not hold the event mutex. Inference and
        // input-send records must not contend with an entire image copy.
        lock.unlock();
        auto im=std::make_shared<Image>();im->capture=captureNs;im->ordinal=ordinal;im->width=w;im->height=h;
        im->left=(layout.width-w)/2;im->top=(layout.height-h)/2;im->sourceWidth=layout.width;im->sourceHeight=layout.height;im->backend=backend;
        im->y.resize(size_t(w)*h);
        for(int y=0;y<h;++y){const int sourceY=layout.stride<0?layout.height-1-(im->top+y):im->top+y;
            const auto* src=bytes+size_t(sourceY)*stride+size_t(im->left)*channels;auto* dst=im->y.data()+size_t(y)*w;
            if(channels==1)std::memcpy(dst,src,w);
            else for(int x=0;x<w;++x){if(layout.format==PixelFormat::Yuy2)dst[x]=src[x*2];
                else {const auto* p=src+x*channels;dst[x]=uint8_t((29u*p[0]+150u*p[1]+77u*p[2]+128u)>>8);}}
        }
        im->recorded=clockNs();im->copyMs=double(im->recorded-begin)/1e6;
        if(!lock.try_lock()){dropped();return;}
        if(!enabled()||s.started!=sessionStarted)return;
        s.captures[record].image=true;++s.imageCount;
        s.history.push_back(im);while(s.history.size()>historyFrames)s.history.pop_front();
        for(auto& clip:s.clips)if(clip.remaining&&im->capture>clip.trigger){clip.images.push_back(im);--clip.remaining;s.retainedBytes+=im->y.size();}
    }catch(...){dropped();}
}
void missingFrame(int64_t cap,const char* backend) noexcept {frame(nullptr,0,{},cap,backend);}
void inference(int64_t cap,uint64_t seq,int w,int h,int mode,int hotkey,const Box* boxes,size_t count) noexcept {
    if(!enabled())return;
    try{auto& r=recorder();std::unique_lock lock(r.mutex,std::try_to_lock);if(!lock.owns_lock()){dropped();return;}
        if(!enabled()||!usable(r.session,cap))return;auto& v=r.session.inferences;if(v.size()>=maxEvents){++r.session.dropped;return;}
        Inference d;d.capture=cap;d.time=clockNs();d.sequence=seq;d.width=w;d.height=h;d.mode=mode;d.hotkey=hotkey;
        if(count&&boxes)d.boxes.assign(boxes,boxes+count);v.push_back(std::move(d));
    }catch(...){dropped();}
}
void control(const ControlRecord& source) noexcept {
    if(!enabled())return;
    try{auto& r=recorder();std::unique_lock lock(r.mutex,std::try_to_lock);if(!lock.owns_lock()){dropped();return;}
        if(!enabled()||!usable(r.session,source.captureNs))return;auto& v=r.session.controls;
        auto row=source;if(!row.timeNs)row.timeNs=clockNs();
        if(!v.empty()){const auto& p=v.back();if(p.captureNs==row.captureNs&&p.hotkey==row.hotkey&&p.fresh==row.fresh&&p.crossFresh==row.crossFresh&&p.hasTarget==row.hasTarget&&p.engaged==row.engaged&&p.ready==row.ready&&p.waiting==row.waiting&&p.idle==row.idle&&p.targetId==row.targetId&&p.targetClass==row.targetClass&&p.lockState==row.lockState&&p.dx==row.dx&&p.dy==row.dy&&p.candidates==row.candidates&&std::strcmp(p.gate,row.gate)==0)return;}
        if(v.size()>=maxEvents){++r.session.dropped;return;}v.push_back(row);
    }catch(...){dropped();}
}
void send(int64_t cap,int dx,int dy,bool success,int64_t begin,int64_t end) noexcept {
    if(!enabled())return;
    try{auto& r=recorder();std::unique_lock lock(r.mutex,std::try_to_lock);if(!lock.owns_lock()){dropped();return;}
        auto& s=r.session;if(!enabled()||!usable(s,cap))return;
        if(s.sends.size()>=maxEvents){++s.dropped;return;}s.sends.push_back({cap,begin,end,dx,dy,success});
        if(!success||(!dx&&!dy))return;
        const bool newRound=!s.lastSend||end-s.lastSend>750000000;s.lastSend=end;
        if(!newRound)return;if(s.clips.size()>=maxClips){++s.dropped;return;}
        Clip clip;clip.trigger=end;clip.source=cap;
        const size_t n=std::min(preFrames,s.history.size());
        for(size_t i=s.history.size()-n;i<s.history.size();++i){clip.images.push_back(s.history[i]);s.retainedBytes+=s.history[i]->y.size();}
        s.clips.push_back(std::move(clip));
    }catch(...){dropped();}
}
}
