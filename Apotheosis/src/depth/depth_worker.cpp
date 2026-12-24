#include "depth_worker.h"
#include "depth_engine.h"
#include "depth_budget.h"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace depth {
namespace {
using Clock=std::chrono::steady_clock;
struct Worker {
    std::mutex mutex;std::condition_variable cv;std::thread thread;
    bool stopping=false,pending=false,changed=false;
    control::WorldSettings cfg;
    std::string key,context;
    uint64_t epoch=0,generation=0;
    cv::Mat cpu;GpuImage gpu;runtime::FrameContext frame;
    Clock::time_point submitted{},finished{};
    Clock::time_point phaseStarted=Clock::now();
    std::deque<Clock::time_point> completions;
    Status stats;
    double costEmaMs=0;bool aimActive=false;
    std::shared_ptr<const control::DepthFrame> result;
    ~Worker(){shutdown();}
    bool allowed()const{
        return cfg.enabled && cfg.mode==1;
    }
    void phase(Phase value,const std::string& message){
        if(stats.phase!=value||stats.message!=message)phaseStarted=Clock::now();
        stats.phase=value;stats.message=message;
    }
    void shutdown(){
        {std::lock_guard lock(mutex);stopping=true;pending=false;cpu.release();gpu.release();result.reset();}
        cv.notify_all();if(thread.joinable())thread.join();
    }
    void run(){
        std::unique_ptr<Engine> engine;std::string loadedModel;Clock::time_point lastStarted{};
        for(;;){
            cv::Mat image;GpuImage device;runtime::FrameContext stamp;control::WorldSettings options;
            uint64_t revision;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock,[this]{return stopping||pending||changed;});
                if(stopping)break;
                changed=false;
                if(!allowed()) {lock.unlock();engine.reset();loadedModel.clear();lastStarted={};continue;}
                if(!pending)continue;
                image=std::move(cpu);device=std::move(gpu);gpu.release();stamp=frame;options=cfg;revision=epoch;pending=false;
                phase(engine?Phase::Running:Phase::Loading,engine?"3D 深度推理运行中":"正在加载深度引擎");
            }
            try{
                if(!engine || loadedModel!=options.depthModel){
                    engine=std::make_unique<Engine>();engine->load(options.depthModel,[&](bool building,const std::string& message){
                        std::lock_guard lock(mutex);if(revision==epoch&&!stopping)phase(building?Phase::Building:Phase::Loading,message);
                    });loadedModel=options.depthModel;
                }
                {
                    std::unique_lock lock(mutex);
                    if(lastStarted.time_since_epoch().count())
                        cv.wait_until(lock,lastStarted+std::chrono::microseconds(budgetPeriodUs(options.depthFps,costEmaMs,aimActive)),
                            [&]{return stopping||revision!=epoch;});
                    if(stopping||revision!=epoch||!allowed())continue;
                    stats.engineReady=true;phase(Phase::Running,"3D 深度推理运行中");
                    // Engine construction and GPU contention must not create catch-up bursts.
                    // Consume the newest pending image after the rate deadline.
                    if(pending){image=std::move(cpu);device=std::move(gpu);gpu.release();stamp=frame;pending=false;}
                    lastStarted=Clock::now();
                }
                // Never publish the frame that waited through a potentially long engine build.
                const int64_t nowUs=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
                if(nowUs-stamp.captured_ns/1000>1500000)continue;
                auto output=std::make_shared<control::DepthFrame>();
                output->capturedUs=stamp.captured_ns/1000;output->sequence=stamp.sequence;
                output->sourceWidth=stamp.width;output->sourceHeight=stamp.height;
                const auto begin=Clock::now();
                output->inverseDepth=device.empty()?engine->infer(image,options.depthWidth,options.depthHeight,output->width,output->height):
                    engine->infer(device,options.depthWidth,options.depthHeight,output->width,output->height);
                const auto done=Clock::now();
                std::vector<float> samples;
                for(size_t i=0;i<output->inverseDepth.size();i+=17){const float q=output->inverseDepth[i];if(std::isfinite(q)&&q>0)samples.push_back(q);}
                if(samples.size()<10)throw std::runtime_error("深度模型没有有效输出");
                std::sort(samples.begin(),samples.end());output->median=samples[samples.size()/2];
                output->spread=samples[samples.size()*3/4]-samples[samples.size()/4];
                std::lock_guard lock(mutex);
                if(revision!=epoch || stopping || !allowed())continue;
                output->generation=++generation;result=std::move(output);
                stats.inferenceMs=std::chrono::duration<double,std::milli>(done-begin).count();
                costEmaMs=costEmaMs>0?costEmaMs*.8+stats.inferenceMs*.2:stats.inferenceMs;
                completions.push_back(done);
                while(completions.size()>2&&done-completions.front()>std::chrono::milliseconds(1500))completions.pop_front();
                if(completions.size()>1)stats.actualFps=(completions.size()-1)/std::chrono::duration<double>(done-completions.front()).count();
                finished=done;++stats.completed;stats.ready=true;stats.engineReady=true;phase(Phase::Running,"3D 深度推理运行中");
            }catch(const std::exception& e){
                engine.reset();loadedModel.clear();
                std::lock_guard lock(mutex);if(revision==epoch){
                    stats.ready=false;stats.engineReady=false;stats.actualFps=0;phase(Phase::Error,std::string("深度失败，已按 2D 跟踪：")+e.what());
                    result.reset();pending=false;cpu.release();gpu.release();
                    // Retry only after a settings change or explicit retry, avoiding rebuild loops.
                    failedEpoch=epoch;
                }
            }
        }
    }
    uint64_t failedEpoch=~uint64_t(0);
};
Worker& worker(){static Worker w;return w;}
}
void start(){auto& w=worker();std::lock_guard lock(w.mutex);if(w.thread.joinable())return;w.stopping=false;w.changed=true;
    if(w.allowed())w.phase(Phase::WaitingFrame,"3D 已开启 · 等待检测画面");
    w.thread=std::thread([&w]{w.run();});}
void stop(){auto& w=worker();w.shutdown();std::lock_guard lock(w.mutex);w.key.clear();w.stats={};w.stats.message="检测会话已停止";w.submitted=w.finished={};w.completions.clear();}
void configure(const control::WorldSettings& settings,const std::string& context,bool retry){
    auto& w=worker();
    std::lock_guard lock(w.mutex);
    const bool allowed=settings.enabled&&settings.mode==1;
    const std::string key=context+'|'+settings.depthModel+'|'+std::to_string(settings.depthWidth)+'x'+
        std::to_string(settings.depthHeight)+'|'+std::to_string(settings.depthFps)+'|'+std::to_string(allowed)+
        '|'+std::to_string(settings.enabled)+'|'+std::to_string(settings.mode);
    w.cfg=settings;w.context=context;
    if(key==w.key && !retry)return;
    w.key=key;++w.epoch;w.result.reset();w.pending=false;w.cpu.release();w.gpu.release();w.changed=true;
    w.submitted=w.finished={};w.completions.clear();w.stats={};w.costEmaMs=0;
    if(!settings.enabled)w.phase(Phase::Disabled,"世界模型已关闭");
    else if(settings.mode==0)w.phase(Phase::Disabled,"2D 模式 · 深度推理关闭");
    else if(!w.thread.joinable()||w.stopping)w.phase(Phase::Stopped,"3D 已开启 · 检测会话未启动");
    else w.phase(Phase::WaitingFrame,"3D 已开启 · 等待检测画面（无需热键或米数标定）");
    w.cv.notify_one();
}
void submit(const cv::Mat& cpu,const GpuImage& gpu,runtime::FrameContext frame,
            const control::WorldSettings& settings,const std::string& context,bool aimActive){
    configure(settings,context);
    auto& w=worker();std::lock_guard lock(w.mutex);
    w.aimActive=aimActive;
    if(!w.thread.joinable()||w.stopping||!w.allowed()||w.failedEpoch==w.epoch||frame.captured_ns<=0||
        (cpu.empty()&&gpu.empty()))return;
    const auto now=Clock::now();
    if(w.submitted.time_since_epoch().count() && now-w.submitted<std::chrono::microseconds(1000000/std::clamp(settings.depthFps,1,120)))return;
    w.submitted=now;w.cpu=gpu.empty()?cpu.clone():cv::Mat{};w.gpu=gpu;w.frame=frame;w.pending=true;w.cv.notify_one();
}
std::shared_ptr<const control::DepthFrame> latest(){auto& w=worker();std::lock_guard lock(w.mutex);return w.result;}
Status status(){auto& w=worker();std::lock_guard lock(w.mutex);auto result=w.stats;
    const auto now=Clock::now();result.phaseSeconds=std::chrono::duration<double>(now-w.phaseStarted).count();
    if(w.finished.time_since_epoch().count())result.resultAgeMs=std::chrono::duration<double,std::milli>(now-w.finished).count();
    if(result.phase==Phase::Running&&result.resultAgeMs>2000){result.actualFps=0;result.ready=false;result.phase=Phase::WaitingFrame;result.message="引擎已就绪 · 等待新画面，旧深度已过期";}
    return result;}
}
